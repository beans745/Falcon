#include "falcon/gfx/post_process.hpp"

#include "falcon/gfx/gfx_backend.hpp"
#include "falcon/util/log.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <exception>
#include <string>
#include <utility>

namespace falcon {
namespace {

// GL 3.x depth/stencil constants (gl.hpp only names what the classic paths needed).
constexpr gl::GLenum kDepthStencilFormat = 0x88F0;       // GL_DEPTH24_STENCIL8
constexpr gl::GLenum kDepthStencil = 0x84F9;             // GL_DEPTH_STENCIL
constexpr gl::GLenum kUnsignedInt248 = 0x84FA;           // GL_UNSIGNED_INT_24_8
constexpr gl::GLenum kDepthStencilAttachment = 0x821A;   // GL_DEPTH_STENCIL_ATTACHMENT
constexpr gl::GLenum kTexture2 = 0x84C2;                 // GL_TEXTURE2 (gl.hpp only names TEXTURE0/TEXTURE1)
constexpr gl::GLenum kTexture3 = 0x84C3;                 // GL_TEXTURE3

// The fraction of the reprojected history the temporal upscale keeps each frame (DLSS 5 path).
constexpr float kTemporalHistoryBlend = 0.25f;

// Leaves every texture unit the passes touch empty and GL_TEXTURE0 active, so the caller's
// raw bind calls start from a known unit.
void resetTextureUnits() {
    gl::ActiveTexture(kTexture3);
    gl::BindTexture(gl::TEXTURE_2D, 0);
    gl::ActiveTexture(kTexture2);
    gl::BindTexture(gl::TEXTURE_2D, 0);
    gl::ActiveTexture(gl::TEXTURE1);
    gl::BindTexture(gl::TEXTURE_2D, 0);
    gl::ActiveTexture(gl::TEXTURE0);
    gl::BindTexture(gl::TEXTURE_2D, 0);
}

const char* const kFullscreenVertex =
    "#version 330 core\n"
    "out vec2 vUv;\n"
    "void main() {\n"
    "    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));\n"
    "    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n"
    "    vUv = p;\n"
    "}\n";

// 3x3 Catmull-Rom-style bicubic upscale. Each tap is one source texel around the nearest texel;
// the cubic kernel weights are evaluated at the sub-texel position and renormalised. With history
// valid (DLSS 5 experimental), the previous upscaled frame is looked up through the camera-delta
// UV transform, clamped to the current neighbourhood against ghosting, and blended in.
const char* const kUpscaleFragment =
    "#version 330 core\n"
    "in vec2 vUv;\n"
    "uniform sampler2D uSource;\n"
    "uniform vec2 uSourceSize;\n"
    "uniform sampler2D uHistory;\n"
    "uniform float uHistoryValid;\n"
    "uniform float uHistoryBlend;\n"
    "uniform mat4 uHistoryTransform;\n"
    "out vec4 fragColor;\n"
    "float crKernel(float x) {\n"
    "    x = abs(x);\n"
    "    if (x < 1.0) return (1.5 * x - 2.5) * x * x + 1.0;\n"
    "    if (x < 2.0) return ((-0.5 * x + 2.5) * x - 4.0) * x + 2.0;\n"
    "    return 0.0;\n"
    "}\n"
    "vec3 crWeights(float f) {\n"
    "    vec3 w = vec3(crKernel(-1.0 - f), crKernel(-f), crKernel(1.0 - f));\n"
    "    float s = w.x + w.y + w.z;\n"
    "    return s > 0.0001 ? w / s : vec3(0.0, 1.0, 0.0);\n"
    "}\n"
    "void main() {\n"
    "    vec2 srcSize = max(uSourceSize, vec2(1.0));\n"
    "    vec2 pos = vUv * srcSize;\n"
    "    vec2 center = floor(pos - 0.5) + 0.5;\n"
    "    vec2 f = pos - center;\n"
    "    vec3 wx = crWeights(f.x);\n"
    "    vec3 wy = crWeights(f.y);\n"
    "    vec3 col = vec3(0.0);\n"
    "    for (int j = 0; j < 3; ++j) {\n"
    "        for (int i = 0; i < 3; ++i) {\n"
    "            vec2 samplePos = center + vec2(float(i - 1), float(j - 1));\n"
    "            float wxi = i == 0 ? wx.x : (i == 1 ? wx.y : wx.z);\n"
    "            float wyj = j == 0 ? wy.x : (j == 1 ? wy.y : wy.z);\n"
    "            col += texture(uSource, samplePos / srcSize).rgb * (wxi * wyj);\n"
    "        }\n"
    "    }\n"
    "    if (uHistoryValid > 0.5) {\n"
    "        vec4 hp = uHistoryTransform * vec4(vUv, 1.0, 0.0);\n"
    "        if (abs(hp.z) > 0.00001) {\n"
    "            vec2 huv = hp.xy / hp.z;\n"
    "            if (huv.x >= 0.0 && huv.x <= 1.0 && huv.y >= 0.0 && huv.y <= 1.0) {\n"
    "                vec3 hist = texture(uHistory, huv).rgb;\n"
    "                hist = clamp(hist, col - 0.125, col + 0.125);\n"
    "                col = mix(col, hist, clamp(uHistoryBlend, 0.0, 0.9));\n"
    "            }\n"
    "        }\n"
    "    }\n"
    "    fragColor = vec4(clamp(col, 0.0, 1.0), 1.0);\n"
    "}\n";

// RCAS-style contrast-adaptive sharpening: an unsharp mask over the 4-neighbour cross, damped in
// very flat and very high-contrast areas, and clamped to the 3x3 neighbourhood min/max so edges
// gain crispness without ringing.
const char* const kRcasFragment =
    "#version 330 core\n"
    "in vec2 vUv;\n"
    "uniform sampler2D uSource;\n"
    "uniform vec2 uTargetSize;\n"
    "uniform float uSharpness;\n"
    "out vec4 fragColor;\n"
    "void main() {\n"
    "    vec2 px = 1.0 / max(uTargetSize, vec2(1.0));\n"
    "    vec3 c = texture(uSource, vUv).rgb;\n"
    "    vec3 n = texture(uSource, vUv + vec2(0.0, -px.y)).rgb;\n"
    "    vec3 s = texture(uSource, vUv + vec2(0.0, px.y)).rgb;\n"
    "    vec3 w = texture(uSource, vUv + vec2(-px.x, 0.0)).rgb;\n"
    "    vec3 e = texture(uSource, vUv + vec2(px.x, 0.0)).rgb;\n"
    "    vec3 nw = texture(uSource, vUv + vec2(-px.x, -px.y)).rgb;\n"
    "    vec3 ne = texture(uSource, vUv + vec2(px.x, -px.y)).rgb;\n"
    "    vec3 sw = texture(uSource, vUv + vec2(-px.x, px.y)).rgb;\n"
    "    vec3 se = texture(uSource, vUv + vec2(px.x, px.y)).rgb;\n"
    "    vec3 mn = min(min(min(nw, n), min(ne, w)), min(min(c, e), min(sw, s)));\n"
    "    mn = min(mn, se);\n"
    "    vec3 mx = max(max(max(nw, n), max(ne, w)), max(max(c, e), max(sw, s)));\n"
    "    mx = max(mx, se);\n"
    "    vec3 blur = (n + s + w + e) * 0.25;\n"
    "    vec3 detail = c - blur;\n"
    "    float range = max(max(mx.r, mx.g), mx.b) - min(min(mn.r, mn.g), mn.b);\n"
    "    float contrast = smoothstep(0.02, 0.25, range) * (1.0 - 0.35 * smoothstep(0.45, 1.0, range));\n"
    "    float amount = uSharpness * (0.75 + 0.5 * contrast);\n"
    "    vec3 sharpened = c + detail * amount;\n"
    "    fragColor = vec4(clamp(sharpened, mn, mx), 1.0);\n"
    "}\n";

const char* const kCopyFragment =
    "#version 330 core\n"
    "in vec2 vUv;\n"
    "uniform sampler2D uSource;\n"
    "out vec4 fragColor;\n"
    "void main() {\n"
    "    fragColor = texture(uSource, vUv);\n"
    "}\n";

// Frame generation: blends the previous and the current full-resolution world frame. With camera
// matrices (or an explicit history transform) the previous frame is looked up through the
// camera-delta reprojection, falling back to the same pixel off-screen, with an optional depth
// check that backs away from the previous frame at disocclusions. Without camera data a small
// optical-flow-like estimate of local motion (luminance gradients between the two frames) shifts
// the previous sample along the estimated motion.
const char* const kFrameGenFragment =
    "#version 330 core\n"
    "in vec2 vUv;\n"
    "uniform sampler2D uPrev;\n"
    "uniform sampler2D uCur;\n"
    "uniform sampler2D uPrevDepth;\n"
    "uniform sampler2D uCurDepth;\n"
    "uniform float uDepthValid;\n"
    "uniform float uAlpha;\n"
    "uniform float uUseReproj;\n"
    "uniform mat4 uHistoryTransform;\n"
    "uniform vec2 uFrameSize;\n"
    "out vec4 fragColor;\n"
    "float luma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }\n"
    "void main() {\n"
    "    vec3 cur = texture(uCur, vUv).rgb;\n"
    "    vec2 framePx = 1.0 / max(uFrameSize, vec2(1.0));\n"
    "    vec3 prev;\n"
    "    if (uUseReproj > 0.5) {\n"
    "        vec4 hp = uHistoryTransform * vec4(vUv, 1.0, 0.0);\n"
    "        vec2 puv = abs(hp.z) > 0.00001 ? hp.xy / hp.z : vUv;\n"
    "        bool inside = puv.x >= 0.0 && puv.x <= 1.0 && puv.y >= 0.0 && puv.y <= 1.0;\n"
    "        if (!inside) puv = vUv;\n"
    "        float confidence = inside ? 1.0 : 0.0;\n"
    "        if (uDepthValid > 0.5 && inside) {\n"
    "            float dCur = texture(uCurDepth, vUv).r;\n"
    "            float dPrev = texture(uPrevDepth, puv).r;\n"
    "            confidence *= 1.0 - clamp(abs(dCur - dPrev) * 12.0, 0.0, 1.0);\n"
    "        }\n"
    "        prev = mix(cur, texture(uPrev, puv).rgb, confidence);\n"
    "    } else {\n"
    "        vec3 pl = texture(uPrev, vUv - vec2(framePx.x, 0.0)).rgb;\n"
    "        vec3 pr = texture(uPrev, vUv + vec2(framePx.x, 0.0)).rgb;\n"
    "        vec3 pd = texture(uPrev, vUv - vec2(0.0, framePx.y)).rgb;\n"
    "        vec3 pu = texture(uPrev, vUv + vec2(0.0, framePx.y)).rgb;\n"
    "        float pcL = luma(texture(uPrev, vUv).rgb);\n"
    "        float pAvg = 0.25 * (luma(pl) + luma(pr) + luma(pd) + luma(pu));\n"
    "        float cL = luma(texture(uCur, vUv - vec2(framePx.x, 0.0)).rgb);\n"
    "        float cR = luma(texture(uCur, vUv + vec2(framePx.x, 0.0)).rgb);\n"
    "        float cD = luma(texture(uCur, vUv - vec2(0.0, framePx.y)).rgb);\n"
    "        float cU = luma(texture(uCur, vUv + vec2(0.0, framePx.y)).rgb);\n"
    "        float cAvg = 0.25 * (cL + cR + cD + cU);\n"
    "        float dt = 0.5 * ((luma(cur) - pcL) + (cAvg - pAvg));\n"
    "        vec2 grad = 0.25 * vec2((cR - cL) + (luma(pr) - luma(pl)), (cU - cD) + (luma(pu) - luma(pd)));\n"
    "        vec2 flow = -grad * dt / (dot(grad, grad) + 0.0005);\n"
    "        flow = clamp(flow, vec2(-1.5), vec2(1.5));\n"
    "        vec2 puv = clamp(vUv + flow * framePx * (1.0 - uAlpha), vec2(0.0), vec2(1.0));\n"
    "        prev = texture(uPrev, puv).rgb;\n"
    "    }\n"
    "    fragColor = vec4(mix(prev, cur, clamp(uAlpha, 0.0, 1.0)), 1.0);\n"
    "}\n";

// Column-major 4x4 inverse (row-major Gauss-Jordan internally). Returns false if singular.
bool invert4x4(const float* m, double out[16]) {
    double a[4][8];
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            a[r][c] = static_cast<double>(m[c * 4 + r]);
            a[r][4 + c] = r == c ? 1.0 : 0.0;
        }
    }
    for (int col = 0; col < 4; ++col) {
        int pivot = col;
        for (int r = col + 1; r < 4; ++r) {
            if (std::fabs(a[r][col]) > std::fabs(a[pivot][col])) pivot = r;
        }
        if (std::fabs(a[pivot][col]) < 1e-12) return false;
        if (pivot != col) {
            for (int c = 0; c < 8; ++c) std::swap(a[pivot][c], a[col][c]);
        }
        const double div = a[col][col];
        for (int c = 0; c < 8; ++c) a[col][c] /= div;
        for (int r = 0; r < 4; ++r) {
            if (r == col) continue;
            const double f = a[r][col];
            if (f == 0.0) continue;
            for (int c = 0; c < 8; ++c) a[r][c] -= f * a[col][c];
        }
    }
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) out[c * 4 + r] = a[r][4 + c];
    }
    return true;
}

}  // namespace

