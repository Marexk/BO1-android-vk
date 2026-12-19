#version 450

layout(location = 0) out vec3 outColor;

const vec2 POSITIONS[3] = vec2[](
    vec2( 0.0, -0.5),
    vec2( 0.5,  0.5),
    vec2(-0.5,  0.5)
);

const vec3 COLORS[3] = vec3[](
    vec3(0.9, 0.15, 0.1),
    vec3(0.1, 0.85, 0.25),
    vec3(0.1, 0.45, 0.95)
);

void main() {
    gl_Position = vec4(POSITIONS[gl_VertexIndex], 0.0, 1.0);
    outColor = COLORS[gl_VertexIndex];
}
