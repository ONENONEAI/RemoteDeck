#version 440

layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 fragColor;

layout(binding = 1) uniform sampler2D texY;
layout(binding = 2) uniform sampler2D texUV;

// GPU BT.709 limited-range NV12 -> RGB conversion (zero CPU color conversion)
void main() {
    float y = (texture(texY, vUv).r - 0.0627451) * 1.16438356;
    vec2 uv = texture(texUV, vUv).rg - vec2(0.5, 0.5);

    float r = y + 1.79274107 * uv.y;
    float g = y - 0.21324861 * uv.x - 0.53290933 * uv.y;
    float b = y + 2.11240179 * uv.x;

    fragColor = vec4(clamp(vec3(r, g, b), 0.0, 1.0), 1.0);
}