// ---- pure helpers (post_process_config.hpp) ------------------------------------------------

float upscalingScale(UpscalingMode mode) {
    switch (mode) {
        case UpscalingMode::Off: return 1.0f;
        case UpscalingMode::Quality: return 0.77f;
        case UpscalingMode::Balanced: return 0.67f;
        case UpscalingMode::Performance: return 0.58f;
        case UpscalingMode::UltraPerformance: return 0.50f;
    }
    return 1.0f;
}

RenderSize computeRenderSize(int outputWidth, int outputHeight, UpscalingMode mode) {
    if (outputWidth <= 0 || outputHeight <= 0) return {0, 0};
    if (mode == UpscalingMode::Off) return {outputWidth, outputHeight};
    const float scale = upscalingScale(mode);
    const int width = std::max(16, static_cast<int>(std::lround(static_cast<double>(outputWidth) * scale)));
    const int height = std::max(16, static_cast<int>(std::lround(static_cast<double>(outputHeight) * scale)));
    return {width, height};
}

float sharpnessAmount(int sharpness0to100) {
    return static_cast<float>(std::clamp(sharpness0to100, 0, 100)) / 100.0f;
}

PostProcessSettings resolvePostProcessSettings(UpscalingMode upscalingMode, int sharpness0to100, bool frameGeneration, bool dlss5Experimental) {
    PostProcessSettings settings;
    settings.sharpness = sharpnessAmount(sharpness0to100);
    settings.dlss5 = dlss5Experimental;
    if (dlss5Experimental) {
        // The experimental DLSS 5 path needs both pieces: upscaling (a preset to pick the internal
        // size) and frame generation. With no preset chosen, Quality is used.
        settings.upscaling = true;
        settings.upscalingMode = upscalingMode == UpscalingMode::Off ? UpscalingMode::Quality : upscalingMode;
        settings.frameGeneration = true;
        settings.temporalAccumulation = true;
        settings.jitterAware = true;
    } else {
        settings.upscaling = upscalingMode != UpscalingMode::Off;
        settings.upscalingMode = upscalingMode;
        settings.frameGeneration = frameGeneration;
        settings.temporalAccumulation = false;
        settings.jitterAware = false;
    }
    return settings;
}

