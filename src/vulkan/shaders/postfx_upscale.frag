#version 450
// The Vulkan twin of kUpscaleFragment in src/gfx/post_process.cpp.
layout(std140, set = 0, binding = 0) uniform Block {
    vec2 uSourceSize;
    float uHistoryValid;
    float uHistoryBlend;
    mat4 uHistoryTransform;
    float uDepthValid;
} u;
layout(set = 1, binding = 0) uniform sampler2D uSource;
layout(set = 1, binding = 1) uniform sampler2D uHistory;
layout(set = 1, binding = 2) uniform sampler2D uPrevDepth;
layout(set = 1, binding = 3) uniform sampler2D uCurDepth;
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 fragColor;
float crKernel(float x) {
    x = abs(x);
    if (x < 1.0) return (1.5 * x - 2.5) * x * x + 1.0;
    if (x < 2.0) return ((-0.5 * x + 2.5) * x - 4.0) * x + 2.0;
    return 0.0;
}
vec3 crWeights(float f) {
    vec3 w = vec3(crKernel(-1.0 - f), crKernel(-f), crKernel(1.0 - f));
    float s = w.x + w.y + w.z;
    return s > 0.0001 ? w / s : vec3(0.0, 1.0, 0.0);
}
void main() {
    vec2 srcSize = max(u.uSourceSize, vec2(1.0));
    vec2 pos = vUv * srcSize;
    vec2 center = floor(pos - 0.5) + 0.5;
    vec2 f = pos - center;
    vec3 wx = crWeights(f.x);
    vec3 wy = crWeights(f.y);
    vec3 col = vec3(0.0);
    vec3 nbrMin = vec3(1.0);
    vec3 nbrMax = vec3(0.0);
    for (int j = 0; j < 3; ++j) {
        for (int i = 0; i < 3; ++i) {
            vec2 samplePos = center + vec2(float(i - 1), float(j - 1));
            float wxi = i == 0 ? wx.x : (i == 1 ? wx.y : wx.z);
            float wyj = j == 0 ? wy.x : (j == 1 ? wy.y : wy.z);
            vec3 sampleCol = texture(uSource, samplePos / srcSize).rgb;
            col += sampleCol * (wxi * wyj);
            nbrMin = min(nbrMin, sampleCol);
            nbrMax = max(nbrMax, sampleCol);
        }
    }
    if (u.uHistoryValid > 0.5) {
        vec4 hp = u.uHistoryTransform * vec4(vUv, 1.0, 0.0);
        if (abs(hp.z) > 0.00001) {
            vec2 huv = hp.xy / hp.z;
            if (huv.x >= 0.0 && huv.x <= 1.0 && huv.y >= 0.0 && huv.y <= 1.0) {
                vec3 hist = texture(uHistory, huv).rgb;
                hist = clamp(hist, nbrMin, nbrMax);
                float blend = clamp(u.uHistoryBlend, 0.0, 0.9);
                if (u.uDepthValid > 0.5) {
                    float dCur = texture(uCurDepth, vUv).r;
                    float dPrev = texture(uPrevDepth, huv).r;
                    float rel = abs(dCur - dPrev) / max(max(dCur, 1e-4), max(dPrev, 1e-4));
                    blend *= 1.0 - smoothstep(0.05, 0.25, rel);
                }
                col = mix(col, hist, blend);
            }
        }
    }
    fragColor = vec4(clamp(col, 0.0, 1.0), 1.0);
}
