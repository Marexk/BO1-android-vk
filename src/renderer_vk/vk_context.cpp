#include "renderer_vk/vk_context.h"

#include "post_vert_spv.h"
#include "post_frag_spv.h"
#include "bsp_world_vert_spv.h"
#include "bsp_world_frag_spv.h"

#include <android/log.h>
#include <android/native_window.h>
#include <algorithm>
#include <cstring>
#include <chrono>

#define VK_LOGI(...) __android_log_print(ANDROID_LOG_INFO,  "BO1-VK", __VA_ARGS__)
#define VK_LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "BO1-VK", __VA_ARGS__)

namespace bo1::vk {
using Opt = GraphicsOptions;

bool VulkanContext::Init(ANativeWindow* window) {
    if (!window) return false;
    Shutdown();

    if (!CreateInstance()) return false;
    if (!CreateSurface(window)) return false;
    if (!PickPhysicalDevice()) return false;
    if (!CreateLogicalDevice()) return false;
    if (!CreateSwapchain(window)) return false;
    if (!CreatePost() || !CreateDepthResources()) return false;
    if (!CreateRenderPassAndFramebuffers()) return false;
    if (!CreateDescriptorLayoutAndSampler()) return false;
    if (!CreateWorldPipeline()) return false;
    if (!CreateCommandsAndSync()) return false;

    // Streaming host-visible buffers for animated DObj/XAnim skinned entities
    if (!CreateHostBuffer(static_cast<VkDeviceSize>(kMaxSkinnedVerts) * sizeof(bo1::BspVertex),
                          VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                          skinnedVertexBuffer_, skinnedVertexMemory_, nullptr) ||
        !CreateHostBuffer(static_cast<VkDeviceSize>(kMaxSkinnedIndices) * sizeof(uint32_t),
                          VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                          skinnedIndexBuffer_, skinnedIndexMemory_, nullptr)) {
        VK_LOGE("No se pudieron crear buffers streaming de skinning");
        return false;
    }
    vkMapMemory(device_, skinnedVertexMemory_, 0, VK_WHOLE_SIZE, 0, &skinnedVertexMapped_);
    vkMapMemory(device_, skinnedIndexMemory_,  0, VK_WHOLE_SIZE, 0, &skinnedIndexMapped_);

    // Dynamic + Primary Lights UBO (set 3, binding 0)
    bo1::GpuLightBlock emptyLights{};
    if (!CreateHostBuffer(sizeof(bo1::GpuLightBlock), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                          lightUboBuffer_, lightUboMemory_, &emptyLights)) {
        VK_LOGE("No se pudo crear lightUboBuffer_");
        return false;
    }
    vkMapMemory(device_, lightUboMemory_, 0, sizeof(bo1::GpuLightBlock), 0, &lightUboMapped_);
    {
        VkDescriptorPoolSize ps{ VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1 };
        VkDescriptorPoolCreateInfo dpci{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
        dpci.maxSets = 1;
        dpci.poolSizeCount = 1;
        dpci.pPoolSizes = &ps;
        if (vkCreateDescriptorPool(device_, &dpci, nullptr, &lightUboPool_) != VK_SUCCESS) return false;
        VkDescriptorSetAllocateInfo dsai{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
        dsai.descriptorPool = lightUboPool_;
        dsai.descriptorSetCount = 1;
        dsai.pSetLayouts = &lightUboSetLayout_;
        if (vkAllocateDescriptorSets(device_, &dsai, &lightUboSet_) != VK_SUCCESS) return false;
        VkDescriptorBufferInfo dbi{ lightUboBuffer_, 0, sizeof(bo1::GpuLightBlock) };
        VkWriteDescriptorSet wds{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
        wds.dstSet = lightUboSet_;
        wds.dstBinding = 0;
        wds.descriptorCount = 1;
        wds.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        wds.pBufferInfo = &dbi;
        vkUpdateDescriptorSets(device_, 1, &wds, 0, nullptr);
    }

    ready_ = true;
    VK_LOGI("Vulkan 1.1 3D texturizado listo: %s | API %u.%u.%u | BC=%d ETC2=%d ASTC=%d | %ux%u",
            caps_.deviceName,
            VK_VERSION_MAJOR(caps_.apiVersion),
            VK_VERSION_MINOR(caps_.apiVersion),
            VK_VERSION_PATCH(caps_.apiVersion),
            caps_.supportsBC ? 1 : 0,
            caps_.supportsETC2 ? 1 : 0,
            caps_.supportsASTC ? 1 : 0,
            swapchainExtent_.width,
            swapchainExtent_.height);
    return true;
}

void VulkanContext::ClearWorldMesh() {
    if (device_ == VK_NULL_HANDLE) return;
    vkDeviceWaitIdle(device_);
    for (auto& t : textures_) {
        if (t.view)   vkDestroyImageView(device_, t.view, nullptr);
        if (t.image)  vkDestroyImage(device_, t.image, nullptr);
        if (t.memory) vkFreeMemory(device_, t.memory, nullptr);
    }
    textures_.clear();
    for (auto& t : lightmapTextures_) {
        if (t.view)   vkDestroyImageView(device_, t.view, nullptr);
        if (t.image)  vkDestroyImage(device_, t.image, nullptr);
        if (t.memory) vkFreeMemory(device_, t.memory, nullptr);
    }
    lightmapTextures_.clear();
    for (auto& t : probeCubemaps_) {
        if (t.view)   vkDestroyImageView(device_, t.view, nullptr);
        if (t.image)  vkDestroyImage(device_, t.image, nullptr);
        if (t.memory) vkFreeMemory(device_, t.memory, nullptr);
    }
    probeCubemaps_.clear();
    materialSets_.clear();
    batches_.clear();
    blocks_.clear();
    visible_.clear();
    if (texDescPool_) {
        vkDestroyDescriptorPool(device_, texDescPool_, nullptr);
        texDescPool_ = VK_NULL_HANDLE;
    }
    if (vertexBuffer_) { vkDestroyBuffer(device_, vertexBuffer_, nullptr); vertexBuffer_ = VK_NULL_HANDLE; }
    if (vertexMemory_) { vkFreeMemory(device_, vertexMemory_, nullptr); vertexMemory_ = VK_NULL_HANDLE; }
    if (indexBuffer_)  { vkDestroyBuffer(device_, indexBuffer_, nullptr); indexBuffer_ = VK_NULL_HANDLE; }
    if (indexMemory_)  { vkFreeMemory(device_, indexMemory_, nullptr); indexMemory_ = VK_NULL_HANDLE; }
    indexCount_ = 0;
}

void VulkanContext::Shutdown() {
    ready_ = false;
    if (device_ != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(device_);
        ClearWorldMesh();
        if (lightUboMapped_ && lightUboMemory_) { vkUnmapMemory(device_, lightUboMemory_); lightUboMapped_ = nullptr; }
        if (lightUboBuffer_) { vkDestroyBuffer(device_, lightUboBuffer_, nullptr); lightUboBuffer_ = VK_NULL_HANDLE; }
        if (lightUboMemory_) { vkFreeMemory(device_, lightUboMemory_, nullptr);    lightUboMemory_ = VK_NULL_HANDLE; }
        if (lightUboPool_)   { vkDestroyDescriptorPool(device_, lightUboPool_, nullptr); lightUboPool_ = VK_NULL_HANDLE; lightUboSet_ = VK_NULL_HANDLE; }
        if (skinnedVertexMapped_ && skinnedVertexMemory_) { vkUnmapMemory(device_, skinnedVertexMemory_); skinnedVertexMapped_ = nullptr; }
        if (skinnedIndexMapped_  && skinnedIndexMemory_)  { vkUnmapMemory(device_, skinnedIndexMemory_);  skinnedIndexMapped_  = nullptr; }
        if (skinnedVertexBuffer_) { vkDestroyBuffer(device_, skinnedVertexBuffer_, nullptr); skinnedVertexBuffer_ = VK_NULL_HANDLE; }
        if (skinnedVertexMemory_) { vkFreeMemory(device_, skinnedVertexMemory_, nullptr);    skinnedVertexMemory_ = VK_NULL_HANDLE; }
        if (skinnedIndexBuffer_)  { vkDestroyBuffer(device_, skinnedIndexBuffer_, nullptr);  skinnedIndexBuffer_  = VK_NULL_HANDLE; }
        if (skinnedIndexMemory_)  { vkFreeMemory(device_, skinnedIndexMemory_, nullptr);     skinnedIndexMemory_  = VK_NULL_HANDLE; }
        if (fxPipeline_)         vkDestroyPipeline(device_, fxPipeline_, nullptr);
        if (multiplyPipeline_)   vkDestroyPipeline(device_, multiplyPipeline_, nullptr);
        if (additivePipeline_)   vkDestroyPipeline(device_, additivePipeline_, nullptr);
        if (decalAlphaPipeline_) vkDestroyPipeline(device_, decalAlphaPipeline_, nullptr);
        if (alphaBlendPipeline_) vkDestroyPipeline(device_, alphaBlendPipeline_, nullptr);
        if (alphaTestPipeline_)  vkDestroyPipeline(device_, alphaTestPipeline_, nullptr);
        if (culledWorldPipeline_)      vkDestroyPipeline(device_, culledWorldPipeline_, nullptr);
        if (worldPipeline_)      vkDestroyPipeline(device_, worldPipeline_, nullptr);
        if (pipelineLayout_) vkDestroyPipelineLayout(device_, pipelineLayout_, nullptr);
        if (cubeSampler_)    vkDestroySampler(device_, cubeSampler_, nullptr);
        if (linearSampler_)  vkDestroySampler(device_, linearSampler_, nullptr);
        if (matSetLayout_)      vkDestroyDescriptorSetLayout(device_, matSetLayout_, nullptr);
        if (texSetLayout_)      vkDestroyDescriptorSetLayout(device_, texSetLayout_, nullptr);
        if (lightUboSetLayout_) vkDestroyDescriptorSetLayout(device_, lightUboSetLayout_, nullptr);
        if (inFlightFence_)  vkDestroyFence(device_, inFlightFence_, nullptr);
        if (renderFinished_) vkDestroySemaphore(device_, renderFinished_, nullptr);
        if (imageAvailable_) vkDestroySemaphore(device_, imageAvailable_, nullptr);
        if (commandPool_)    vkDestroyCommandPool(device_, commandPool_, nullptr);
        for (auto fb : framebuffers_) vkDestroyFramebuffer(device_, fb, nullptr);
        DestroyPost();
        if (renderPass_)     vkDestroyRenderPass(device_, renderPass_, nullptr);
        if (depthImageView_) vkDestroyImageView(device_, depthImageView_, nullptr);
        if (depthImage_)     vkDestroyImage(device_, depthImage_, nullptr);
        if (depthMemory_)    vkFreeMemory(device_, depthMemory_, nullptr);
        for (auto iv : swapchainImageViews_) vkDestroyImageView(device_, iv, nullptr);
        if (swapchain_)      vkDestroySwapchainKHR(device_, swapchain_, nullptr);
        vkDestroyDevice(device_, nullptr);
    }
    if (instance_ != VK_NULL_HANDLE) {
        if (surface_) vkDestroySurfaceKHR(instance_, surface_, nullptr);
        vkDestroyInstance(instance_, nullptr);
    }

    fxPipeline_         = VK_NULL_HANDLE;
    multiplyPipeline_   = VK_NULL_HANDLE;
    additivePipeline_   = VK_NULL_HANDLE;
    decalAlphaPipeline_ = VK_NULL_HANDLE;
    alphaBlendPipeline_ = VK_NULL_HANDLE;
    alphaTestPipeline_  = VK_NULL_HANDLE;
    culledWorldPipeline_      = VK_NULL_HANDLE;
    worldPipeline_      = VK_NULL_HANDLE;
    pipelineLayout_ = VK_NULL_HANDLE;
    cubeSampler_    = VK_NULL_HANDLE;
    linearSampler_  = VK_NULL_HANDLE;
    matSetLayout_      = VK_NULL_HANDLE;
    texSetLayout_      = VK_NULL_HANDLE;
    lightUboSetLayout_ = VK_NULL_HANDLE;
    inFlightFence_ = VK_NULL_HANDLE;
    renderFinished_ = VK_NULL_HANDLE;
    imageAvailable_ = VK_NULL_HANDLE;
    commandPool_ = VK_NULL_HANDLE;
    framebuffers_.clear();
    commandBuffers_.clear();
    renderPass_ = VK_NULL_HANDLE;
    depthImageView_ = VK_NULL_HANDLE;
    depthImage_ = VK_NULL_HANDLE;
    depthMemory_ = VK_NULL_HANDLE;
    swapchainImageViews_.clear();
    swapchainImages_.clear();
    swapchain_ = VK_NULL_HANDLE;
    device_ = VK_NULL_HANDLE;
    surface_ = VK_NULL_HANDLE;
    instance_ = VK_NULL_HANDLE;
    physicalDevice_ = VK_NULL_HANDLE;
    graphicsQueue_ = VK_NULL_HANDLE;
    graphicsQueueFamily_ = UINT32_MAX;
}

uint32_t VulkanContext::FindMemoryType(uint32_t typeBits, VkMemoryPropertyFlags props) const {
    VkPhysicalDeviceMemoryProperties mp{};
    vkGetPhysicalDeviceMemoryProperties(physicalDevice_, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
        if ((typeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & props) == props) {
            return i;
        }
    }
    return UINT32_MAX;
}

VkFormat VulkanContext::FindDepthFormat() const {
    const VkFormat candidates[] = {
        VK_FORMAT_D32_SFLOAT,
        VK_FORMAT_D24_UNORM_S8_UINT,
        VK_FORMAT_D16_UNORM
    };
    for (VkFormat fmt : candidates) {
        VkFormatProperties props{};
        vkGetPhysicalDeviceFormatProperties(physicalDevice_, fmt, &props);
        if (props.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) {
            return fmt;
        }
    }
    return VK_FORMAT_D16_UNORM;
}

VkShaderModule VulkanContext::CreateShaderModule(const uint32_t* code, size_t sizeBytes) const {
    VkShaderModuleCreateInfo ci{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    ci.codeSize = sizeBytes;
    ci.pCode = code;
    VkShaderModule mod = VK_NULL_HANDLE;
    if (vkCreateShaderModule(device_, &ci, nullptr, &mod) != VK_SUCCESS) return VK_NULL_HANDLE;
    return mod;
}

bool VulkanContext::CreateHostBuffer(VkDeviceSize size, VkBufferUsageFlags usage,
                                     VkBuffer& outBuf, VkDeviceMemory& outMem, const void* initData) {
    VkBufferCreateInfo bci{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bci.size = size;
    bci.usage = usage;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(device_, &bci, nullptr, &outBuf) != VK_SUCCESS) return false;

    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(device_, outBuf, &req);
    uint32_t memType = FindMemoryType(
        req.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (memType == UINT32_MAX) return false;

    VkMemoryAllocateInfo mai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = memType;
    if (vkAllocateMemory(device_, &mai, nullptr, &outMem) != VK_SUCCESS) return false;
    if (vkBindBufferMemory(device_, outBuf, outMem, 0) != VK_SUCCESS) return false;

    if (initData) {
        void* mapped = nullptr;
        if (vkMapMemory(device_, outMem, 0, size, 0, &mapped) != VK_SUCCESS) return false;
        std::memcpy(mapped, initData, static_cast<size_t>(size));
        vkUnmapMemory(device_, outMem);
    }
    return true;
}

bool VulkanContext::UploadSingleTexture(const bo1::RgbaTexture& tex,
                                        VkBuffer stagingBuf, VkDeviceMemory stagingMem,
                                        VkCommandBuffer cmd, GpuTexture& outGpu) {
    if (tex.width == 0 || tex.height == 0 || tex.pixels.empty()) return false;
    const VkDeviceSize byteSize = tex.pixels.size();

    void* mapped = nullptr;
    if (vkMapMemory(device_, stagingMem, 0, byteSize, 0, &mapped) != VK_SUCCESS) return false;
    std::memcpy(mapped, tex.pixels.data(), static_cast<size_t>(byteSize));
    vkUnmapMemory(device_, stagingMem);

    VkImageCreateInfo ici{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = VK_FORMAT_R8G8B8A8_UNORM;
    ici.extent = { tex.width, tex.height, 1 };
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(device_, &ici, nullptr, &outGpu.image) != VK_SUCCESS) return false;

    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(device_, outGpu.image, &req);
    uint32_t memType = FindMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (memType == UINT32_MAX) return false;

    VkMemoryAllocateInfo mai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = memType;
    if (vkAllocateMemory(device_, &mai, nullptr, &outGpu.memory) != VK_SUCCESS) return false;
    if (vkBindImageMemory(device_, outGpu.image, outGpu.memory, 0) != VK_SUCCESS) return false;

    VkImageViewCreateInfo ivci{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    ivci.image = outGpu.image;
    ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format = VK_FORMAT_R8G8B8A8_UNORM;
    ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    ivci.subresourceRange.levelCount = 1;
    ivci.subresourceRange.layerCount = 1;
    if (vkCreateImageView(device_, &ivci, nullptr, &outGpu.view) != VK_SUCCESS) return false;

    vkResetCommandBuffer(cmd, 0);
    VkCommandBufferBeginInfo bi{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &bi);

    VkImageMemoryBarrier toTransfer{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    toTransfer.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    toTransfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    toTransfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toTransfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toTransfer.image = outGpu.image;
    toTransfer.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    toTransfer.srcAccessMask = 0;
    toTransfer.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, nullptr, 0, nullptr, 1, &toTransfer);

    VkBufferImageCopy region{};
    region.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    region.imageExtent = { tex.width, tex.height, 1 };
    vkCmdCopyBufferToImage(cmd, stagingBuf, outGpu.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

    VkImageMemoryBarrier toSample{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    toSample.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    toSample.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    toSample.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toSample.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toSample.image = outGpu.image;
    toSample.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    toSample.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    toSample.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                         0, 0, nullptr, 0, nullptr, 1, &toSample);

    vkEndCommandBuffer(cmd);

    VkSubmitInfo si{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    if (vkQueueSubmit(graphicsQueue_, 1, &si, VK_NULL_HANDLE) != VK_SUCCESS) return false;
    vkQueueWaitIdle(graphicsQueue_);
    return true;
}

bool VulkanContext::UploadSingleCubemap(const bo1::CubemapTexture& cube,
                                        VkBuffer stagingBuf, VkDeviceMemory stagingMem,
                                        VkCommandBuffer cmd, GpuTexture& outGpu) {
    if (cube.size == 0) return false;
    const size_t faceBytes = static_cast<size_t>(cube.size) * cube.size * 4u;
    for (int f = 0; f < 6; ++f) {
        if (cube.faces[f].size() < faceBytes) return false;
    }
    const VkDeviceSize totalBytes = faceBytes * 6u;

    void* mapped = nullptr;
    if (vkMapMemory(device_, stagingMem, 0, totalBytes, 0, &mapped) != VK_SUCCESS) return false;
    auto* dst = static_cast<uint8_t*>(mapped);
    for (int f = 0; f < 6; ++f) {
        std::memcpy(dst + f * faceBytes, cube.faces[f].data(), faceBytes);
    }
    vkUnmapMemory(device_, stagingMem);

    VkImageCreateInfo ici{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    ici.flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = VK_FORMAT_R8G8B8A8_UNORM;
    ici.extent = { cube.size, cube.size, 1 };
    ici.mipLevels = 1;
    ici.arrayLayers = 6;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(device_, &ici, nullptr, &outGpu.image) != VK_SUCCESS) return false;

    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(device_, outGpu.image, &req);
    uint32_t memType = FindMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (memType == UINT32_MAX) return false;

    VkMemoryAllocateInfo mai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = memType;
    if (vkAllocateMemory(device_, &mai, nullptr, &outGpu.memory) != VK_SUCCESS) return false;
    if (vkBindImageMemory(device_, outGpu.image, outGpu.memory, 0) != VK_SUCCESS) return false;

    VkImageViewCreateInfo ivci{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    ivci.image = outGpu.image;
    ivci.viewType = VK_IMAGE_VIEW_TYPE_CUBE;
    ivci.format = VK_FORMAT_R8G8B8A8_UNORM;
    ivci.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 6 };
    if (vkCreateImageView(device_, &ivci, nullptr, &outGpu.view) != VK_SUCCESS) return false;

    vkResetCommandBuffer(cmd, 0);
    VkCommandBufferBeginInfo bi{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &bi);

    VkImageMemoryBarrier toTransfer{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    toTransfer.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    toTransfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    toTransfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toTransfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toTransfer.image = outGpu.image;
    toTransfer.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 6 };
    toTransfer.srcAccessMask = 0;
    toTransfer.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, nullptr, 0, nullptr, 1, &toTransfer);

    VkBufferImageCopy regions[6]{};
    for (uint32_t f = 0; f < 6; ++f) {
        regions[f].bufferOffset = static_cast<VkDeviceSize>(f) * faceBytes;
        regions[f].imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, f, 1 };
        regions[f].imageExtent = { cube.size, cube.size, 1 };
    }
    vkCmdCopyBufferToImage(cmd, stagingBuf, outGpu.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 6, regions);

    VkImageMemoryBarrier toSample{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    toSample.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    toSample.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    toSample.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toSample.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toSample.image = outGpu.image;
    toSample.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 6 };
    toSample.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    toSample.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                         0, 0, nullptr, 0, nullptr, 1, &toSample);

    vkEndCommandBuffer(cmd);

    VkSubmitInfo si{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    if (vkQueueSubmit(graphicsQueue_, 1, &si, VK_NULL_HANDLE) != VK_SUCCESS) return false;
    vkQueueWaitIdle(graphicsQueue_);
    return true;
}

// Keep the immutable index buffer and material order, including alpha surfaces.
// Split only on triangle boundaries and merge consecutive visible runs at draw time.
void VulkanContext::BuildWorldBlocks(const bo1::LoadedWorldMesh& mesh) {
    constexpr uint32_t blockSize = 128 * 3;
    blocks_.clear();
    blocks_.reserve(mesh.indices.size() / blockSize + batches_.size());
    for (uint32_t i=0; i<batches_.size(); ++i) {
        const auto& b = batches_[i];
        const uint32_t end = b.firstIndex + b.indexCount;
        if (end > mesh.indices.size() || end < b.firstIndex) { blocks_.clear(); return; }
        for (uint32_t first=b.firstIndex; first<end; first+=blockSize) {
            WorldBlock block{{}, {}, i, first, std::min(blockSize,end-first)};
            for (uint32_t j=0; j<block.count; ++j) {
                const auto index = mesh.indices[first+j];
                if (index >= mesh.vertices.size()) { blocks_.clear(); return; }
                const auto& pos = mesh.vertices[index].pos;
                for (int axis=0; axis<3; ++axis) {
                    block.lo[axis] = j ? std::min(block.lo[axis], pos[axis]) : pos[axis];
                    block.hi[axis] = j ? std::max(block.hi[axis], pos[axis]) : pos[axis];
                }
            }
            blocks_.push_back(block);
        }
    }
    visible_.reserve(blocks_.size());
    reportVisibility_ = true;
}

void VulkanContext::CullWorld(const float mvp[16]) {
    // Vulkan clip space: -w <= x,y <= w and 0 <= z <= w, including reversed Z.
    float planes[6][4];
    for (int c=0; c<4; ++c) {
        const auto* col = mvp + c*4;
        planes[0][c] = col[3]+col[0];
        planes[1][c] = col[3]-col[0];
        planes[2][c] = col[3]+col[1];
        planes[3][c] = col[3]-col[1];
        planes[4][c] = col[2];
        planes[5][c] = col[3]-col[2];
    }
    visible_.clear();
    uint32_t last = UINT32_MAX, submitted=0, total=0;
    for (const auto& block : blocks_) {
        total += block.count;
        bool outside = false;
        for (const auto& plane : planes) {
            float distance = plane[3];
            for (int axis=0; axis<3; ++axis)
                distance += plane[axis] * (plane[axis] < 0 ? block.lo[axis] : block.hi[axis]);
            if (distance < -0.001f) { outside = true; break; }
        }
        if (outside) continue;
        submitted += block.count;
        if (block.batch == last && visible_.back().firstIndex + visible_.back().indexCount == block.first) {
            visible_.back().indexCount += block.count;
        } else {
            last = block.batch;
            visible_.push_back(batches_[last]);
            visible_.back().firstIndex = block.first;
            visible_.back().indexCount = block.count;
        }
    }
    if (reportVisibility_) {
        VK_LOGI("Frustum: %u/%u static tris in %zu runs",submitted/3,total/3,visible_.size());
        reportVisibility_ = false;
    }
}

bool VulkanContext::UploadWorldMesh(const bo1::LoadedWorldMesh& mesh) {
    if (!ready_ || mesh.vertices.empty() || mesh.indices.empty() || mesh.textures.empty()) return false;
    ClearWorldMesh();

    const VkDeviceSize vBytes = mesh.vertices.size() * sizeof(bo1::BspVertex);
    const VkDeviceSize iBytes = mesh.indices.size() * sizeof(uint32_t);

    if (!CreateHostBuffer(vBytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, vertexBuffer_, vertexMemory_, mesh.vertices.data())) {
        ClearWorldMesh();
        return false;
    }
    if (!CreateHostBuffer(iBytes, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, indexBuffer_, indexMemory_, mesh.indices.data())) {
        ClearWorldMesh();
        return false;
    }

    // 1. Crear DescriptorPool para materiales (3 samplers c/u) + lightmaps + reflection probes
    const uint32_t texCount   = static_cast<uint32_t>(mesh.textures.size());
    const uint32_t matCount   = static_cast<uint32_t>(std::max<size_t>(1, mesh.materials.size()));
    const uint32_t lmCount    = static_cast<uint32_t>(std::max<size_t>(1, mesh.lightmaps.size()));
    const uint32_t probeCount = static_cast<uint32_t>(std::max<size_t>(1, mesh.reflectionProbes.size()));
    const uint32_t totalSets  = matCount + lmCount + probeCount;
    const uint32_t totalDescs = matCount * 3u + lmCount + probeCount;
    VkDescriptorPoolSize poolSize{ VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, totalDescs };
    VkDescriptorPoolCreateInfo dpci{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
    dpci.maxSets = totalSets;
    dpci.poolSizeCount = 1;
    dpci.pPoolSizes = &poolSize;
    if (vkCreateDescriptorPool(device_, &dpci, nullptr, &texDescPool_) != VK_SUCCESS) {
        ClearWorldMesh();
        return false;
    }

    // 2. Buffer staging reutilizable (tamano maximo de una textura, lightmap o cubemap de 6 caras)
    VkDeviceSize maxTexBytes = 65536;
    for (const auto& t : mesh.textures) {
        if (t.pixels.size() > maxTexBytes) maxTexBytes = t.pixels.size();
    }
    for (const auto& t : mesh.lightmaps) {
        if (t.pixels.size() > maxTexBytes) maxTexBytes = t.pixels.size();
    }
    for (const auto& c : mesh.reflectionProbes) {
        const VkDeviceSize csz = static_cast<VkDeviceSize>(c.size) * c.size * 4u * 6u;
        if (csz > maxTexBytes) maxTexBytes = csz;
    }
    VkBuffer stagingBuf = VK_NULL_HANDLE;
    VkDeviceMemory stagingMem = VK_NULL_HANDLE;
    if (!CreateHostBuffer(maxTexBytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, stagingBuf, stagingMem, nullptr)) {
        ClearWorldMesh();
        return false;
    }

    VkCommandBuffer uploadCmd = VK_NULL_HANDLE;
    VkCommandBufferAllocateInfo cbai{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    cbai.commandPool = commandPool_;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1;
    vkAllocateCommandBuffers(device_, &cbai, &uploadCmd);

    textures_.resize(texCount);
    size_t uploadedBytes = 0;
    uint32_t okTex = 0;

    for (uint32_t i = 0; i < texCount; ++i) {
        if (!UploadSingleTexture(mesh.textures[i], stagingBuf, stagingMem, uploadCmd, textures_[i])) {
            continue;
        }
        uploadedBytes += mesh.textures[i].pixels.size();
        ++okTex;
    }

    // 2a. Crear DescriptorSets por Material (set 0: binding 0=diffuse, 1=normal, 2=specular)
    auto viewOrFallback = [&](uint32_t idx, uint32_t fallbackIdx) -> VkImageView {
        if (idx < textures_.size() && textures_[idx].view) return textures_[idx].view;
        if (fallbackIdx < textures_.size() && textures_[fallbackIdx].view) return textures_[fallbackIdx].view;
        return textures_[0].view;
    };
    materialSets_.resize(matCount, VK_NULL_HANDLE);
    for (uint32_t i = 0; i < matCount; ++i) {
        const bo1::MaterialTextureSet m = (i < mesh.materials.size()) ? mesh.materials[i] : bo1::MaterialTextureSet{};
        VkDescriptorSetAllocateInfo dsai{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
        dsai.descriptorPool = texDescPool_;
        dsai.descriptorSetCount = 1;
        dsai.pSetLayouts = &matSetLayout_;
        if (vkAllocateDescriptorSets(device_, &dsai, &materialSets_[i]) != VK_SUCCESS) continue;

        VkDescriptorImageInfo dii[3]{};
        dii[0] = { linearSampler_, viewOrFallback(m.diffuseIdx,  0u), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        dii[1] = { linearSampler_, viewOrFallback(m.normalIdx,   1u), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        dii[2] = { linearSampler_, viewOrFallback(m.specularIdx, 2u), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };

        VkWriteDescriptorSet wds[3]{};
        for (uint32_t b = 0; b < 3; ++b) {
            wds[b].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            wds[b].dstSet = materialSets_[i];
            wds[b].dstBinding = b;
            wds[b].descriptorCount = 1;
            wds[b].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            wds[b].pImageInfo = &dii[b];
        }
        vkUpdateDescriptorSets(device_, 3, wds, 0, nullptr);
    }

    // 2b. Subir lightmaps horneados reales de GfxWorld (set 1)
    lightmapTextures_.resize(lmCount);
    uint32_t okLm = 0;
    for (uint32_t i = 0; i < lmCount; ++i) {
        bo1::RgbaTexture fallbackWhite{};
        fallbackWhite.width = 2;
        fallbackWhite.height = 2;
        fallbackWhite.pixels.assign(16, 255);
        const bo1::RgbaTexture& srcLm = (i < mesh.lightmaps.size()) ? mesh.lightmaps[i] : fallbackWhite;
        if (!UploadSingleTexture(srcLm, stagingBuf, stagingMem, uploadCmd, lightmapTextures_[i])) {
            lightmapTextures_[i].descSet = (i > 0) ? lightmapTextures_[0].descSet : VK_NULL_HANDLE;
            continue;
        }
        uploadedBytes += srcLm.pixels.size();
        ++okLm;

        VkDescriptorSetAllocateInfo dsai{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
        dsai.descriptorPool = texDescPool_;
        dsai.descriptorSetCount = 1;
        dsai.pSetLayouts = &texSetLayout_;
        if (vkAllocateDescriptorSets(device_, &dsai, &lightmapTextures_[i].descSet) != VK_SUCCESS) continue;

        VkDescriptorImageInfo dii{ linearSampler_, lightmapTextures_[i].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        VkWriteDescriptorSet wds{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
        wds.dstSet = lightmapTextures_[i].descSet;
        wds.dstBinding = 0;
        wds.descriptorCount = 1;
        wds.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        wds.pImageInfo = &dii;
        vkUpdateDescriptorSets(device_, 1, &wds, 0, nullptr);
    }

    // 2c. Subir cubemaps de Reflection Probes reales de GfxWorld (set 2)
    probeCubemaps_.resize(probeCount);
    uint32_t okProbes = 0;
    for (uint32_t i = 0; i < probeCount; ++i) {
        bo1::CubemapTexture fallbackCube{};
        fallbackCube.size = 2;
        for (int f = 0; f < 6; ++f) fallbackCube.faces[f].assign(2 * 2 * 4, 32);
        const bo1::CubemapTexture& srcCube = (i < mesh.reflectionProbes.size()) ? mesh.reflectionProbes[i] : fallbackCube;
        if (!UploadSingleCubemap(srcCube, stagingBuf, stagingMem, uploadCmd, probeCubemaps_[i])) {
            probeCubemaps_[i].descSet = (i > 0) ? probeCubemaps_[0].descSet : VK_NULL_HANDLE;
            continue;
        }
        uploadedBytes += static_cast<size_t>(srcCube.size) * srcCube.size * 4u * 6u;
        ++okProbes;

        VkDescriptorSetAllocateInfo dsai{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
        dsai.descriptorPool = texDescPool_;
        dsai.descriptorSetCount = 1;
        dsai.pSetLayouts = &texSetLayout_;
        if (vkAllocateDescriptorSets(device_, &dsai, &probeCubemaps_[i].descSet) != VK_SUCCESS) continue;

        VkDescriptorImageInfo dii{ cubeSampler_, probeCubemaps_[i].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        VkWriteDescriptorSet wds{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
        wds.dstSet = probeCubemaps_[i].descSet;
        wds.dstBinding = 0;
        wds.descriptorCount = 1;
        wds.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        wds.pImageInfo = &dii;
        vkUpdateDescriptorSets(device_, 1, &wds, 0, nullptr);
    }

    vkFreeCommandBuffers(device_, commandPool_, 1, &uploadCmd);
    vkDestroyBuffer(device_, stagingBuf, nullptr);
    vkFreeMemory(device_, stagingMem, nullptr);

    batches_ = mesh.batches;
    BuildWorldBlocks(mesh);
    dynamicMeshes_ = mesh.dynamicMeshes;
    indexCount_ = static_cast<uint32_t>(mesh.indices.size());
    VK_LOGI("Escena BSP+Dyn subida a Vulkan 1.1: %zu verts (%.1f MB), %u tris, %zu lotes, %u mats, %u tex + %u lms + %u probes (%.1f MB VRAM)",
            mesh.vertices.size(), vBytes / (1024.0 * 1024.0),
            indexCount_ / 3, batches_.size(), matCount, okTex, okLm, okProbes, uploadedBytes / (1024.0 * 1024.0));
    return true;
}

bool VulkanContext::CreateInstance() {
    VkApplicationInfo appInfo{ VK_STRUCTURE_TYPE_APPLICATION_INFO };
    appInfo.pApplicationName = "BO1 Zombies Android VK";
    appInfo.applicationVersion = VK_MAKE_VERSION(0, 3, 0);
    appInfo.pEngineName = "BO1-Android-VK";
    appInfo.engineVersion = VK_MAKE_VERSION(0, 3, 0);
    appInfo.apiVersion = VK_API_VERSION_1_1;

    const char* extensions[] = {
        VK_KHR_SURFACE_EXTENSION_NAME,
        VK_KHR_ANDROID_SURFACE_EXTENSION_NAME
    };

    VkInstanceCreateInfo ci{ VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    ci.pApplicationInfo = &appInfo;
    ci.enabledExtensionCount = 2;
    ci.ppEnabledExtensionNames = extensions;
    return vkCreateInstance(&ci, nullptr, &instance_) == VK_SUCCESS;
}

bool VulkanContext::CreateSurface(ANativeWindow* window) {
    VkAndroidSurfaceCreateInfoKHR ci{ VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR };
    ci.window = window;
    return vkCreateAndroidSurfaceKHR(instance_, &ci, nullptr, &surface_) == VK_SUCCESS;
}

bool VulkanContext::PickPhysicalDevice() {
    uint32_t count = 0;
    vkEnumeratePhysicalDevices(instance_, &count, nullptr);
    if (count == 0) return false;
    std::vector<VkPhysicalDevice> devices(count);
    vkEnumeratePhysicalDevices(instance_, &count, devices.data());

    for (VkPhysicalDevice dev : devices) {
        uint32_t qCount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(dev, &qCount, nullptr);
        std::vector<VkQueueFamilyProperties> qProps(qCount);
        vkGetPhysicalDeviceQueueFamilyProperties(dev, &qCount, qProps.data());

        for (uint32_t i = 0; i < qCount; ++i) {
            VkBool32 presentSupport = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(dev, i, surface_, &presentSupport);
            if ((qProps[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && presentSupport) {
                physicalDevice_ = dev;
                graphicsQueueFamily_ = i;
                break;
            }
        }
        if (physicalDevice_ != VK_NULL_HANDLE) break;
    }
    if (physicalDevice_ == VK_NULL_HANDLE) return false;

    VkPhysicalDeviceProperties props{};
    VkPhysicalDeviceFeatures feats{};
    vkGetPhysicalDeviceProperties(physicalDevice_, &props);
    vkGetPhysicalDeviceFeatures(physicalDevice_, &feats);

    std::strncpy(caps_.deviceName, props.deviceName, sizeof(caps_.deviceName) - 1);
    caps_.apiVersion = props.apiVersion;
    caps_.supportsBC = feats.textureCompressionBC == VK_TRUE;
    caps_.supportsETC2 = feats.textureCompressionETC2 == VK_TRUE;
    caps_.supportsASTC = feats.textureCompressionASTC_LDR == VK_TRUE;
    return true;
}

bool VulkanContext::CreateLogicalDevice() {
    float priority = 1.0f;
    VkDeviceQueueCreateInfo qci{ VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
    qci.queueFamilyIndex = graphicsQueueFamily_;
    qci.queueCount = 1;
    qci.pQueuePriorities = &priority;

    const char* deviceExts[] = { VK_KHR_SWAPCHAIN_EXTENSION_NAME };

    VkDeviceCreateInfo dci{ VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = 1;
    dci.ppEnabledExtensionNames = deviceExts;

    if (vkCreateDevice(physicalDevice_, &dci, nullptr, &device_) != VK_SUCCESS) return false;
    vkGetDeviceQueue(device_, graphicsQueueFamily_, 0, &graphicsQueue_);
    return true;
}

void VulkanContext::DestroySwapchainResources() {
    if (device_ == VK_NULL_HANDLE) return;
    if (fxPipeline_)         { vkDestroyPipeline(device_, fxPipeline_, nullptr);         fxPipeline_ = VK_NULL_HANDLE; }
    if (multiplyPipeline_)   { vkDestroyPipeline(device_, multiplyPipeline_, nullptr);   multiplyPipeline_ = VK_NULL_HANDLE; }
    if (additivePipeline_)   { vkDestroyPipeline(device_, additivePipeline_, nullptr);   additivePipeline_ = VK_NULL_HANDLE; }
    if (decalAlphaPipeline_) { vkDestroyPipeline(device_, decalAlphaPipeline_, nullptr); decalAlphaPipeline_ = VK_NULL_HANDLE; }
    if (alphaBlendPipeline_) { vkDestroyPipeline(device_, alphaBlendPipeline_, nullptr); alphaBlendPipeline_ = VK_NULL_HANDLE; }
    if (alphaTestPipeline_)  { vkDestroyPipeline(device_, alphaTestPipeline_, nullptr);  alphaTestPipeline_ = VK_NULL_HANDLE; }
    if (culledWorldPipeline_)      { vkDestroyPipeline(device_, culledWorldPipeline_, nullptr);      culledWorldPipeline_ = VK_NULL_HANDLE; }
    if (worldPipeline_)      { vkDestroyPipeline(device_, worldPipeline_, nullptr);      worldPipeline_ = VK_NULL_HANDLE; }
    if (pipelineLayout_) { vkDestroyPipelineLayout(device_, pipelineLayout_, nullptr); pipelineLayout_ = VK_NULL_HANDLE; }
    for (auto fb : framebuffers_) vkDestroyFramebuffer(device_, fb, nullptr);
    DestroyPost();
    framebuffers_.clear();
    if (renderPass_)     { vkDestroyRenderPass(device_, renderPass_, nullptr); renderPass_ = VK_NULL_HANDLE; }
    if (depthImageView_) { vkDestroyImageView(device_, depthImageView_, nullptr); depthImageView_ = VK_NULL_HANDLE; }
    if (depthImage_)     { vkDestroyImage(device_, depthImage_, nullptr); depthImage_ = VK_NULL_HANDLE; }
    if (depthMemory_)    { vkFreeMemory(device_, depthMemory_, nullptr); depthMemory_ = VK_NULL_HANDLE; }
    for (auto iv : swapchainImageViews_) vkDestroyImageView(device_, iv, nullptr);
    swapchainImageViews_.clear();
    swapchainImages_.clear();
    if (swapchain_)      { vkDestroySwapchainKHR(device_, swapchain_, nullptr); swapchain_ = VK_NULL_HANDLE; }
}

bool VulkanContext::RecreateSwapchain(ANativeWindow* window) {
    if (!window || device_ == VK_NULL_HANDLE) return false;
    vkDeviceWaitIdle(device_);
    DestroySwapchainResources();
    if (commandPool_) {
        vkDestroyCommandPool(device_, commandPool_, nullptr);
        commandPool_ = VK_NULL_HANDLE;
        commandBuffers_.clear();
    }
    if (inFlightFence_)  { vkDestroyFence(device_, inFlightFence_, nullptr); inFlightFence_ = VK_NULL_HANDLE; }
    if (renderFinished_) { vkDestroySemaphore(device_, renderFinished_, nullptr); renderFinished_ = VK_NULL_HANDLE; }
    if (imageAvailable_) { vkDestroySemaphore(device_, imageAvailable_, nullptr); imageAvailable_ = VK_NULL_HANDLE; }

    if (!CreateSwapchain(window)) return false;
    if (!CreatePost() || !CreateDepthResources()) return false;
    if (!CreateRenderPassAndFramebuffers()) return false;
    if (!CreateWorldPipeline()) return false;
    if (!CreateCommandsAndSync()) return false;
    VK_LOGI("Swapchain recreado: %ux%u preTransform=0x%x", swapchainExtent_.width, swapchainExtent_.height, preTransform_);
    return true;
}

bool VulkanContext::CreateSwapchain(ANativeWindow* window) {
    VkSurfaceCapabilitiesKHR scaps{};
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physicalDevice_, surface_, &scaps);

    uint32_t fmtCount = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(physicalDevice_, surface_, &fmtCount, nullptr);
    std::vector<VkSurfaceFormatKHR> fmts(fmtCount);
    vkGetPhysicalDeviceSurfaceFormatsKHR(physicalDevice_, surface_, &fmtCount, fmts.data());

    VkSurfaceFormatKHR chosen = fmts[0];
    for (const auto& f : fmts) {
        if (f.format == VK_FORMAT_R8G8B8A8_UNORM && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            chosen = f;
            break;
        }
    }
    swapchainFormat_ = chosen.format;

    const uint32_t winW = static_cast<uint32_t>(std::max(1, ANativeWindow_getWidth(window)));
    const uint32_t winH = static_cast<uint32_t>(std::max(1, ANativeWindow_getHeight(window)));

    // Usar IDENTITY para que SurfaceFlinger rote correctamente el paisaje horizontal (sin rotar el mundo 90 grados)
    if (scaps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) {
        preTransform_ = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
        swapchainExtent_.width  = winW;
        swapchainExtent_.height = winH;
    } else {
        preTransform_ = scaps.currentTransform;
        if (scaps.currentExtent.width != UINT32_MAX) {
            swapchainExtent_ = scaps.currentExtent;
        } else {
            swapchainExtent_.width  = winW;
            swapchainExtent_.height = winH;
        }
    }

    // Respetar los limites min/max del surface
    swapchainExtent_.width  = std::max(scaps.minImageExtent.width,  std::min(scaps.maxImageExtent.width,  swapchainExtent_.width));
    swapchainExtent_.height = std::max(scaps.minImageExtent.height, std::min(scaps.maxImageExtent.height, swapchainExtent_.height));

    VK_LOGI("Surface caps: win=%ux%u currExt=%ux%u currXform=0x%x suppXform=0x%x -> chosen=%ux%u preXform=0x%x",
            winW, winH, scaps.currentExtent.width, scaps.currentExtent.height,
            scaps.currentTransform, scaps.supportedTransforms,
            swapchainExtent_.width, swapchainExtent_.height, preTransform_);

    uint32_t imgCount = scaps.minImageCount + 1;
    if (scaps.maxImageCount > 0 && imgCount > scaps.maxImageCount) imgCount = scaps.maxImageCount;

    VkCompositeAlphaFlagBitsKHR compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if (!(scaps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR)) {
        compositeAlpha = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
    }

    VkSwapchainCreateInfoKHR sci{ VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR };
    sci.surface = surface_;
    sci.minImageCount = imgCount;
    sci.imageFormat = swapchainFormat_;
    sci.imageColorSpace = chosen.colorSpace;
    sci.imageExtent = swapchainExtent_;
    sci.imageArrayLayers = 1;
    sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    sci.preTransform = preTransform_;
    sci.compositeAlpha = compositeAlpha;
    sci.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    sci.clipped = VK_TRUE;

    if (vkCreateSwapchainKHR(device_, &sci, nullptr, &swapchain_) != VK_SUCCESS) return false;

    uint32_t actualCount = 0;
    vkGetSwapchainImagesKHR(device_, swapchain_, &actualCount, nullptr);
    swapchainImages_.resize(actualCount);
    vkGetSwapchainImagesKHR(device_, swapchain_, &actualCount, swapchainImages_.data());

    swapchainImageViews_.resize(actualCount);
    for (uint32_t i = 0; i < actualCount; ++i) {
        VkImageViewCreateInfo ivci{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
        ivci.image = swapchainImages_[i];
        ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ivci.format = swapchainFormat_;
        ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        ivci.subresourceRange.levelCount = 1;
        ivci.subresourceRange.layerCount = 1;
        if (vkCreateImageView(device_, &ivci, nullptr, &swapchainImageViews_[i]) != VK_SUCCESS) return false;
    }
    return true;
}

bool VulkanContext::CreateDepthResources() {
    depthFormat_ = FindDepthFormat();
    VK_LOGI("Reversed Z depth format %d", depthFormat_);

    VkImageCreateInfo ici{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = depthFormat_;
    ici.extent = { post_.scene.width, post_.scene.height, 1 };
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(device_, &ici, nullptr, &depthImage_) != VK_SUCCESS) return false;

    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(device_, depthImage_, &req);
    uint32_t memType = FindMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (memType == UINT32_MAX) return false;

    VkMemoryAllocateInfo mai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = memType;
    if (vkAllocateMemory(device_, &mai, nullptr, &depthMemory_) != VK_SUCCESS) return false;
    if (vkBindImageMemory(device_, depthImage_, depthMemory_, 0) != VK_SUCCESS) return false;

    VkImageViewCreateInfo ivci{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    ivci.image = depthImage_;
    ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format = depthFormat_;
    ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    ivci.subresourceRange.levelCount = 1;
    ivci.subresourceRange.layerCount = 1;
    return vkCreateImageView(device_, &ivci, nullptr, &depthImageView_) == VK_SUCCESS;
}

bool VulkanContext::CreateRenderPassAndFramebuffers() {
    VkAttachmentDescription atts[2]{};
    atts[0].format = post_.format;
    atts[0].samples = VK_SAMPLE_COUNT_1_BIT;
    atts[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    atts[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    atts[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    atts[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    atts[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    atts[0].finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    atts[1].format = depthFormat_;
    atts[1].samples = VK_SAMPLE_COUNT_1_BIT;
    atts[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    atts[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    atts[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    atts[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    atts[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    atts[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

    VkAttachmentReference colorRef{ 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkAttachmentReference depthRef{ 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };

    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &colorRef;
    subpass.pDepthStencilAttachment = &depthRef;

    VkSubpassDependency dep{};
    dep.srcSubpass = VK_SUBPASS_EXTERNAL;
    dep.dstSubpass = 0;
    dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
    dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
    dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;

    VkRenderPassCreateInfo rpci{ VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
    rpci.attachmentCount = 2;
    rpci.pAttachments = atts;
    rpci.subpassCount = 1;
    rpci.pSubpasses = &subpass;
    rpci.dependencyCount = 1;
    rpci.pDependencies = &dep;
    if (vkCreateRenderPass(device_, &rpci, nullptr, &renderPass_) != VK_SUCCESS) return false;

    framebuffers_.resize(swapchainImageViews_.size());
    for (size_t i = 0; i < swapchainImageViews_.size(); ++i) {
        VkImageView views[2] = { post_.targets[0].view, depthImageView_ };
        VkFramebufferCreateInfo fbci{ VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
        fbci.renderPass = renderPass_;
        fbci.attachmentCount = 2;
        fbci.pAttachments = views;
        fbci.width = post_.scene.width;
        fbci.height = post_.scene.height;
        fbci.layers = 1;
        if (vkCreateFramebuffer(device_, &fbci, nullptr, &framebuffers_[i]) != VK_SUCCESS) return false;
    }
    return true;
}

bool VulkanContext::CreateDescriptorLayoutAndSampler() {
    VkDescriptorSetLayoutBinding matB[3]{};
    for (uint32_t i = 0; i < 3; ++i) {
        matB[i].binding = i;
        matB[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        matB[i].descriptorCount = 1;
        matB[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    VkDescriptorSetLayoutCreateInfo matDlci{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    matDlci.bindingCount = 3;
    matDlci.pBindings = matB;
    if (vkCreateDescriptorSetLayout(device_, &matDlci, nullptr, &matSetLayout_) != VK_SUCCESS) return false;

    VkDescriptorSetLayoutBinding b{};
    b.binding = 0;
    b.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    b.descriptorCount = 1;
    b.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

    VkDescriptorSetLayoutCreateInfo dlci{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    dlci.bindingCount = 1;
    dlci.pBindings = &b;
    if (vkCreateDescriptorSetLayout(device_, &dlci, nullptr, &texSetLayout_) != VK_SUCCESS) return false;

    VkDescriptorSetLayoutBinding lb{};
    lb.binding = 0;
    lb.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    lb.descriptorCount = 1;
    lb.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo ldlci{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    ldlci.bindingCount = 1;
    ldlci.pBindings = &lb;
    if (vkCreateDescriptorSetLayout(device_, &ldlci, nullptr, &lightUboSetLayout_) != VK_SUCCESS) return false;

    VkSamplerCreateInfo sci{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    sci.magFilter = VK_FILTER_LINEAR;
    sci.minFilter = VK_FILTER_LINEAR;
    sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    sci.maxLod = 1.0f;
    if (vkCreateSampler(device_, &sci, nullptr, &linearSampler_) != VK_SUCCESS) return false;

    sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    return vkCreateSampler(device_, &sci, nullptr, &cubeSampler_) == VK_SUCCESS;
}

bool VulkanContext::CreateWorldPipeline() {
    VkShaderModule vertMod = CreateShaderModule(kBspWorldVertSpv, sizeof(kBspWorldVertSpv));
    VkShaderModule fragMod = CreateShaderModule(kBspWorldFragSpv, sizeof(kBspWorldFragSpv));
    if (!vertMod || !fragMod) return false;

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vertMod;
    stages[0].pName = "main";

    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fragMod;
    stages[1].pName = "main";

    VkVertexInputBindingDescription binding{};
    binding.binding = 0;
    binding.stride = sizeof(bo1::BspVertex);
    binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

    VkVertexInputAttributeDescription attrs[6]{};
    attrs[0] = { 0, 0, VK_FORMAT_R32G32B32_SFLOAT,    offsetof(bo1::BspVertex, pos) };
    attrs[1] = { 1, 0, VK_FORMAT_R32G32B32_SFLOAT,    offsetof(bo1::BspVertex, normal) };
    attrs[2] = { 2, 0, VK_FORMAT_R32G32_SFLOAT,       offsetof(bo1::BspVertex, uv) };
    attrs[3] = { 3, 0, VK_FORMAT_R32G32B32_SFLOAT,    offsetof(bo1::BspVertex, color) };
    attrs[4] = { 4, 0, VK_FORMAT_R32G32_SFLOAT,       offsetof(bo1::BspVertex, lmUv) };
    attrs[5] = { 5, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(bo1::BspVertex, tangent) };

    VkPipelineVertexInputStateCreateInfo vi{ VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    vi.vertexBindingDescriptionCount = 1;
    vi.pVertexBindingDescriptions = &binding;
    vi.vertexAttributeDescriptionCount = 6;
    vi.pVertexAttributeDescriptions = attrs;

    VkPipelineInputAssemblyStateCreateInfo ia{ VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    VkViewport viewport{ 0.0f, 0.0f, (float)post_.scene.width, (float)post_.scene.height, 0.0f, 1.0f };
    VkRect2D scissor{ {0, 0}, post_.scene };
    VkPipelineViewportStateCreateInfo vp{ VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
    vp.viewportCount = 1;
    vp.pViewports = &viewport;
    vp.scissorCount = 1;
    vp.pScissors = &scissor;

    VkPipelineRasterizationStateCreateInfo rs{ VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms{ VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineDepthStencilStateCreateInfo ds{ VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
    ds.depthTestEnable = VK_TRUE;
    ds.depthWriteEnable = VK_TRUE;
    ds.depthCompareOp = VK_COMPARE_OP_GREATER;

    VkPipelineColorBlendAttachmentState cbAtt{};
    cbAtt.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                           VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo cb{ VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
    cb.attachmentCount = 1;
    cb.pAttachments = &cbAtt;

    VkPushConstantRange pcr{};
    pcr.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    pcr.offset = 0;
    pcr.size = sizeof(WorldPushConstants);

    VkDescriptorSetLayout setLayouts[4] = { matSetLayout_, texSetLayout_, texSetLayout_, lightUboSetLayout_ };
    VkPipelineLayoutCreateInfo plci{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    plci.setLayoutCount = 4;
    plci.pSetLayouts = setLayouts;
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &pcr;
    if (vkCreatePipelineLayout(device_, &plci, nullptr, &pipelineLayout_) != VK_SUCCESS) {
        vkDestroyShaderModule(device_, vertMod, nullptr);
        vkDestroyShaderModule(device_, fragMod, nullptr);
        return false;
    }

    VkGraphicsPipelineCreateInfo gpci{ VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
    gpci.stageCount = 2;
    gpci.pStages = stages;
    gpci.pVertexInputState = &vi;
    gpci.pInputAssemblyState = &ia;
    gpci.pViewportState = &vp;
    gpci.pRasterizationState = &rs;
    gpci.pMultisampleState = &ms;
    gpci.pDepthStencilState = &ds;
    gpci.pColorBlendState = &cb;
    gpci.layout = pipelineLayout_;
    gpci.renderPass = renderPass_;
    gpci.subpass = 0;

    struct FragSpecData {
        float alphaCutoff;
        int32_t blendMode;
    };
    const VkSpecializationMapEntry specEntries[2] = {
        { 0, offsetof(FragSpecData, alphaCutoff), sizeof(float) },
        { 1, offsetof(FragSpecData, blendMode),   sizeof(int32_t) }
    };
    auto createVariant = [&](float alphaCutoff, int32_t blendMode,
                             bool depthWrite, bool depthBias,
                             bool blendEnable, VkBlendFactor srcCol, VkBlendFactor dstCol,
                             VkPipeline& outPipe) -> VkResult {
        FragSpecData sd{ alphaCutoff, blendMode };
        VkSpecializationInfo specInfo{};
        specInfo.mapEntryCount = 2;
        specInfo.pMapEntries   = specEntries;
        specInfo.dataSize      = sizeof(sd);
        specInfo.pData         = &sd;
        stages[1].pSpecializationInfo = &specInfo;

        rs.depthBiasEnable         = depthBias ? VK_TRUE : VK_FALSE;
        rs.depthBiasConstantFactor = depthBias ? 2.0f : 0.0f;
        rs.depthBiasSlopeFactor    = depthBias ? 1.5f : 0.0f;
        ds.depthWriteEnable        = depthWrite ? VK_TRUE : VK_FALSE;

        cbAtt.blendEnable         = blendEnable ? VK_TRUE : VK_FALSE;
        cbAtt.srcColorBlendFactor = srcCol;
        cbAtt.dstColorBlendFactor = dstCol;
        cbAtt.colorBlendOp        = VK_BLEND_OP_ADD;
        cbAtt.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        cbAtt.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        cbAtt.alphaBlendOp        = VK_BLEND_OP_ADD;

        return vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &gpci, nullptr, &outPipe);
    };

    VkResult r = createVariant(0.0f, 0, true, false, false,
                               VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, worldPipeline_);
    if (r == VK_SUCCESS) {
        rs.cullMode = VK_CULL_MODE_BACK_BIT;
        rs.frontFace = VK_FRONT_FACE_CLOCKWISE;
        r = createVariant(0.0f, 0, true, false, false,
                          VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, culledWorldPipeline_);
        rs.cullMode = VK_CULL_MODE_NONE;
        rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        createVariant(0.45f, 0, true,  false, false,
                      VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, alphaTestPipeline_);
        createVariant(0.01f, 1, false, false, true,
                      VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, alphaBlendPipeline_);
        createVariant(0.01f, 1, false, true,  true,
                      VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, decalAlphaPipeline_);
        createVariant(0.01f, 2, false, true,  true,
                      VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE, additivePipeline_);
        createVariant(0.01f, 3, false, true,  true,
                      VK_BLEND_FACTOR_DST_COLOR, VK_BLEND_FACTOR_ZERO, multiplyPipeline_);
        createVariant(0.04f, 1, false, false, true,
                      VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, fxPipeline_);
    }
    vkDestroyShaderModule(device_, vertMod, nullptr);
    vkDestroyShaderModule(device_, fragMod, nullptr);
    return r == VK_SUCCESS;
}

bool VulkanContext::CreateCommandsAndSync() {
    VkCommandPoolCreateInfo cpci{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpci.queueFamilyIndex = graphicsQueueFamily_;
    if (vkCreateCommandPool(device_, &cpci, nullptr, &commandPool_) != VK_SUCCESS) return false;

    commandBuffers_.resize(framebuffers_.size());
    VkCommandBufferAllocateInfo cbai{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    cbai.commandPool = commandPool_;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = static_cast<uint32_t>(commandBuffers_.size());
    if (vkAllocateCommandBuffers(device_, &cbai, commandBuffers_.data()) != VK_SUCCESS) return false;

    VkSemaphoreCreateInfo sci{ VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    VkFenceCreateInfo fci{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;

    return vkCreateSemaphore(device_, &sci, nullptr, &imageAvailable_) == VK_SUCCESS &&
           vkCreateSemaphore(device_, &sci, nullptr, &renderFinished_) == VK_SUCCESS &&
           vkCreateFence(device_, &fci, nullptr, &inFlightFence_) == VK_SUCCESS;
}

bool VulkanContext::DrawWorldFrame(const float mvp[16], const float camPos[3],
                                   const std::vector<DynamicDrawCall>& worldDynDraws,
                                   const std::vector<DynamicDrawCall>& viewmodelDraws,
                                   const SkinnedWorldPass* skinnedWorld,
                                   const VisionUniforms* vision) {
    if (!ready_) return false;

    // Timeout finito (500 ms) para evitar deadlocks en cambios de superficie/barra del sistema
    if (vkWaitForFences(device_, 1, &inFlightFence_, VK_TRUE, 500000000ULL) != VK_SUCCESS) {
        return false;
    }

    // Upload animated DObj/XAnim skinned vertices & indices while GPU is guaranteed idle on them
    bool hasSkinnedPass = false;
    if (skinnedWorld && skinnedWorld->vertices && skinnedWorld->indices && skinnedWorld->batches &&
        skinnedWorld->vertexCount > 0 && skinnedWorld->indexCount > 0 && skinnedWorld->batchCount > 0 &&
        skinnedVertexMapped_ && skinnedIndexMapped_) {
        const uint32_t vCnt = std::min(skinnedWorld->vertexCount, kMaxSkinnedVerts);
        const uint32_t iCnt = std::min(skinnedWorld->indexCount,  kMaxSkinnedIndices);
        std::memcpy(skinnedVertexMapped_, skinnedWorld->vertices, static_cast<size_t>(vCnt) * sizeof(bo1::BspVertex));
        std::memcpy(skinnedIndexMapped_,  skinnedWorld->indices,  static_cast<size_t>(iCnt) * sizeof(uint32_t));
        hasSkinnedPass = true;
    }
    if (lightUboMapped_) {
        auto lights = skinnedWorld && skinnedWorld->lights ? *skinnedWorld->lights : bo1::GpuLightBlock{};
        lights.lightCount = std::min(lights.lightCount, uint32_t(graphics[Opt::Lights]));
        lights.pad[0] = graphics[Opt::Normal];
        lights.pad[1] = graphics[Opt::Scroll];
        lights.pad[2] = graphics[Opt::Debug];
        lights.lightGains[0] = graphics.gain(Opt::Baked);
        lights.lightGains[1] = graphics.gain(Opt::Models);
        lights.lightGains[2] = graphics.gain(Opt::Direct);
        lights.lightGains[3] = graphics.gain(Opt::Emissive);
        lights.materialGains[0] = graphics.gain(Opt::Specular);
        lights.materialGains[1] = graphics.gain(Opt::Reflection);
        lights.materialGains[2] = graphics.gain(Opt::Sky);
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        lights.materialGains[3] = float(ms % 100000) * 0.001f;
        std::memcpy(lightUboMapped_, &lights, sizeof(lights));
    }

    uint32_t imgIdx = 0;
    VkResult res = vkAcquireNextImageKHR(device_, swapchain_, 500000000ULL, imageAvailable_, VK_NULL_HANDLE, &imgIdx);
    if (res == VK_ERROR_OUT_OF_DATE_KHR) {
        return false; // el caller recrea el swapchain sin dejar el fence sin senalar!
    }
    if (res != VK_SUCCESS && res != VK_SUBOPTIMAL_KHR) {
        return false;
    }

    // Solo resetear el fence DESPUES de adquirir imagen con exito (evita deadlock permanente)
    vkResetFences(device_, 1, &inFlightFence_);

    VkCommandBuffer cmd = commandBuffers_[imgIdx];
    vkResetCommandBuffer(cmd, 0);

    VkCommandBufferBeginInfo bi{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    vkBeginCommandBuffer(cmd, &bi);

    const VisionUniforms defaultVis{};
    const VisionUniforms& vis = vision ? *vision : defaultVis;

    VkClearValue clears[2]{};
    // Like the world shader, store linear fog color before the HDR composite.
    for (int c = 0; c < 3; ++c) {
        const float fog = std::max(0.0f, std::min(1.0f, vis.fogColorDensity[c]));
        clears[0].color.float32[c] = fog * fog;
    }
    clears[0].color.float32[3] = 1.0f;
    clears[1].depthStencil = { 0.0f, 0 };

    VkRenderPassBeginInfo rpbi{ VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
    rpbi.renderPass = renderPass_;
    rpbi.framebuffer = framebuffers_[imgIdx];
    rpbi.renderArea.extent = post_.scene;
    rpbi.clearValueCount = 2;
    rpbi.pClearValues = clears;

    vkCmdBeginRenderPass(cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);

    if (worldPipeline_ && vertexBuffer_ && indexBuffer_ && !batches_.empty() && !materialSets_.empty()) {
        VkPipeline boundPipe = VK_NULL_HANDLE;
        auto selectPipeline = [&](bo1::MaterialRenderMode mode) -> VkPipeline {
            switch (mode) {
                case bo1::MaterialRenderMode::AlphaTest:  return alphaTestPipeline_  ? alphaTestPipeline_  : worldPipeline_;
                case bo1::MaterialRenderMode::AlphaBlend: return alphaBlendPipeline_ ? alphaBlendPipeline_ : worldPipeline_;
                case bo1::MaterialRenderMode::DecalAlpha: return decalAlphaPipeline_ ? decalAlphaPipeline_ : worldPipeline_;
                case bo1::MaterialRenderMode::Additive:   return additivePipeline_   ? additivePipeline_   : worldPipeline_;
                case bo1::MaterialRenderMode::Multiply:   return multiplyPipeline_   ? multiplyPipeline_   : worldPipeline_;
                default:                                  return worldPipeline_;
            }
        };
        auto bindPipe = [&](VkPipeline p) {
            if (p && p != boundPipe) {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
                boundPipe = p;
            }
        };

        bindPipe(worldPipeline_);
        if (lightUboSet_) {
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout_,
                                    3, 1, &lightUboSet_, 0, nullptr);
        }
        VkDeviceSize offset = 0;
        vkCmdBindVertexBuffers(cmd, 0, 1, &vertexBuffer_, &offset);
        vkCmdBindIndexBuffer(cmd, indexBuffer_, 0, VK_INDEX_TYPE_UINT32);

        constexpr VkShaderStageFlags kPushStages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

        WorldPushConstants pc{};
        std::memcpy(pc.mvp, mvp, sizeof(pc.mvp));
        pc.camPos[0] = camPos[0];
        pc.camPos[1] = camPos[1];
        pc.camPos[2] = camPos[2];
        pc.camPos[3] = vis.fogStart;
        std::memcpy(pc.filmTint,        vis.filmTint,        sizeof(pc.filmTint));
        std::memcpy(pc.filmParams,      vis.filmParams,      sizeof(pc.filmParams));
        std::memcpy(pc.fogColorDensity, vis.fogColorDensity, sizeof(pc.fogColorDensity));
        pc.fogColorDensity[3] *= graphics.gain(Opt::Fog);
        vkCmdPushConstants(cmd, pipelineLayout_, kPushStages, 0, sizeof(pc), &pc);

        VkDescriptorSet fallbackMat   = materialSets_[0];
        VkDescriptorSet fallbackLm    = (!lightmapTextures_.empty() && lightmapTextures_[0].descSet)
                                            ? lightmapTextures_[0].descSet : VK_NULL_HANDLE;
        VkDescriptorSet fallbackProbe = (!probeCubemaps_.empty() && probeCubemaps_[0].descSet)
                                            ? probeCubemaps_[0].descSet : VK_NULL_HANDLE;
        VkDescriptorSet boundLm       = VK_NULL_HANDLE;
        VkDescriptorSet boundProbe    = VK_NULL_HANDLE;
        auto bindLm = [&](uint32_t lmIdx) {
            VkDescriptorSet lmSet = (lmIdx < lightmapTextures_.size() && lightmapTextures_[lmIdx].descSet)
                                        ? lightmapTextures_[lmIdx].descSet : fallbackLm;
            if (lmSet && lmSet != boundLm) {
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout_,
                                        1, 1, &lmSet, 0, nullptr);
                boundLm = lmSet;
            }
        };
        auto bindProbe = [&](uint8_t probeIdx) {
            VkDescriptorSet pSet = (probeIdx < probeCubemaps_.size() && probeCubemaps_[probeIdx].descSet)
                                       ? probeCubemaps_[probeIdx].descSet : fallbackProbe;
            if (pSet && pSet != boundProbe) {
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout_,
                                        2, 1, &pSet, 0, nullptr);
                boundProbe = pSet;
            }
        };
        auto getMatSet = [&](uint32_t matIdx) -> VkDescriptorSet {
            return (matIdx < materialSets_.size() && materialSets_[matIdx]) ? materialSets_[matIdx] : fallbackMat;
        };

        auto isOpaqueMode = [](bo1::MaterialRenderMode m) {
            return m == bo1::MaterialRenderMode::Opaque || m == bo1::MaterialRenderMode::AlphaTest;
        };

        auto drawBatchesFiltered = [&](const std::vector<bo1::DrawBatch>& list, bool wantOpaque) {
            for (const auto& batch : list) {
                if (isOpaqueMode(batch.renderMode) != wantOpaque) continue;
                VkDescriptorSet ds = getMatSet(batch.textureIndex);
                if (!ds) continue;
                bindPipe(batch.cullBack ? culledWorldPipeline_ : selectPipeline(batch.renderMode));
                bindLm(batch.lightmapIndex);
                bindProbe(batch.reflectionProbeIndex);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout_,
                                        0, 1, &ds, 0, nullptr);
                vkCmdDrawIndexed(cmd, batch.indexCount, 1, batch.firstIndex, 0, 0);
            }
        };
        auto drawBatches = [&](const std::vector<bo1::DrawBatch>& list) {
            drawBatchesFiltered(list, true);
            drawBatchesFiltered(list, false);
        };

        // 1a. Mundo estatico OPACO + ALPHA-TEST (BSP con lightmaps reales + props estaticos)
        const bool cull = graphics[Opt::Cull] && !blocks_.empty();
        if (cull) CullWorld(mvp);
        const auto& world = cull ? visible_ : batches_;
        drawBatchesFiltered(world, true);

        // Asegurar pipeline opaco + set 1 en fallback blanco + probe 0 para pases dinamicos/skinned
        bindPipe(worldPipeline_);
        bindLm(0);
        bindProbe(0);

        // 2. Entidades dinamicas en espacio mundo (zombies reales, etc.)
        for (const auto& dc : worldDynDraws) {
            if (dc.meshIndex < 0 || dc.meshIndex >= static_cast<int>(dynamicMeshes_.size())) continue;
            WorldPushConstants dpc = pc;
            std::memcpy(dpc.mvp, dc.mvp, sizeof(dpc.mvp));
            dpc.camPos[0] = dc.camPos[0];
            dpc.camPos[1] = dc.camPos[1];
            dpc.camPos[2] = dc.camPos[2];
            dpc.camPos[3] = vis.fogStart;
            vkCmdPushConstants(cmd, pipelineLayout_, kPushStages, 0, sizeof(dpc), &dpc);
            drawBatches(dynamicMeshes_[dc.meshIndex].batches);
        }

        // 2b. Entidades animadas del servidor (pase OPACO antes de cristal/transparencias)
        bool hasSkinnedViewmodel = false;
        uint32_t skinnedWorldBatches = 0;
        uint32_t skinnedFxEnd = 0;
        if (hasSkinnedPass) {
            skinnedWorldBatches = std::min(skinnedWorld->worldBatchCount, skinnedWorld->batchCount);
            skinnedFxEnd = std::min(skinnedWorldBatches + skinnedWorld->fxBatchCount, skinnedWorld->batchCount);
            hasSkinnedViewmodel = (skinnedWorld->batchCount > skinnedFxEnd);

            VkDeviceSize skinOff = 0;
            vkCmdBindVertexBuffers(cmd, 0, 1, &skinnedVertexBuffer_, &skinOff);
            vkCmdBindIndexBuffer(cmd, skinnedIndexBuffer_, 0, VK_INDEX_TYPE_UINT32);
            vkCmdPushConstants(cmd, pipelineLayout_, kPushStages, 0, sizeof(pc), &pc);
            for (uint32_t bi = 0; bi < skinnedWorldBatches; ++bi) {
                const bo1::DrawBatch& batch = skinnedWorld->batches[bi];
                if (!isOpaqueMode(batch.renderMode)) continue;
                if (batch.firstIndex + batch.indexCount > kMaxSkinnedIndices) continue;
                VkDescriptorSet ds = getMatSet(batch.textureIndex);
                if (!ds) continue;
                bindPipe(selectPipeline(batch.renderMode));
                bindLm(batch.lightmapIndex);
                bindProbe(batch.reflectionProbeIndex);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout_,
                                        0, 1, &ds, 0, nullptr);
                vkCmdDrawIndexed(cmd, batch.indexCount, 1, batch.firstIndex, 0, 0);
            }
            // Re-enlazar buffers estaticos para el pase transparente del mundo
            vkCmdBindVertexBuffers(cmd, 0, 1, &vertexBuffer_, &offset);
            vkCmdBindIndexBuffer(cmd, indexBuffer_, 0, VK_INDEX_TYPE_UINT32);
        }

        // 1b. Mundo estatico TRANSPARENTE: decals, multiply, cristal (AlphaBlend) y tiza/halos (Additive)
        vkCmdPushConstants(cmd, pipelineLayout_, kPushStages, 0, sizeof(pc), &pc);
        drawBatchesFiltered(world, false);

        if (hasSkinnedPass) {
            VkDeviceSize skinOff = 0;
            vkCmdBindVertexBuffers(cmd, 0, 1, &skinnedVertexBuffer_, &skinOff);
            vkCmdBindIndexBuffer(cmd, skinnedIndexBuffer_, 0, VK_INDEX_TYPE_UINT32);
            for (uint32_t bi = 0; bi < skinnedWorldBatches; ++bi) {
                const bo1::DrawBatch& batch = skinnedWorld->batches[bi];
                if (isOpaqueMode(batch.renderMode)) continue;
                if (batch.firstIndex + batch.indexCount > kMaxSkinnedIndices) continue;
                VkDescriptorSet ds = getMatSet(batch.textureIndex);
                if (!ds) continue;
                bindPipe(selectPipeline(batch.renderMode));
                bindLm(batch.lightmapIndex);
                bindProbe(batch.reflectionProbeIndex);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout_,
                                        0, 1, &ds, 0, nullptr);
                vkCmdDrawIndexed(cmd, batch.indexCount, 1, batch.firstIndex, 0, 0);
            }
            bindLm(0);

            // 2c. Alpha-blended FX pass (muzzle flashes, sparks, zombie blood, explosions, bullet tracers)
            if (graphics[Opt::Particles] && skinnedFxEnd > skinnedWorldBatches && fxPipeline_) {
                bindPipe(fxPipeline_);
                for (uint32_t bi = skinnedWorldBatches; bi < skinnedFxEnd; ++bi) {
                    const bo1::DrawBatch& batch = skinnedWorld->batches[bi];
                    if (batch.firstIndex + batch.indexCount > kMaxSkinnedIndices) continue;
                    VkDescriptorSet ds = getMatSet(batch.textureIndex);
                    if (!ds) continue;
                    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout_,
                                            0, 1, &ds, 0, nullptr);
                    vkCmdDrawIndexed(cmd, batch.indexCount, 1, batch.firstIndex, 0, 0);
                }
            }
            bindPipe(worldPipeline_);

            // 3a. Viewmodel animado en 1a persona (manos del personaje + arma con XAnim real):
            // limpiar profundidad para evitar clipping con paredes
            if (hasSkinnedViewmodel) {
                VkClearAttachment clearDepth{};
                clearDepth.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
                clearDepth.clearValue.depthStencil = { 0.0f, 0 };
                VkClearRect clearRect{};
                clearRect.rect.offset = { 0, 0 };
                clearRect.rect.extent = post_.scene;
                clearRect.baseArrayLayer = 0;
                clearRect.layerCount = 1;
                vkCmdClearAttachments(cmd, 1, &clearDepth, 1, &clearRect);

                for (uint32_t bi = skinnedFxEnd; bi < skinnedWorld->batchCount; ++bi) {
                    const bo1::DrawBatch& batch = skinnedWorld->batches[bi];
                    if (batch.firstIndex + batch.indexCount > kMaxSkinnedIndices) continue;
                    VkDescriptorSet ds = getMatSet(batch.textureIndex);
                    if (!ds) continue;
                    bindPipe(selectPipeline(batch.renderMode));
                    bindProbe(batch.reflectionProbeIndex);
                    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout_,
                                            0, 1, &ds, 0, nullptr);
                    vkCmdDrawIndexed(cmd, batch.indexCount, 1, batch.firstIndex, 0, 0);
                }
            }

            // Re-enlazar buffers estaticos para el pase de viewmodel fallback
            vkCmdBindVertexBuffers(cmd, 0, 1, &vertexBuffer_, &offset);
            vkCmdBindIndexBuffer(cmd, indexBuffer_, 0, VK_INDEX_TYPE_UINT32);
        }

        // 3b. Arma en primera persona (fallback estatico solo si no hubo viewmodel animado con manos)
        if (!hasSkinnedViewmodel && !viewmodelDraws.empty()) {
            VkClearAttachment clearDepth{};
            clearDepth.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
            clearDepth.clearValue.depthStencil = { 0.0f, 0 };
            VkClearRect clearRect{};
            clearRect.rect.offset = { 0, 0 };
            clearRect.rect.extent = post_.scene;
            clearRect.baseArrayLayer = 0;
            clearRect.layerCount = 1;
            vkCmdClearAttachments(cmd, 1, &clearDepth, 1, &clearRect);

            for (const auto& vm : viewmodelDraws) {
                if (vm.meshIndex < 0 || vm.meshIndex >= static_cast<int>(dynamicMeshes_.size())) continue;
                WorldPushConstants vpc = pc;
                std::memcpy(vpc.mvp, vm.mvp, sizeof(vpc.mvp));
                vpc.camPos[0] = 0.0f; vpc.camPos[1] = 0.0f; vpc.camPos[2] = 0.0f; vpc.camPos[3] = 1.0f;
                vkCmdPushConstants(cmd, pipelineLayout_, kPushStages, 0, sizeof(vpc), &vpc);
                drawBatches(dynamicMeshes_[vm.meshIndex].batches);
            }
        }
    }

    vkCmdEndRenderPass(cmd);
    DrawPost(cmd, imgIdx, vis);
    vkEndCommandBuffer(cmd);

    VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo si{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
    si.waitSemaphoreCount = 1;
    si.pWaitSemaphores = &imageAvailable_;
    si.pWaitDstStageMask = &waitStage;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    si.signalSemaphoreCount = 1;
    si.pSignalSemaphores = &renderFinished_;

    if (vkQueueSubmit(graphicsQueue_, 1, &si, inFlightFence_) != VK_SUCCESS) return false;

    VkPresentInfoKHR pi{ VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &renderFinished_;
    pi.swapchainCount = 1;
    pi.pSwapchains = &swapchain_;
    pi.pImageIndices = &imgIdx;

    VkResult presRes = vkQueuePresentKHR(graphicsQueue_, &pi);
    // En Android con preTransform=IDENTITY (cuando el panel fisico es vertical),
    // vkQueuePresentKHR devuelve VK_SUBOPTIMAL_KHR en cada frame normal: NO recrear swapchain por SUBOPTIMAL.
    return (presRes == VK_SUCCESS || presRes == VK_SUBOPTIMAL_KHR);
}

} // namespace bo1::vk

namespace bo1::vk {
bool VulkanContext::CreatePost() {
    auto &p = post_;
    auto scaled = [&](unsigned n) { return std::max(1u, n * unsigned(graphics[Opt::Scale]) / 100); };
    p.scene = {scaled(swapchainExtent_.width), scaled(swapchainExtent_.height)};
    p.small = {std::max(1u, p.scene.width / 4), std::max(1u, p.scene.height / 4)};
    bool bloom = graphics[Opt::Bloom] > 0;
    VkFormatProperties props{};
    vkGetPhysicalDeviceFormatProperties(physicalDevice_, VK_FORMAT_R16G16B16A16_SFLOAT, &props);
    constexpr auto required = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT |
                              VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                              VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    p.format = (props.optimalTilingFeatures & required) == required ? VK_FORMAT_R16G16B16A16_SFLOAT
                                                                    : VK_FORMAT_R8G8B8A8_UNORM;
    VK_LOGI("Graphics %d: %ux%u format %d bloom %d", graphics[Opt::Scale], p.scene.width, p.scene.height, p.format, bloom);
    for (int i = 0; i < (bloom ? 3 : 1); ++i) {
        auto &t = p.targets[i];
        auto extent = i ? p.small : p.scene;
        VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = p.format;
        ici.extent = {extent.width, extent.height, 1};
        ici.mipLevels = 1;
        ici.arrayLayers = 1;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (vkCreateImage(device_, &ici, nullptr, &t.image) != VK_SUCCESS)
            return false;

        VkMemoryRequirements req{};
        vkGetImageMemoryRequirements(device_, t.image, &req);
        uint32_t memType = FindMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (memType == UINT32_MAX)
            return false;

        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = memType;
        if (vkAllocateMemory(device_, &mai, nullptr, &t.memory) != VK_SUCCESS)
            return false;
        if (vkBindImageMemory(device_, t.image, t.memory, 0) != VK_SUCCESS)
            return false;

        VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view.image = t.image;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = p.format;
        view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        if (vkCreateImageView(device_, &view, nullptr, &t.view))
            return false;
    }
    VkSamplerCreateInfo sampler{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sampler.minFilter = sampler.magFilter = VK_FILTER_LINEAR;
    sampler.addressModeU = sampler.addressModeV = sampler.addressModeW =
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vkCreateSampler(device_, &sampler, nullptr, &p.sampler))
        return false;
    VkDescriptorSetLayoutBinding bindings[2]{};
    for (unsigned i = 0; i < 2; ++i)
        bindings[i] = {i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT,
                       nullptr};
    VkDescriptorSetLayoutCreateInfo dl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dl.bindingCount = 2;
    dl.pBindings = bindings;
    if (vkCreateDescriptorSetLayout(device_, &dl, nullptr, &p.layout))
        return false;
    VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8};
    VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool.maxSets = 4;
    pool.poolSizeCount = 1;
    pool.pPoolSizes = &size;
    if (vkCreateDescriptorPool(device_, &pool, nullptr, &p.pool))
        return false;
    for (int i = bloom ? 0 : 3; i < 4; ++i) {
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = p.pool;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &p.layout;
        if (vkAllocateDescriptorSets(device_, &ai, &p.sets[i]))
            return false;
        for (unsigned b = 0; b < 2; ++b) {
            int input = i == 3 ? (b && bloom ? 1 : 0) : i;
            VkDescriptorImageInfo image{p.sampler, p.targets[input].view,
                                        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            write.dstSet = p.sets[i];
            write.dstBinding = b;
            write.descriptorCount = 1;
            write.descriptorType = size.type;
            write.pImageInfo = &image;
            vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);
        }
    }
    VkPushConstantRange range{VK_SHADER_STAGE_FRAGMENT_BIT, 0, 128};
    VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout.setLayoutCount = 1;
    layout.pSetLayouts = &p.layout;
    layout.pushConstantRangeCount = 1;
    layout.pPushConstantRanges = &range;
    if (vkCreatePipelineLayout(device_, &layout, nullptr, &p.pipelineLayout))
        return false;

    for (int last = bloom ? 0 : 1; last < 2; ++last) {
        auto extent = last ? swapchainExtent_ : p.small;
        auto &pass = last ? p.present : p.blur;
        VkAttachmentDescription attachment{};
        attachment.format = last ? swapchainFormat_ : p.format;
        attachment.samples = VK_SAMPLE_COUNT_1_BIT;
        attachment.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachment.finalLayout =
            last ? VK_IMAGE_LAYOUT_PRESENT_SRC_KHR : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription sub{};
        sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub.colorAttachmentCount = 1;
        sub.pColorAttachments = &ref;
        VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        rp.attachmentCount = rp.subpassCount = 1;
        rp.pAttachments = &attachment;
        rp.pSubpasses = &sub;
        if (vkCreateRenderPass(device_, &rp, nullptr, &pass))
            return false;
        if (last)
            p.output.resize(swapchainImageViews_.size());
        for (size_t i = 0; i < (last ? p.output.size() : 2); ++i) {
            VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
            fb.renderPass = pass;
            fb.attachmentCount = fb.layers = 1;
            fb.pAttachments = last ? &swapchainImageViews_[i] : &p.targets[i + 1].view;
            fb.width = extent.width;
            fb.height = extent.height;
            if (vkCreateFramebuffer(device_, &fb, nullptr, last ? &p.output[i] : &p.targets[i + 1].fb))
                return false;
        }
        VkPipelineShaderStageCreateInfo stages[2]{};
        for (auto &stage : stages) {
            stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            stage.pName = "main";
        }
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = CreateShaderModule(kPostVert, sizeof(kPostVert));
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = CreateShaderModule(kPostFrag, sizeof(kPostFrag));
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia{
            VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkViewport viewport{0, 0, float(extent.width), float(extent.height), 0, 1};
        VkRect2D rect{{0, 0}, extent};
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount = vp.scissorCount = 1;
        vp.pViewports = &viewport;
        vp.pScissors = &rect;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.lineWidth = 1;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState blend{};
        blend.colorWriteMask = 15;
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = 1;
        cb.pAttachments = &blend;
        VkGraphicsPipelineCreateInfo pipeline{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        pipeline.stageCount = 2;
        pipeline.pStages = stages;
        pipeline.pVertexInputState = &vi;
        pipeline.pInputAssemblyState = &ia;
        pipeline.pViewportState = &vp;
        pipeline.pRasterizationState = &rs;
        pipeline.pMultisampleState = &ms;
        pipeline.pColorBlendState = &cb;
        pipeline.layout = p.pipelineLayout;
        pipeline.renderPass = pass;
        bool ok =
            stages[0].module && stages[1].module &&
            !vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &pipeline, nullptr, &p.pipelines[last]);
        for (auto &stage : stages)
            vkDestroyShaderModule(device_, stage.module, nullptr);
        if (!ok)
            return false;
    }
    return true;
}

void VulkanContext::DrawPost(VkCommandBuffer cmd, uint32_t index, const VisionUniforms &vis) {
    auto &p = post_;
    struct Params {
        bo1::engine::FilmGrade grade;
        int mode;
        float strength, threshold, spread;
        float exposure, saturation, contrast, vignette;
        float rays, sharp;
        int debug;
        float unused;
    } pc{};
    static_assert(sizeof(pc) == 128);
    pc.grade = vis.grade;
    if (!graphics[Opt::Film]) pc.grade.contrast[3] = 0;
    pc.strength = p.blur ? graphics.gain(Opt::Bloom) : 0.f;
    pc.threshold = graphics.gain(Opt::Threshold);
    pc.spread = graphics.gain(Opt::Spread);
    pc.exposure = graphics.gain(Opt::Exposure);
    pc.saturation = graphics.gain(Opt::Saturation);
    pc.contrast = graphics.gain(Opt::Contrast);
    pc.vignette = graphics.gain(Opt::Vignette);
    pc.rays = graphics.gain(Opt::Rays);
    pc.sharp = graphics.gain(Opt::Sharp);
    pc.debug = graphics[Opt::Debug];
    for (int mode = p.blur ? 0 : 3; mode < 4; ++mode) {
        // Publish color writes and finish sampling A before reusing it for vertical blur.
        VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        constexpr auto stages =
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        vkCmdPipelineBarrier(cmd, stages, stages, 0, 1, &barrier, 0, nullptr, 0, nullptr);
        bool last = mode == 3;
        VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        begin.renderPass = last ? p.present : p.blur;
        begin.framebuffer = last ? p.output[index] : p.targets[mode == 1 ? 2 : 1].fb;
        begin.renderArea.extent = last ? swapchainExtent_ : p.small;
        vkCmdBeginRenderPass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p.pipelines[last]);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p.pipelineLayout, 0, 1, &p.sets[mode],
                                0, nullptr);
        pc.mode = mode;
        vkCmdPushConstants(cmd, p.pipelineLayout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), &pc);
        vkCmdDraw(cmd, 3, 1, 0, 0);
        vkCmdEndRenderPass(cmd);
    }
}

void VulkanContext::DestroyPost() {
    auto &p = post_;
    for (auto pipeline : p.pipelines)
        vkDestroyPipeline(device_, pipeline, nullptr);
    vkDestroyPipelineLayout(device_, p.pipelineLayout, nullptr);
    vkDestroyDescriptorPool(device_, p.pool, nullptr);
    vkDestroyDescriptorSetLayout(device_, p.layout, nullptr);
    vkDestroySampler(device_, p.sampler, nullptr);
    for (auto fb : p.output)
        vkDestroyFramebuffer(device_, fb, nullptr);
    for (auto &t : p.targets) {
        vkDestroyFramebuffer(device_, t.fb, nullptr);
        vkDestroyImageView(device_, t.view, nullptr);
        vkDestroyImage(device_, t.image, nullptr);
        vkFreeMemory(device_, t.memory, nullptr);
    }
    vkDestroyRenderPass(device_, p.present, nullptr);
    vkDestroyRenderPass(device_, p.blur, nullptr);
    p = Post{};
}
} // namespace bo1::vk