bool composeHistoryTransform(const float* previousViewProj16, const float* currentViewProj16, float* outMatrix4x4ColumnMajor) {
    if (previousViewProj16 == nullptr || currentViewProj16 == nullptr || outMatrix4x4ColumnMajor == nullptr) return false;
    double inv[16];
    if (!invert4x4(currentViewProj16, inv)) return false;
    // M = previous * inverse(current), column-major multiply.
    double M[16] = {};
    for (int c = 0; c < 4; ++c) {
        for (int r = 0; r < 4; ++r) {
            double sum = 0.0;
            for (int k = 0; k < 4; ++k) sum += static_cast<double>(previousViewProj16[k * 4 + r]) * inv[c * 4 + k];
            M[c * 4 + r] = sum;
        }
    }
    const auto a = [&M](int r, int c) { return M[c * 4 + r]; };
    const double a00 = a(0, 0), a01 = a(0, 1), a03 = a(0, 3);
    const double a10 = a(1, 0), a11 = a(1, 1), a13 = a(1, 3);
    const double a30 = a(3, 0), a31 = a(3, 1), a33 = a(3, 3);
    // UV (u, v) -> NDC (2u-1, 2v-1) -> previous clip through M -> previous NDC -> previous UV,
    // with the assumed clip w current = 1 and z contribution dropped (camera-delta approximation).
    double h[3][3];
    h[0][0] = a00 + a30;
    h[0][1] = a01 + a31;
    h[0][2] = 0.5 * (a03 - a00 - a01 + a33 - a30 - a31);
    h[1][0] = a10 + a30;
    h[1][1] = a11 + a31;
    h[1][2] = 0.5 * (a13 - a10 - a11 + a33 - a30 - a31);
    h[2][0] = 2.0 * a30;
    h[2][1] = 2.0 * a31;
    h[2][2] = a33 - a30 - a31;
    if (std::fabs(h[2][0]) + std::fabs(h[2][1]) + std::fabs(h[2][2]) < 1e-12) return false;
    // Normalise so the denominator is well conditioned when it can be.
    const double norm = std::fabs(h[2][2]) > 1e-9 ? h[2][2] : 1.0;
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) h[r][c] /= norm;
    }
    for (int i = 0; i < 16; ++i) outMatrix4x4ColumnMajor[i] = 0.0f;
    // The shader multiplies mat4 * vec4(uv, 1.0, 0.0): the 3x3 homography sits in columns 0..2,
    // column 2 being the homogeneous translation/denominator column.
    outMatrix4x4ColumnMajor[0] = static_cast<float>(h[0][0]);
    outMatrix4x4ColumnMajor[1] = static_cast<float>(h[1][0]);
    outMatrix4x4ColumnMajor[2] = static_cast<float>(h[2][0]);
    outMatrix4x4ColumnMajor[4] = static_cast<float>(h[0][1]);
    outMatrix4x4ColumnMajor[5] = static_cast<float>(h[1][1]);
    outMatrix4x4ColumnMajor[6] = static_cast<float>(h[2][1]);
    outMatrix4x4ColumnMajor[8] = static_cast<float>(h[0][2]);
    outMatrix4x4ColumnMajor[9] = static_cast<float>(h[1][2]);
    outMatrix4x4ColumnMajor[10] = static_cast<float>(h[2][2]);
    outMatrix4x4ColumnMajor[15] = 1.0f;
    return true;
}

