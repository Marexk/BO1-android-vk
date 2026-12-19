#version 450

layout(push_constant) uniform PushConstants {
    mat4 mvp;
    vec4 camPos;
    vec4 filmTint;
    vec4 filmParams;
    vec4 fogColorDensity;
} pc;

layout(location = 0) in vec3 inPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUv;
layout(location = 3) in vec3 inColor;
layout(location = 4) in vec2 inLmUv;
layout(location = 5) in vec4 inTangent;

layout(location = 0) out vec3 fragColor;
layout(location = 1) out vec3 fragNormal;
layout(location = 2) out vec2 fragUv;
layout(location = 3) out float fragDist;
layout(location = 4) out vec3 fragViewDir;
layout(location = 5) out vec2 fragLmUv;
layout(location = 6) out vec4 fragTangent;
layout(location = 7) out vec3 fragWorldPos;

void main() {
    gl_Position = pc.mvp * vec4(inPos, 1.0);
    fragColor = inColor;
    fragNormal = inNormal;
    fragUv = inUv;
    vec3 toCam = pc.camPos.xyz - inPos;
    fragDist = length(toCam);
    fragViewDir = toCam;
    fragLmUv = inLmUv;
    fragTangent = inTangent;
    fragWorldPos = inPos;
}
