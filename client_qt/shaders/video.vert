#version 440

layout(location = 0) in vec2 inPos;
layout(location = 1) in vec2 inUv;

layout(location = 0) out vec2 vUv;

layout(std140, binding = 0) uniform RenderParams {
    vec2 scale;
    vec2 pad;
} ubo;

void main() {
    vUv = inUv;
    gl_Position = vec4(inPos * ubo.scale, 0.0, 1.0);
}