// ---- PostProcessPipeline -------------------------------------------------------------------

PostProcessPipeline::PostProcessPipeline() = default;

PostProcessPipeline::~PostProcessPipeline() { reset(); }

bool PostProcessPipeline::available() const {
    if (shaderFailed_) return false;
    const GfxBackendCaps& caps = gfxCaps();
    return caps.offscreenTargets && caps.shaderPacks;
}

void PostProcessPipeline::fail(const char* why) {
    active_ = false;
    discardHistory();
    const std::string message = why != nullptr ? why : "post-processing unavailable";
    if (error_ != message) {
        error_ = message;
        log::warn("postfx", "%s", error_.c_str());
    } else {
        error_ = message;
    }
}

bool PostProcessPipeline::ensureShaders() {
    if (shadersReady_) return true;
    if (shaderFailed_) return false;
    if (vao_ == 0) {
        gl::GenVertexArrays(1, &vao_);
        if (vao_ == 0) {
            shaderFailed_ = true;
            error_ = "could not create a vertex array for post-processing";
            log::warn("postfx", "%s", error_.c_str());
            return false;
        }
    }
    try {
        upscaleProg_ = ShaderProgram("postfx-upscale", kFullscreenVertex, kUpscaleFragment);
        rcasProg_ = ShaderProgram("postfx-rcas", kFullscreenVertex, kRcasFragment);
        copyProg_ = ShaderProgram("postfx-copy", kFullscreenVertex, kCopyFragment);
        frameGenProg_ = ShaderProgram("postfx-framegen", kFullscreenVertex, kFrameGenFragment);
    } catch (const std::exception& e) {
        shaderFailed_ = true;
        error_ = std::string("post-processing shaders could not be created: ") + e.what();
        log::warn("postfx", "%s", error_.c_str());
        upscaleProg_ = ShaderProgram();
        rcasProg_ = ShaderProgram();
        copyProg_ = ShaderProgram();
        frameGenProg_ = ShaderProgram();
        return false;
    }
    shadersReady_ = true;
    return true;
}

void PostProcessPipeline::destroyTarget(Target& target) {
    if (target.fbo != 0) gl::DeleteFramebuffers(1, &target.fbo);
    if (target.color != 0) gl::DeleteTextures(1, &target.color);
    if (target.depth != 0) gl::DeleteTextures(1, &target.depth);
    target = Target{};
}

