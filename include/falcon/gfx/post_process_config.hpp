#pragma once

// The pure, GL-free half of the post-processing pipeline (falcon/gfx/post_process.hpp): render
// scaling presets, the internal render size they give, and how the Video Settings options resolve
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

// What the pipeline runs for one frame, resolved from the user's options.
struct PostProcessSettings {
    bool upscaling = false;              // world is rendered below output size and upscaled
    UpscalingMode upscalingMode = UpscalingMode::Quality;  // the preset choosing the internal size
    float sharpness = 0.5f;              // 0..1 RCAS-style sharpening after upscaling
    bool frameGeneration = false;        // generated in-between frames
    bool dlss5 = false;                  // the experimental DLSS 5 approximation is driving the path
    bool temporalAccumulation = false;   // reprojected history accumulation in the upscale (DLSS 5)
    bool jitterAware = false;            // history sampling compensates sub-pixel jitter (DLSS 5)
};

// Resolves the Video Settings values into pipeline settings:
//  - Off upscaling with everything else off resolves to nothing enabled.
//  - DLSS 5 (Experimental) implies upscaling and frame generation: if no upscaling preset was
//    chosen (Off), Quality is used, and temporal accumulation and jitter awareness are turned on.
//  - sharpness is clamped to 0..100 and scaled to 0..1.
[[nodiscard]] PostProcessSettings resolvePostProcessSettings(UpscalingMode upscalingMode, int sharpness0to100, bool frameGeneration,
                                                             bool dlss5Experimental);

}  // namespace falcon
