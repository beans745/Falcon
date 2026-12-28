#pragma once

// The pure, GL-free half of the post-processing pipeline (falcon/gfx/post_process.hpp): render
// scaling presets, the internal render size they give, frame-generation multipliers and the
// generated-frame schedule, sub-pixel jitter sampling, and how the Video Settings options resolve
// into what the pipeline runs. Everything here is unit-testable without a graphics card.

#include <algorithm>
#include <cmath>

namespace falcon {

// The upscaling presets (GameOptions::upscalingMode). The value is the order the Video Settings
// cycle shows; Off renders the world at the output resolution.
enum class UpscalingMode { Off = 0, Quality, Balanced, Performance, UltraPerformance };
inline constexpr int kUpscalingModeCount = 5;

struct RenderSize {
    int width = 0;
    int height = 0;
};

// The fraction of the output resolution each preset renders the world at.
//   Quality 77%, Balanced 67%, Performance 58%, Ultra Performance 50%, Off 100%.
[[nodiscard]] float upscalingScale(UpscalingMode mode);

// The internal (world) resolution for an output size. Aspect is kept by scaling each axis with the
// same factor and rounding; each side of a scaled preset is clamped to at least 16 texels. Off
// returns the output size unchanged, and a non-positive output size gives {0, 0}.
[[nodiscard]] RenderSize computeRenderSize(int outputWidth, int outputHeight, UpscalingMode mode);

// 0..100 sharpness (GameOptions::upscalingSharpness) as the 0..1 amount the RCAS-style sharpening
// pass uses. Out-of-range values are clamped.
[[nodiscard]] float sharpnessAmount(int sharpness0to100);

// ---- frame generation multiplier and schedule ----------------------------------------------
// Frame Generation Multiplier (GameOptions::frameGenerationMultiplier): how many presented frames
// each rendered frame produces. 1.5x..12.0x in half steps (the slider's indices 3..24 map to
// index / 2.0); 2.0x = the classic one generated in-between per rendered frame, 12.0x = eleven.
inline constexpr float kMinFrameGenerationMultiplier = 1.5f;
inline constexpr float kMaxFrameGenerationMultiplier = 12.0f;
inline constexpr float kDefaultFrameGenerationMultiplier = 2.0f;
inline constexpr int kMaxGeneratedFramesPerFrame = 11;

// Clamps a multiplier to [1.5, 12]; NaN/infinity falls back to the 2.0 default.
[[nodiscard]] float clampFrameGenerationMultiplier(float multiplier);

// Fractional schedule for a multiplier M: each rendered frame adds (M - 1) to `credit`, emits
// floor(credit) generated frames and keeps the remainder. 1.5x alternates 0, 1, 0, 1...; 2x emits
// 1 every frame; 3x emits 2; 12x emits 11. The count is capped at 11 and `credit` stays in [0, 1).
[[nodiscard]] int takeFrameGenerationCount(float multiplier, float& credit);

// Blend weight of the i-th (0-based) of `count` generated frames between the previous and the
// current real frame: (i + 1) / (count + 1), so one generated frame sits at 0.5, two at 1/3 and
// 2/3, etc. A non-positive count gives 0.5 (the natural midpoint).
[[nodiscard]] float generatedFrameAlpha(int index, int count);

// ---- sub-pixel jitter (DLSS 5 experimental path) --------------------------------------------
// Halton sequence value for a 1-based index in [0, 1) (index <= 0 gives 0).
[[nodiscard]] float haltonSequence(int index, int base);

// Sub-pixel jitter offset in output pixels for a 1-based frame index: (Halton(index, 2),
// Halton(index, 3)) shifted to [-0.5, 0.5) so the sequence is centred on the pixel.
void haltonJitterPixels(int index, float& jitterX, float& jitterY);

// Converts a jitter offset in output pixels to the NDC clip-space offset the projection takes
// (2 * pixels / size; a non-positive size gives 0).
[[nodiscard]] float outputPixelJitterToNdc(float jitterPixels, int outputSize);

// What the pipeline runs for one frame, resolved from the user's options.
struct PostProcessSettings {
    bool upscaling = false;              // world is rendered below output size and upscaled
    UpscalingMode upscalingMode = UpscalingMode::Quality;  // the preset choosing the internal size
    float sharpness = 0.5f;              // 0..1 RCAS-style sharpening after upscaling
    bool frameGeneration = false;        // generated in-between frames
    float frameGenerationMultiplier = kDefaultFrameGenerationMultiplier;  // presented frames per rendered frame (1.5..12)
    bool dlss5 = false;                  // the experimental DLSS 5 approximation is driving the path
    bool temporalAccumulation = false;   // reprojected history accumulation in the upscale (DLSS 5)
    bool jitterAware = false;            // history sampling compensates sub-pixel jitter (DLSS 5)
};

// Resolves the Video Settings values into pipeline settings:
//  - Off upscaling with everything else off resolves to nothing enabled.
//  - DLSS 5 (Experimental) implies upscaling and frame generation: if no upscaling preset was
//    chosen (Off), Quality is used, and temporal accumulation and jitter awareness are turned on.
//  - sharpness is clamped to 0..100 and scaled to 0..1.
//  - the frame generation multiplier is clamped to 1.5..12 (default 2.0).
[[nodiscard]] PostProcessSettings resolvePostProcessSettings(UpscalingMode upscalingMode, int sharpness0to100, bool frameGeneration, bool dlss5Experimental,
                                                             float frameGenerationMultiplier = kDefaultFrameGenerationMultiplier);

}  // namespace falcon