bool PostProcessPipeline::ensureTarget(Target& target, int width, int height, bool withDepth) {
    if (width <= 0 || height <= 0) return false;
    if (target.fbo != 0 && target.width == width && target.height == height && target.hasDepth == withDepth) return true;
    destroyTarget(target);
    target.width = width;
    target.height = height;
    target.hasDepth = withDepth;

    gl::GenTextures(1, &target.color);
    gl::BindTexture(gl::TEXTURE_2D, target.color);
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, static_cast<gl::GLint>(gl::LINEAR));
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, static_cast<gl::GLint>(gl::LINEAR));
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, static_cast<gl::GLint>(gl::CLAMP_TO_EDGE));
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, static_cast<gl::GLint>(gl::CLAMP_TO_EDGE));
    gl::TexImage2D(gl::TEXTURE_2D, 0, static_cast<gl::GLint>(gl::RGBA8), width, height, 0, gl::RGBA, gl::UNSIGNED_BYTE, nullptr);

    gl::GenFramebuffers(1, &target.fbo);
    gl::BindFramebuffer(gl::FRAMEBUFFER, target.fbo);
    gl::FramebufferTexture2D(gl::FRAMEBUFFER, gl::COLOR_ATTACHMENT0, gl::TEXTURE_2D, target.color, 0);
    if (withDepth) {
        gl::GenTextures(1, &target.depth);
        gl::BindTexture(gl::TEXTURE_2D, target.depth);
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, static_cast<gl::GLint>(gl::NEAREST));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, static_cast<gl::GLint>(gl::NEAREST));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, static_cast<gl::GLint>(gl::CLAMP_TO_EDGE));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, static_cast<gl::GLint>(gl::CLAMP_TO_EDGE));
        gl::TexImage2D(gl::TEXTURE_2D, 0, static_cast<gl::GLint>(kDepthStencilFormat), width, height, 0, kDepthStencil, kUnsignedInt248, nullptr);
        gl::FramebufferTexture2D(gl::FRAMEBUFFER, kDepthStencilAttachment, gl::TEXTURE_2D, target.depth, 0);
    }
    const gl::GLenum status = gl::CheckFramebufferStatus(gl::FRAMEBUFFER);
    gl::BindTexture(gl::TEXTURE_2D, 0);
    gl::BindFramebuffer(gl::FRAMEBUFFER, 0);
    if (target.fbo == 0 || target.color == 0 || status != gl::FRAMEBUFFER_COMPLETE) {
        destroyTarget(target);
        return false;
    }
    return true;
}

bool PostProcessPipeline::beginFrame(int outputWidth, int outputHeight, int internalWidth, int internalHeight, const PostProcessSettings& settings) {
    active_ = false;
    currentCaptured_ = false;
    settings_ = settings;
    outW_ = std::max(outputWidth, 1);
    outH_ = std::max(outputHeight, 1);
    internalW_ = std::max(internalWidth, 1);
    internalH_ = std::max(internalHeight, 1);

    const bool wantsUpscale = settings_.upscaling || internalW_ != outW_ || internalH_ != outH_;
    const bool wantsTemporal = settings_.temporalAccumulation && wantsUpscale;
    const bool wantsFrameGen = settings_.frameGeneration;
    if (!wantsUpscale && !wantsFrameGen) {
        error_.clear();
        discardHistory();
        return false;
    }
    if (shaderFailed_) return false;
    const GfxBackendCaps& caps = gfxCaps();
    if (!caps.offscreenTargets || !caps.shaderPacks) {
        fail("upscaling and frame generation need the OpenGL renderer's off-screen targets and runtime shaders");
        return false;
    }
    if (!ensureShaders()) {
        discardHistory();
        return false;
    }

    if (!ensureTarget(scene_, internalW_, internalH_, true)) {
        fail("could not create the scaled scene framebuffer (colour + depth24stencil8)");
        return false;
    }
    if (wantsTemporal) {
        if (!ensureTarget(accum_[0], outW_, outH_, false) || !ensureTarget(accum_[1], outW_, outH_, false)) {
            fail("could not create the temporal accumulation framebuffers");
            return false;
        }
    } else if (!ensureTarget(resolved_, outW_, outH_, false)) {
        fail("could not create the full-resolution upscale framebuffer");
        return false;
    }
    if (wantsFrameGen) {
        if (!ensureTarget(frames_[0], outW_, outH_, false) || !ensureTarget(frames_[1], outW_, outH_, false)) {
            fail("could not create the frame generation history framebuffers");
            return false;
        }
    }

    // History bookkeeping. Changing sizes, or switching frame generation / temporal accumulation
    // on or off, drops stale history so a generated or accumulated frame never blends a frame from
    // a different resolution or an unrelated moment.
    const bool sizeChange = !sized_ || outW_ != prevOutW_ || outH_ != prevOutH_ || internalW_ != prevInternalW_ || internalH_ != prevInternalH_;
    const bool toggleFrameGen = wantsFrameGen != prevWantsFrameGen_;
    const bool toggleTemporal = wantsTemporal != prevWantsTemporal_;
    if (sizeChange) {
        sized_ = true;
        prevOutW_ = outW_;
        prevOutH_ = outH_;
        prevInternalW_ = internalW_;
        prevInternalH_ = internalH_;
        frameWrite_ = 0;
        frameCount_ = 0;
        prevFrameValid_ = false;
        lastFrameCaptured_ = false;
        swappedThisFrame_ = false;
        accumWrite_ = 0;
        accumValid_ = false;
    } else if (toggleFrameGen) {
        frameWrite_ = 0;
        frameCount_ = 0;
        prevFrameValid_ = false;
        lastFrameCaptured_ = false;
        swappedThisFrame_ = false;
    } else if (swappedThisFrame_) {
        swappedThisFrame_ = false;  // swapHistory() already advanced the history this cycle
    } else {
        if (lastFrameCaptured_ && wantsFrameGen) {
            frameCount_ = std::min(2, frameCount_ + 1);
            frameWrite_ ^= 1;
        }
        lastFrameCaptured_ = false;
        prevFrameValid_ = wantsFrameGen && frameCount_ >= 1;
    }
    if (toggleTemporal || !wantsTemporal) {
        accumWrite_ = 0;
        accumValid_ = false;
    }
    prevWantsFrameGen_ = wantsFrameGen;
    prevWantsTemporal_ = wantsTemporal;

    active_ = true;
    error_.clear();
    return true;
}

