#pragma once
#include "platform/bo1_visionset.h"

#include <vulkan/vulkan.h>
#include "graphics_options.h"
#include "platform/bo1_db_bridge.h"
#include <cstdint>
#include <vector>

struct ANativeWindow;

namespace bo1::vk {

struct DeviceCapabilities {
    char deviceName[VK_MAX_PHYSICAL_DEVICE_NAME_SIZE]{};
    uint32_t apiVersion = 0;
    bool supportsBC = false;
    bool supportsETC2 = false;
    bool supportsASTC = false;
};

struct WorldPushConstants {
    float mvp[16];
    float camPos[4];
    float filmTint[4];
    float filmParams[4];
    float fogColorDensity[4];
};
static_assert(sizeof(WorldPushConstants) == 128, "WorldPushConstants must fit Vulkan 128-byte minimum");

struct VisionUniforms {
    bo1::engine::FilmGrade grade{};
    float filmTint[4]        = { 1.0f, 1.0f, 1.0f, 0.0f };
    float filmParams[4]      = { 1.0f, 1.0f, 0.0f, 0.92f };
    float fogColorDensity[4] = { 0.008f, 0.009f, 0.012f, 0.00055f };
    float fogStart           = 120.0f;
};

struct GpuTexture {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkDescriptorSet descSet = VK_NULL_HANDLE;
};

struct DynamicDrawCall {
    int meshIndex = -1;
    float mvp[16]{};
    float camPos[3]{ 0.0f, 0.0f, 0.0f };
};

struct SkinnedWorldPass {
    const bo1::BspVertex* vertices = nullptr;
    uint32_t vertexCount = 0;
    const uint32_t* indices = nullptr;
    uint32_t indexCount = 0;
    const bo1::DrawBatch* batches = nullptr;
    uint32_t batchCount = 0;
    uint32_t worldBatchCount = 0; // batches[0..worldBatchCount-1] = opaque world/entities
    uint32_t fxBatchCount = 0;    // batches[worldBatchCount..worldBatchCount+fxBatchCount-1] = alpha-blended FX
    const bo1::GpuLightBlock* lights = nullptr;
};

class VulkanContext {
public:
    bool Init(ANativeWindow* window);
    void Shutdown();

    bool UploadWorldMesh(const bo1::LoadedWorldMesh& mesh);
    void ClearWorldMesh();

    bool DrawWorldFrame(const float mvp[16], const float camPos[3],
                        const std::vector<DynamicDrawCall>& worldDynDraws,
                        const std::vector<DynamicDrawCall>& viewmodelDraws,
                        const SkinnedWorldPass* skinnedWorld = nullptr,
                        const VisionUniforms* vision = nullptr);
    bool RecreateSwapchain(ANativeWindow* window);

    bool IsReady() const { return ready_; }
    uint32_t Width() const { return swapchainExtent_.width; }
    uint32_t Height() const { return swapchainExtent_.height; }
    VkSurfaceTransformFlagBitsKHR PreTransform() const { return preTransform_; }
    uint32_t IndexCount() const { return indexCount_; }
    const DeviceCapabilities& Caps() const { return caps_; }

    GraphicsOptions graphics;
private:
    struct Target {
        VkImage image{};
        VkDeviceMemory memory{};
        VkImageView view{};
        VkFramebuffer fb{};
    };
    struct Post {
        VkExtent2D scene{}, small{};
        VkFormat format{};
        Target targets[3]{};
        VkSampler sampler{};
        VkRenderPass blur{}, present{};
        VkDescriptorSetLayout layout{};
        VkDescriptorPool pool{};
        VkDescriptorSet sets[4]{};
        VkPipelineLayout pipelineLayout{};
        VkPipeline pipelines[2]{};
        std::vector<VkFramebuffer> output;
    } post_;
    bool CreatePost();
    void DestroyPost();
    void DrawPost(VkCommandBuffer cmd, uint32_t index, const VisionUniforms& vis);
    bool CreateInstance();
    bool CreateSurface(ANativeWindow* window);
    bool PickPhysicalDevice();
    bool CreateLogicalDevice();
    bool CreateSwapchain(ANativeWindow* window);
    bool CreateDepthResources();
    bool CreateRenderPassAndFramebuffers();
    bool CreateDescriptorLayoutAndSampler();
    bool CreateWorldPipeline();
    bool CreateCommandsAndSync();

    uint32_t FindMemoryType(uint32_t typeBits, VkMemoryPropertyFlags props) const;
    VkFormat FindDepthFormat() const;
    VkShaderModule CreateShaderModule(const uint32_t* code, size_t sizeBytes) const;
    bool CreateHostBuffer(VkDeviceSize size, VkBufferUsageFlags usage,
                          VkBuffer& outBuf, VkDeviceMemory& outMem, const void* initData);
    bool UploadSingleTexture(const bo1::RgbaTexture& tex,
                             VkBuffer stagingBuf, VkDeviceMemory stagingMem,
                             VkCommandBuffer cmd, GpuTexture& outGpu);
    bool UploadSingleCubemap(const bo1::CubemapTexture& cube,
                             VkBuffer stagingBuf, VkDeviceMemory stagingMem,
                             VkCommandBuffer cmd, GpuTexture& outGpu);

