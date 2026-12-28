// The post-processing feature (gfx/post_process_*): render scaling sizes, option resolution and
// persistence, and the camera-delta history transform. Everything here is pure (no GL context).
#include "test_support.hpp"

#include "falcon/gfx/post_process.hpp"
#include "falcon/gfx/post_process_config.hpp"

#include <cmath>

void test_post_process_pipeline_helpers() {
    using namespace falcon;

    // ---- render scaling presets (Quality 77%, Balanced 67%, Performance 58%, Ultra 50%, Off 100%) ----
    CHECK(near(upscalingScale(UpscalingMode::Off), 1.0f));
    CHECK(near(upscalingScale(UpscalingMode::Quality), 0.77f));
    CHECK(near(upscalingScale(UpscalingMode::Balanced), 0.67f));
    CHECK(near(upscalingScale(UpscalingMode::Performance), 0.58f));
    CHECK(near(upscalingScale(UpscalingMode::UltraPerformance), 0.50f));

    const RenderSize off = computeRenderSize(1280, 720, UpscalingMode::Off);
    CHECK(off.width == 1280 && off.height == 720);
    const RenderSize q = computeRenderSize(1280, 720, UpscalingMode::Quality);
    CHECK(q.width == 986 && q.height == 554);  // 985.6, 554.4 rounded
    const RenderSize b = computeRenderSize(1920, 1080, UpscalingMode::Balanced);
    CHECK(b.width == 1286 && b.height == 724);  // 1286.4, 723.6
    const RenderSize p = computeRenderSize(1920, 1080, UpscalingMode::Performance);
    CHECK(p.width == 1114 && p.height == 626);  // 1113.6, 626.4
    const RenderSize u = computeRenderSize(2560, 1440, UpscalingMode::UltraPerformance);
    CHECK(u.width == 1280 && u.height == 720);  // exact half
    // The same factor on both axes keeps the aspect ratio (within rounding).
    const RenderSize wide = computeRenderSize(3440, 1440, UpscalingMode::Balanced);
    CHECK(wide.width == 2305 && wide.height == 965);  // 2304.8, 964.8
    CHECK(near(static_cast<float>(wide.width) / static_cast<float>(wide.height), 3440.0f / 1440.0f, 0.01f));

    // Sides are clamped to at least 16 texels; a non-positive output size gives {0, 0}.
    const RenderSize tiny = computeRenderSize(20, 40, UpscalingMode::UltraPerformance);
    CHECK(tiny.width == 16 && tiny.height == 20);
    const RenderSize zero = computeRenderSize(0, 720, UpscalingMode::Off);
    CHECK(zero.width == 0 && zero.height == 0);
    const RenderSize negative = computeRenderSize(-10, -10, UpscalingMode::Quality);
    CHECK(negative.width == 0 && negative.height == 0);

    // ---- sharpness ----
    CHECK(near(sharpnessAmount(0), 0.0f));
    CHECK(near(sharpnessAmount(50), 0.5f));
    CHECK(near(sharpnessAmount(100), 1.0f));
    CHECK(near(sharpnessAmount(-20), 0.0f));
    CHECK(near(sharpnessAmount(250), 1.0f));

    // ---- mode resolution ----
    const PostProcessSettings none = resolvePostProcessSettings(UpscalingMode::Off, 50, false, false);
    CHECK(!none.upscaling && !none.frameGeneration && !none.dlss5 && !none.temporalAccumulation && !none.jitterAware);
    CHECK(near(none.sharpness, 0.5f));

    const PostProcessSettings quality = resolvePostProcessSettings(UpscalingMode::Quality, 30, false, false);
    CHECK(quality.upscaling && quality.upscalingMode == UpscalingMode::Quality && !quality.frameGeneration && !quality.dlss5);
    CHECK(!quality.temporalAccumulation && !quality.jitterAware && near(quality.sharpness, 0.3f));

    const PostProcessSettings frameOnly = resolvePostProcessSettings(UpscalingMode::Off, 50, true, false);
    CHECK(!frameOnly.upscaling && frameOnly.frameGeneration && !frameOnly.dlss5 && !frameOnly.temporalAccumulation);

    // DLSS 5 (Experimental) implies upscaling and frame generation; with no preset picked, Quality.
    const PostProcessSettings dlssDefault = resolvePostProcessSettings(UpscalingMode::Off, 50, false, true);
    CHECK(dlssDefault.dlss5 && dlssDefault.upscaling && dlssDefault.upscalingMode == UpscalingMode::Quality);
    CHECK(dlssDefault.frameGeneration && dlssDefault.temporalAccumulation && dlssDefault.jitterAware);
    // ...and keeps an explicitly chosen upscaling preset and frame generation.
    const PostProcessSettings dlssBalanced = resolvePostProcessSettings(UpscalingMode::Balanced, 120, false, true);
    CHECK(dlssBalanced.dlss5 && dlssBalanced.upscalingMode == UpscalingMode::Balanced && dlssBalanced.frameGeneration);
    CHECK(dlssBalanced.temporalAccumulation && dlssBalanced.jitterAware && near(dlssBalanced.sharpness, 1.0f));

    // ---- camera-delta history transform ----
    float identity[16] = {};
    for (int i = 0; i < 4; ++i) identity[i * 5] = 1.0f;
    float history[16] = {};
    CHECK(composeHistoryTransform(identity, identity, history));
    CHECK(near(history[0], 1.0f) && near(history[5], 1.0f) && near(history[10], 1.0f) && near(history[15], 1.0f));
    CHECK(near(history[4], 0.0f) && near(history[8], 0.0f) && near(history[9], 0.0f));
    // A current camera shifted +0.1 in clip-space X maps a current UV to 0.05 further left in the
    // previous frame: the shader evaluates mat4 * vec4(uv, 1, 0) and divides by z.
    float shifted[16];
    for (int i = 0; i < 16; ++i) shifted[i] = identity[i];
    shifted[12] = 0.1f;  // column 3, row 0 (column-major)
    CHECK(composeHistoryTransform(identity, shifted, history));
    const auto mapU = [&history](float u, float v) {
        const float x = history[0] * u + history[4] * v + history[8];
        const float z = history[2] * u + history[6] * v + history[10];
        return x / z;
    };
    const auto mapV = [&history](float u, float v) {
        const float y = history[1] * u + history[5] * v + history[9];
        const float z = history[2] * u + history[6] * v + history[10];
        return y / z;
    };
    CHECK(near(mapU(0.5f, 0.5f), 0.45f) && near(mapV(0.5f, 0.5f), 0.5f));
    // A singular current matrix is rejected.
    float singular[16] = {};
    CHECK(!composeHistoryTransform(identity, singular, history));
}