bool PostProcessPipeline::beginFrame(int outputWidth, int outputHeight, const PostProcessSettings& settings) {
    const bool upscale = settings.upscaling || settings.dlss5;
    const UpscalingMode mode = upscale ? (settings.upscalingMode == UpscalingMode::Off ? UpscalingMode::Quality : settings.upscalingMode) : UpscalingMode::Off;
    const RenderSize internal = computeRenderSize(outputWidth, outputHeight, mode);
    return beginFrame(outputWidth, outputHeight, internal.width, internal.height, settings);
}

bool PostProcessPipeline::beginFrame(int outputWidth, int outputHeight, int internalWidth, int internalHeight) {
    PostProcessSettings settings = settings_;
    const bool any = settings.upscaling || settings.frameGeneration || settings.dlss5;
    if (!any && (internalWidth != outputWidth || internalHeight != outputHeight)) {
        settings.upscaling = true;
        if (settings.upscalingMode == UpscalingMode::Off) settings.upscalingMode = UpscalingMode::Quality;
        if (!(settings.sharpness > 0.0f)) settings.sharpness = 0.5f;
    }
    return beginFrame(outputWidth, outputHeight, internalWidth, internalHeight, settings);
}

void PostProcessPipeline::bindSceneTarget() {
    if (!active_ || scene_.fbo == 0) return;
    gl::BindFramebuffer(gl::FRAMEBUFFER, scene_.fbo);
    gl::Viewport(0, 0, scene_.width, scene_.height);
    gl::Enable(gl::DEPTH_TEST);
    gl::DepthMask(gl::TRUE_);
    gl::Disable(gl::BLEND);
}

void PostProcessPipeline::drawFullscreen() {
    gl::BindVertexArray(vao_);
    gl::DrawArrays(gl::TRIANGLES, 0, 3);
    gl::BindVertexArray(0);
}

bool PostProcessPipeline::runWorldPass(gl::GLuint sourceTexture, int sourceWidth, int sourceHeight, gl::GLuint targetFbo, int targetWidth, int targetHeight,
                                       bool temporal, bool sharpen, bool capture) {
    if (!active_ || !shadersReady_ || sourceTexture == 0 || targetWidth <= 0 || targetHeight <= 0) return false;
    gl::Disable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    gl::Disable(gl::SCISSOR_TEST);

    // ---- pass 1: Catmull-Rom upscale (+ temporal accumulation, DLSS 5 path) ----
    const bool temporalOk = temporal && accum_[0].fbo != 0 && accum_[1].fbo != 0;
    const bool historyValid = temporalOk && accumValid_ && accum_[accumWrite_ ^ 1].width == outW_ && accum_[accumWrite_ ^ 1].height == outH_;
    Target& upscaleTarget = temporalOk ? accum_[accumWrite_] : resolved_;
    if (upscaleTarget.fbo == 0) return false;

    float transform[16];
    std::memcpy(transform, historyTransform_, sizeof(transform));
    if (settings_.jitterAware && jitterSet_ && outW_ > 0 && outH_ > 0) {
        // Re-align history: current pixels were jittered by +jitter, previous by +prevJitter.
        transform[8] += (prevJitterX_ - jitterX_) / static_cast<float>(outW_);
        transform[9] += (prevJitterY_ - jitterY_) / static_cast<float>(outH_);
    }

    gl::BindFramebuffer(gl::FRAMEBUFFER, upscaleTarget.fbo);
    gl::Viewport(0, 0, outW_, outH_);
    upscaleProg_.use();
    gl::ActiveTexture(gl::TEXTURE0);
    gl::BindTexture(gl::TEXTURE_2D, sourceTexture);
    gl::ActiveTexture(gl::TEXTURE1);
    gl::BindTexture(gl::TEXTURE_2D, historyValid ? accum_[accumWrite_ ^ 1].color : 0);
    if (const gl::GLint loc = upscaleProg_.uniform("uSource"); loc >= 0) gl::Uniform1i(loc, 0);
    if (const gl::GLint loc = upscaleProg_.uniform("uSourceSize"); loc >= 0) gl::Uniform2f(loc, static_cast<float>(sourceWidth), static_cast<float>(sourceHeight));
    if (const gl::GLint loc = upscaleProg_.uniform("uHistory"); loc >= 0) gl::Uniform1i(loc, 1);
    if (const gl::GLint loc = upscaleProg_.uniform("uHistoryValid"); loc >= 0) gl::Uniform1f(loc, historyValid ? 1.0f : 0.0f);
    if (const gl::GLint loc = upscaleProg_.uniform("uHistoryBlend"); loc >= 0) gl::Uniform1f(loc, historyValid ? kTemporalHistoryBlend : 0.0f);
    if (const gl::GLint loc = upscaleProg_.uniform("uHistoryTransform"); loc >= 0) gl::UniformMatrix4fv(loc, 1, gl::FALSE_, transform);
    drawFullscreen();
    gl::UseProgram(0);
    resetTextureUnits();

    const gl::GLuint upscaledTexture = upscaleTarget.color;
    if (temporalOk) {
        accumWrite_ ^= 1;  // the target just written becomes the history for the next frame
        accumValid_ = true;
    }

    // ---- pass 2: RCAS-style sharpening (into the frame history if frame generation captures) ----
    const gl::GLuint sharpenFbo = capture ? frames_[frameWrite_].fbo : targetFbo;
    if (sharpenFbo == 0 && capture) return false;
    gl::BindFramebuffer(gl::FRAMEBUFFER, sharpenFbo);
    gl::Viewport(0, 0, targetWidth, targetHeight);
    rcasProg_.use();
    gl::ActiveTexture(gl::TEXTURE0);
    gl::BindTexture(gl::TEXTURE_2D, upscaledTexture);
    if (const gl::GLint loc = rcasProg_.uniform("uSource"); loc >= 0) gl::Uniform1i(loc, 0);
    if (const gl::GLint loc = rcasProg_.uniform("uTargetSize"); loc >= 0) gl::Uniform2f(loc, static_cast<float>(targetWidth), static_cast<float>(targetHeight));
    if (const gl::GLint loc = rcasProg_.uniform("uSharpness"); loc >= 0) gl::Uniform1f(loc, sharpen ? settings_.sharpness : 0.0f);
    drawFullscreen();
    gl::UseProgram(0);
    resetTextureUnits();

    if (capture) {
        // Present the captured full-resolution frame to the caller's target (window or record FBO).
        gl::BindFramebuffer(gl::FRAMEBUFFER, targetFbo);
        gl::Viewport(0, 0, targetWidth, targetHeight);
        copyProg_.use();
        gl::ActiveTexture(gl::TEXTURE0);
        gl::BindTexture(gl::TEXTURE_2D, frames_[frameWrite_].color);
        if (const gl::GLint loc = copyProg_.uniform("uSource"); loc >= 0) gl::Uniform1i(loc, 0);
        drawFullscreen();
        gl::UseProgram(0);
        resetTextureUnits();
        currentCaptured_ = true;
        lastFrameCaptured_ = true;
    }
    return true;
}

