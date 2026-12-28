#version 450
// The Vulkan twin of kFrameGenFragment in src/gfx/post_process.cpp.
layout(std140, set = 0, binding = 0) uniform Block {
    float uDepthValid;
    float uAlpha;
    float uUseReproj;
    mat4 uHistoryTransform;
    vec2 uFrameSize;
} u;
layout(set = 1, binding = 0) uniform sampler2D uCur;
layout(set = 1, binding = 1) uniform sampler2D uPrev;
layout(set = 1, binding = 2) uniform sampler2D uPrevDepth;
layout(set = 1, binding = 3) uniform sampler2D uCurDepth;
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 fragColor;
float luma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }
void main() {
    vec3 cur = texture(uCur, vUv).rgb;
    vec2 framePx = 1.0 / max(u.uFrameSize, vec2(1.0));
    vec3 prev;
    if (u.uUseReproj > 0.5) {
        vec4 hp = u.uHistoryTransform * vec4(vUv, 1.0, 0.0);
        vec2 puv = abs(hp.z) > 0.00001 ? hp.xy / hp.z : vUv;
        bool inside = puv.x >= 0.0 && puv.x <= 1.0 && puv.y >= 0.0 && puv.y <= 1.0;
        if (!inside) puv = vUv;
        float confidence = inside ? 1.0 : 0.0;
        if (u.uDepthValid > 0.5 && inside) {
            float dCur = texture(uCurDepth, vUv).r;
            float dPrev = texture(uPrevDepth, puv).r;
            confidence *= 1.0 - clamp(abs(dCur - dPrev) * 12.0, 0.0, 1.0);
        }
        prev = mix(cur, texture(uPrev, puv).rgb, confidence);
    } else {
        vec3 pl = texture(uPrev, vUv - vec2(framePx.x, 0.0)).rgb;
        vec3 pr = texture(uPrev, vUv + vec2(framePx.x, 0.0)).rgb;
        vec3 pd = texture(uPrev, vUv - vec2(0.0, framePx.y)).rgb;
        vec3 pu = texture(uPrev, vUv + vec2(0.0, framePx.y)).rgb;
        float pcL = luma(texture(uPrev, vUv).rgb);
        float pAvg = 0.25 * (luma(pl) + luma(pr) + luma(pd) + luma(pu));
        float cL = luma(texture(uCur, vUv - vec2(framePx.x, 0.0)).rgb);
        float cR = luma(texture(uCur, vUv + vec2(framePx.x, 0.0)).rgb);
        float cD = luma(texture(uCur, vUv - vec2(0.0, framePx.y)).rgb);
        float cU = luma(texture(uCur, vUv + vec2(0.0, framePx.y)).rgb);
        float cAvg = 0.25 * (cL + cR + cD + cU);
        float dt = 0.5 * ((luma(cur) - pcL) + (cAvg - pAvg));
        vec2 grad = 0.25 * vec2((cR - cL) + (luma(pr) - luma(pl)), (cU - cD) + (luma(pu) - luma(pd)));
        vec2 flow = -grad * dt / (dot(grad, grad) + 0.0005);
        flow = clamp(flow, vec2(-1.5), vec2(1.5));
        vec2 puv = clamp(vUv + flow * framePx * (1.0 - u.uAlpha), vec2(0.0), vec2(1.0));
        prev = texture(uPrev, puv).rgb;
    }
    fragColor = vec4(mix(prev, cur, clamp(u.uAlpha, 0.0, 1.0)), 1.0);
}