void test_post_process_options() {
    using namespace falcon;

    // Defaults: everything off, so the feature changes nothing unless the player turns it on.
    GameOptions defaults;
    CHECK(defaults.upscalingMode == UpscalingMode::Off);
    CHECK(defaults.upscalingSharpness == 50);
    CHECK(!defaults.frameGeneration && !defaults.dlss5Experimental);
    const PostProcessSettings defaultSettings =
        resolvePostProcessSettings(defaults.upscalingMode, defaults.upscalingSharpness, defaults.frameGeneration, defaults.dlss5Experimental);
    CHECK(!defaultSettings.upscaling && !defaultSettings.frameGeneration && !defaultSettings.dlss5);

    // Round trip through the options file.
    GameOptions changed;
    changed.upscalingMode = UpscalingMode::Balanced;
    changed.upscalingSharpness = 73;
    changed.frameGeneration = true;
    changed.dlss5Experimental = true;
    OptionsFile file;
    changed.save(file);
    const std::string saved = file.toString();
    CHECK(saved.find("upscalingMode") != std::string::npos);
    CHECK(saved.find("upscalingSharpness") != std::string::npos);
    CHECK(saved.find("frameGeneration") != std::string::npos);
    CHECK(saved.find("dlss5Experimental") != std::string::npos);
    GameOptions back;
    back.load(OptionsFile::parse(saved));
    CHECK(back.upscalingMode == UpscalingMode::Balanced);
    CHECK(back.upscalingSharpness == 73);
    CHECK(back.frameGeneration && back.dlss5Experimental);
    const PostProcessSettings backSettings =
        resolvePostProcessSettings(back.upscalingMode, back.upscalingSharpness, back.frameGeneration, back.dlss5Experimental);
    CHECK(backSettings.dlss5 && backSettings.upscaling && backSettings.upscalingMode == UpscalingMode::Balanced);
    CHECK(backSettings.frameGeneration && backSettings.temporalAccumulation && backSettings.jitterAware);
    CHECK(near(backSettings.sharpness, 0.73f));
    const RenderSize backInternal = computeRenderSize(1920, 1080, backSettings.upscalingMode);
    CHECK(backInternal.width == 1286 && backInternal.height == 724);

    // Damaged or out-of-range values fall back to defaults or clamp instead of breaking anything.
    GameOptions safe;
    safe.load(OptionsFile::parse("upscalingMode:9\nupscalingSharpness:400\nframeGeneration:bogus\ndlss5Experimental:true\n"));
    CHECK(safe.upscalingMode == UpscalingMode::Off);  // out of range keeps the default
    CHECK(safe.upscalingSharpness == 100);
    CHECK(!safe.frameGeneration && safe.dlss5Experimental);  // a damaged bool keeps the default (off)
    safe.load(OptionsFile::parse("upscalingMode:2\nupscalingSharpness:-20\nframeGeneration:false\ndlss5Experimental:false\n"));
    CHECK(safe.upscalingMode == UpscalingMode::Balanced);
    CHECK(safe.upscalingSharpness == 0);
    CHECK(!safe.frameGeneration && !safe.dlss5Experimental);
    // DLSS 5 saved alone still resolves to a working upscale + frame generation configuration.
    GameOptions dlssOnly;
    dlssOnly.load(OptionsFile::parse("dlss5Experimental:true\n"));
    CHECK(dlssOnly.upscalingMode == UpscalingMode::Off);
    const PostProcessSettings implied =
        resolvePostProcessSettings(dlssOnly.upscalingMode, dlssOnly.upscalingSharpness, dlssOnly.frameGeneration, dlssOnly.dlss5Experimental);
    CHECK(implied.dlss5 && implied.upscaling && implied.upscalingMode == UpscalingMode::Quality && implied.frameGeneration);
}