void PostProcessPipeline::resolveWorldToOutput(gl::GLuint targetFbo) {
    if (!active_ || scene_.color == 0) return;
    const bool upscale = settings_.upscaling || settings_.dlss5 || internalW_ != outW_ || internalH_ != outH_;
    const bool temporal = settings_.temporalAccumulation && upscale;
    const bool capture = settings_.frameGeneration;
    runWorldPass(scene_.color, internalW_, internalH_, targetFbo, outW_, outH_, temporal, upscale, capture);
    if (jitterSet_) {
        prevJitterX_ = jitterX_;
        prevJitterY_ = jitterY_;
    }
}

void PostProcessPipeline::upscaleSourceToOutput(gl::GLuint sourceTexture, int sourceWidth, int sourceHeight, gl::GLuint targetFbo) {
    if (!active_ || sourceTexture == 0 || sourceWidth <= 0 || sourceHeight <= 0) return;
    const bool upscale = settings_.upscaling || settings_.dlss5 || sourceWidth != outW_ || sourceHeight != outH_;
    const bool temporal = settings_.temporalAccumulation && upscale;
    const bool capture = settings_.frameGeneration;
    runWorldPass(sourceTexture, sourceWidth, sourceHeight, targetFbo, outW_, outH_, temporal, upscale, capture);
    if (jitterSet_) {
        prevJitterX_ = jitterX_;
        prevJitterY_ = jitterY_;
    }
}

void PostProcessPipeline::captureFrame(gl::GLuint outputTexture) {
    if (!active_ || !settings_.frameGeneration || outputTexture == 0 || frames_[frameWrite_].fbo == 0) return;
    gl::Disable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    gl::Disable(gl::SCISSOR_TEST);
    gl::BindFramebuffer(gl::FRAMEBUFFER, frames_[frameWrite_].fbo);
    gl::Viewport(0, 0, outW_, outH_);
    copyProg_.use();
    gl::ActiveTexture(gl::TEXTURE0);
    gl::BindTexture(gl::TEXTURE_2D, outputTexture);
    if (const gl::GLint loc = copyProg_.uniform("uSource"); loc >= 0) gl::Uniform1i(loc, 0);
    drawFullscreen();
    gl::UseProgram(0);
    resetTextureUnits();
    currentCaptured_ = true;
    lastFrameCaptured_ = true;
}

void PostProcessPipeline::presentCapturedFrame(gl::GLuint targetFbo) {
    if (!active_ || !currentCaptured_ || frames_[frameWrite_].fbo == 0) return;
    gl::Disable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    gl::Disable(gl::SCISSOR_TEST);
    gl::BindFramebuffer(gl::FRAMEBUFFER, targetFbo);
    gl::Viewport(0, 0, outW_, outH_);
    copyProg_.use();
    gl::ActiveTexture(gl::TEXTURE0);
    gl::BindTexture(gl::TEXTURE_2D, frames_[frameWrite_].color);
    if (const gl::GLint loc = copyProg_.uniform("uSource"); loc >= 0) gl::Uniform1i(loc, 0);
    drawFullscreen();
    gl::UseProgram(0);
    resetTextureUnits();
}