    VkInstance instance_ = VK_NULL_HANDLE;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkPhysicalDevice physicalDevice_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    uint32_t graphicsQueueFamily_ = UINT32_MAX;
    VkQueue graphicsQueue_ = VK_NULL_HANDLE;

    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkFormat swapchainFormat_ = VK_FORMAT_UNDEFINED;
    VkExtent2D swapchainExtent_{};
    VkSurfaceTransformFlagBitsKHR preTransform_ = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    std::vector<VkImage> swapchainImages_;
    std::vector<VkImageView> swapchainImageViews_;

    void DestroySwapchainResources();

    VkFormat depthFormat_ = VK_FORMAT_UNDEFINED;
    VkImage depthImage_ = VK_NULL_HANDLE;
    VkDeviceMemory depthMemory_ = VK_NULL_HANDLE;
    VkImageView depthImageView_ = VK_NULL_HANDLE;

    VkRenderPass renderPass_ = VK_NULL_HANDLE;
    std::vector<VkFramebuffer> framebuffers_;

    VkDescriptorSetLayout matSetLayout_      = VK_NULL_HANDLE; // set 0: diffuse + normal + specular
    VkDescriptorSetLayout texSetLayout_      = VK_NULL_HANDLE; // set 1: lightmap, set 2: reflection probe cubemap
    VkDescriptorSetLayout lightUboSetLayout_ = VK_NULL_HANDLE; // set 3: dynamic + primary lights UBO
    VkSampler linearSampler_ = VK_NULL_HANDLE;
    VkSampler cubeSampler_   = VK_NULL_HANDLE;
    VkDescriptorPool texDescPool_ = VK_NULL_HANDLE;
    VkDescriptorPool lightUboPool_ = VK_NULL_HANDLE;
    VkDescriptorSet  lightUboSet_  = VK_NULL_HANDLE;
    VkBuffer         lightUboBuffer_ = VK_NULL_HANDLE;
    VkDeviceMemory   lightUboMemory_ = VK_NULL_HANDLE;
    void*            lightUboMapped_ = nullptr;
    std::vector<GpuTexture> textures_;
    std::vector<VkDescriptorSet> materialSets_;
    std::vector<GpuTexture> lightmapTextures_;
    std::vector<GpuTexture> probeCubemaps_;
    std::vector<bo1::DrawBatch> batches_;
    struct WorldBlock {
        float lo[3], hi[3];
        uint32_t batch, first, count;
    };
    std::vector<WorldBlock> blocks_;
    std::vector<bo1::DrawBatch> visible_;
    bool reportVisibility_ = false;
    void BuildWorldBlocks(const bo1::LoadedWorldMesh& mesh);
    void CullWorld(const float mvp[16]);
    std::vector<bo1::DynamicMeshDef> dynamicMeshes_;

    VkPipelineLayout pipelineLayout_ = VK_NULL_HANDLE;
    VkPipeline culledWorldPipeline_ = VK_NULL_HANDLE;
    VkPipeline worldPipeline_        = VK_NULL_HANDLE; // MaterialRenderMode::Opaque
    VkPipeline alphaTestPipeline_    = VK_NULL_HANDLE; // MaterialRenderMode::AlphaTest
    VkPipeline alphaBlendPipeline_   = VK_NULL_HANDLE; // MaterialRenderMode::AlphaBlend (glass)
    VkPipeline decalAlphaPipeline_   = VK_NULL_HANDLE; // MaterialRenderMode::DecalAlpha (polygon offset)
    VkPipeline additivePipeline_     = VK_NULL_HANDLE; // MaterialRenderMode::Additive (chalk, halos)
    VkPipeline multiplyPipeline_     = VK_NULL_HANDLE; // MaterialRenderMode::Multiply (dirt/scorch)
    VkPipeline fxPipeline_           = VK_NULL_HANDLE; // FX billboards

    VkBuffer vertexBuffer_ = VK_NULL_HANDLE;
    VkDeviceMemory vertexMemory_ = VK_NULL_HANDLE;
    VkBuffer indexBuffer_ = VK_NULL_HANDLE;
    VkDeviceMemory indexMemory_ = VK_NULL_HANDLE;
    uint32_t indexCount_ = 0;

    // Streaming host-visible buffers for real-time DObj/XAnim skinned entities (zombies, corpses, items, script_models)
    static constexpr uint32_t kMaxSkinnedVerts   = 262144u;
    static constexpr uint32_t kMaxSkinnedIndices = 524288u;
    VkBuffer skinnedVertexBuffer_ = VK_NULL_HANDLE;
    VkDeviceMemory skinnedVertexMemory_ = VK_NULL_HANDLE;
    void* skinnedVertexMapped_ = nullptr;
    VkBuffer skinnedIndexBuffer_ = VK_NULL_HANDLE;
    VkDeviceMemory skinnedIndexMemory_ = VK_NULL_HANDLE;
    void* skinnedIndexMapped_ = nullptr;

    VkCommandPool commandPool_ = VK_NULL_HANDLE;
    std::vector<VkCommandBuffer> commandBuffers_;
    VkSemaphore imageAvailable_ = VK_NULL_HANDLE;
    VkSemaphore renderFinished_ = VK_NULL_HANDLE;
    VkFence inFlightFence_ = VK_NULL_HANDLE;

    DeviceCapabilities caps_{};
    bool ready_ = false;
};

} // namespace bo1::vk