bool PostProcessPipeline::renderGeneratedFrame(gl::GLuint targetFbo, float alpha) {
    if (!generatedFrameReady()) return false;
    const Target& cur = frames_[frameWrite_];
    const Target& prev = frames_[frameWrite_ ^ 1];
    if (cur.fbo == 0 || prev.fbo == 0 || cur.color == 0 || prev.color == 0) return false;

    gl::Disable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    gl::Disable(gl::SCISSOR_TEST);
    gl::BindFramebuffer(gl::FRAMEBUFFER, targetFbo);
    gl::Viewport(0, 0, outW_, outH_);
    frameGenProg_.use();

    const bool depthValid = prevDepthTex_ != 0 && curDepthTex_ != 0;
    gl::ActiveTexture(gl::TEXTURE0);
    gl::BindTexture(gl::TEXTURE_2D, cur.color);
    gl::ActiveTexture(gl::TEXTURE1);
    gl::BindTexture(gl::TEXTURE_2D, prev.color);
    gl::ActiveTexture(kTexture2);
    gl::BindTexture(gl::TEXTURE_2D, depthValid ? prevDepthTex_ : prev.color);
    gl::ActiveTexture(kTexture3);
    gl::BindTexture(gl::TEXTURE_2D, depthValid ? curDepthTex_ : cur.color);

    const float clampedAlpha = std::clamp(alpha, 0.0f, 1.0f);
    if (const gl::GLint loc = frameGenProg_.uniform("uCur"); loc >= 0) gl::Uniform1i(loc, 0);
    if (const gl::GLint loc = frameGenProg_.uniform("uPrev"); loc >= 0) gl::Uniform1i(loc, 1);
    if (const gl::GLint loc = frameGenProg_.uniform("uPrevDepth"); loc >= 0) gl::Uniform1i(loc, 2);
    if (const gl::GLint loc = frameGenProg_.uniform("uCurDepth"); loc >= 0) gl::Uniform1i(loc, 3);
    if (const gl::GLint loc = frameGenProg_.uniform("uDepthValid"); loc >= 0) gl::Uniform1f(loc, depthValid ? 1.0f : 0.0f);
    if (const gl::GLint loc = frameGenProg_.uniform("uAlpha"); loc >= 0) gl::Uniform1f(loc, clampedAlpha);
    const bool reproject = hasCamera_ || hasHistoryTransform_;
    if (const gl::GLint loc = frameGenProg_.uniform("uUseReproj"); loc >= 0) gl::Uniform1f(loc, reproject ? 1.0f : 0.0f);
    if (const gl::GLint loc = frameGenProg_.uniform("uHistoryTransform"); loc >= 0) gl::UniformMatrix4fv(loc, 1, gl::FALSE_, historyTransform_);
    if (const gl::GLint loc = frameGenProg_.uniform("uFrameSize"); loc >= 0) gl::Uniform2f(loc, static_cast<float>(outW_), static_cast<float>(outH_));
    drawFullscreen();
    gl::UseProgram(0);
    resetTextureUnits();
    return true;
}

void PostProcessPipeline::swapHistory() {
    if (!lastFrameCaptured_) return;
    frameCount_ = std::min(2, frameCount_ + 1);
    frameWrite_ ^= 1;
    lastFrameCaptured_ = false;
    prevFrameValid_ = settings_.frameGeneration && frameCount_ >= 1;
    swappedThisFrame_ = true;
}

void PostProcessPipeline::setCameraMatrices(const float* previousViewProj16, const float* currentViewProj16) {
    if (previousViewProj16 == nullptr || currentViewProj16 == nullptr) {
        hasCamera_ = false;
        return;
    }
    hasCamera_ = composeHistoryTransform(previousViewProj16, currentViewProj16, historyTransform_);
}

void PostProcessPipeline::setHistoryTransform(const float* matrix4x4ColumnMajor) {
    if (matrix4x4ColumnMajor == nullptr) {
        hasHistoryTransform_ = false;
        return;
    }
    std::memcpy(historyTransform_, matrix4x4ColumnMajor, sizeof(historyTransform_));
    hasHistoryTransform_ = true;
    hasCamera_ = false;
}

void PostProcessPipeline::setJitter(float jitterX, float jitterY) {
    jitterSet_ = true;
    jitterX_ = jitterX;
    jitterY_ = jitterY;
}

void PostProcessPipeline::setDepthTextures(gl::GLuint previousDepthTexture, gl::GLuint currentDepthTexture) {
    prevDepthTex_ = previousDepthTexture;
    curDepthTex_ = currentDepthTexture;
}

void PostProcessPipeline::discardHistory() {
    accumWrite_ = 0;
    accumValid_ = false;
    frameWrite_ = 0;
    frameCount_ = 0;
    prevFrameValid_ = false;
    currentCaptured_ = false;
    lastFrameCaptured_ = false;
    swappedThisFrame_ = false;
    prevWantsFrameGen_ = false;
    prevWantsTemporal_ = false;
}

void PostProcessPipeline::reset() {
    destroyTarget(scene_);
    destroyTarget(resolved_);
    destroyTarget(accum_[0]);
    destroyTarget(accum_[1]);
    destroyTarget(frames_[0]);
    destroyTarget(frames_[1]);
    if (vao_ != 0) {
        gl::DeleteVertexArrays(1, &vao_);
        vao_ = 0;
    }
    upscaleProg_ = ShaderProgram();
    rcasProg_ = ShaderProgram();
    copyProg_ = ShaderProgram();
    frameGenProg_ = ShaderProgram();
    shadersReady_ = false;
    shaderFailed_ = false;
    active_ = false;
    error_.clear();
    outW_ = outH_ = internalW_ = internalH_ = 0;
    prevOutW_ = prevOutH_ = prevInternalW_ = prevInternalH_ = 0;
    sized_ = false;
    accumWrite_ = 0;
    accumValid_ = false;
    frameWrite_ = 0;
    frameCount_ = 0;
    prevFrameValid_ = false;
    currentCaptured_ = false;
    lastFrameCaptured_ = false;
    swappedThisFrame_ = false;
    prevWantsFrameGen_ = false;
    prevWantsTemporal_ = false;
    hasCamera_ = false;
    hasHistoryTransform_ = false;
    for (int i = 0; i < 16; ++i) historyTransform_[i] = i % 5 == 0 ? 1.0f : 0.0f;
    jitterSet_ = false;
    jitterX_ = jitterY_ = prevJitterX_ = prevJitterY_ = 0.0f;
    prevDepthTex_ = 0;
    curDepthTex_ = 0;
}

}  // namespace falcon
