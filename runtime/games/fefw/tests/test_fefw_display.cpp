// SPDX-License-Identifier: GPL-3.0-or-later
// Graphics and display policy (include/nxrt/display_opts.h): frame-rate plans, cutscene viewports, HUD inset, super-ultrawide caps,
// render scale, present filtering, sampler policy and post toggles. No game image and no Vulkan device.
#include <cmath>
#include <string>

#include "nxrt/display_opts.h"
#include "test_framework.h"

NXTEST_GROUP(fefw_display)

namespace {

using namespace nxrt::display;

bool near(double a, double b, double eps = 1e-3) { return std::fabs(a - b) <= eps; }

}  // namespace

NXTEST(fps_target_off_and_fixed_rates) {
    const FpsPlan off = parse_fps_target("0", false);
    CHECK(off.mode == FpsMode::Off);
    CHECK(off.target == 0);
    CHECK(!off.exact_step);

    const FpsPlan hz120 = parse_fps_target("120", false);
    CHECK(hz120.mode == FpsMode::Fixed);
    CHECK_EQ(hz120.target, 120);
    CHECK_EQ(hz120.display, 120);
    CHECK_EQ(hz120.cap_floor, 120);
    CHECK(hz120.pace);
    CHECK(!hz120.exact_step);

    const FpsPlan hz144 = parse_fps_target("144", true);
    CHECK_EQ(hz144.target, 144);
    CHECK_EQ(hz144.display, 720);   // lcm(144, 60): menus stay at 60, gameplay presents at 144
    CHECK(hz144.exact_step);
    CHECK_EQ(display_rate_for(90), 180);
    CHECK_EQ(display_rate_for(165), 660);
    CHECK_EQ(display_rate_for(240), 240);

    const FpsPlan bad = parse_fps_target("999", false);
    CHECK(bad.mode == FpsMode::Off);
    CHECK(bad.warning != nullptr);
}

NXTEST(fps_target_uncapped_steps_by_real_time) {
    const FpsPlan u = parse_fps_target("uncapped", false);
    CHECK(u.mode == FpsMode::Uncapped);
    CHECK_EQ(u.target, 240);
    CHECK_EQ(u.cap_floor, 1000);
    CHECK(u.exact_step);
    CHECK(!u.pace);
    const FpsPlan named = parse_fps_target("unlimited", false);
    CHECK(named.mode == FpsMode::Uncapped);
}

NXTEST(cutscene_pillar_crop_and_stretch) {
    // 5120x1440 is 32:9. Game / 16:9 is the old centred pillarbox: full height, 16:9 width.
    const CutsceneViewport game = cutscene_viewport(5120, 1440, CutsceneBars::Game);
    const CutsceneViewport wide = cutscene_viewport(5120, 1440, CutsceneBars::Aspect16);
    CHECK_EQ(game.x, wide.x);
    CHECK_EQ(game.y, 0);
    CHECK_EQ(game.h, 1440);
    CHECK_EQ(game.w, static_cast<int>(std::lround(1440.0 * 16.0 / 9.0)));
    CHECK_EQ(game.x, (5120 - game.w) / 2);

    // 21:9 crops the 16:9 frame (viewport taller than the target, negative origin) and leaves side bars on 32:9.
    const CutsceneViewport cine = cutscene_viewport(5120, 1440, CutsceneBars::Aspect21);
    CHECK(cine.w < 5120);
    CHECK(cine.h > 1440);
    CHECK(cine.y < 0);
    CHECK(near(static_cast<double>(cine.w) / static_cast<double>(cine.h), 16.0 / 9.0, 0.01));
    const int visible_h = 1440;
    const int visible_w = cine.w;
    CHECK(near(static_cast<double>(visible_w) / visible_h, 21.0 / 9.0, 0.02));

    const CutsceneViewport fill = cutscene_viewport(5120, 1440, CutsceneBars::Fill);
    CHECK_EQ(fill.x, 0);
    CHECK_EQ(fill.w, 5120);
    CHECK(fill.h > 1440);
    CHECK(fill.y < 0);

    const CutsceneViewport stretch = cutscene_viewport(5120, 1440, CutsceneBars::Stretch);
    CHECK_EQ(stretch.x, 0);
    CHECK_EQ(stretch.y, 0);
    CHECK_EQ(stretch.w, 5120);
    CHECK_EQ(stretch.h, 1440);

    // A 16:9 target is unchanged in the default mode (the movie hook does not run there either).
    const CutsceneViewport square = cutscene_viewport(1920, 1080, CutsceneBars::Game);
    CHECK_EQ(square.x, 0);
    CHECK_EQ(square.y, 0);
    CHECK_EQ(square.w, 1920);
    CHECK_EQ(square.h, 1080);

    CutsceneBars parsed = CutsceneBars::Stretch;
    const char* warn = "x";
    CHECK(parse_cutscene_bars("game", &parsed, &warn));
    CHECK(parsed == CutsceneBars::Game);
    CHECK(warn == nullptr);
    CHECK(!parse_cutscene_bars("wide", &parsed, &warn));
    CHECK(parsed == CutsceneBars::Game);
    CHECK(warn != nullptr);
}

NXTEST(hud_inset_pulls_a_wide_hud_in) {
    CHECK(near(hud_with_inset(1.0f, 10), 1.0f));
    CHECK(near(hud_with_inset(2.0f, 0), 2.0f));
    CHECK(near(hud_with_inset(2.0f, 10), 1.9f));   // 10% of the extra span
    int pct = -1;
    const char* warn = nullptr;
    CHECK(parse_hud_inset("10%", &pct, &warn));
    CHECK_EQ(pct, 10);
    CHECK(!parse_hud_inset("40", &pct, &warn));
    CHECK_EQ(pct, 0);
}

NXTEST(super_ultrawide_aspect_and_width) {
    double aspect = 1;
    const char* warn = nullptr;
    CHECK(parse_max_aspect("32:9", &aspect, &warn));
    CHECK(near(aspect, 32.0 / 9.0, 1e-6));
    CHECK(parse_max_aspect("0", &aspect, &warn));
    CHECK(aspect == 0);
    CHECK(!parse_max_aspect("4:3", &aspect, &warn));

    int w = 7680, h = 1440;
    CHECK(cap_output_size(&w, &h, 32.0 / 9.0));
    CHECK_EQ(h, 1440);
    CHECK(w < 7680);
    CHECK(static_cast<double>(w) / h <= 32.0 / 9.0 + 1e-3);
    const int held = w;
    CHECK(!cap_output_size(&w, &h, 48.0 / 9.0));
    CHECK_EQ(w, held);

    int configured = 0;
    CHECK(parse_max_width("7680", &configured, &warn));
    CHECK_EQ(ultrawide_width_limit(0, true), 5120);
    CHECK_EQ(ultrawide_width_limit(0, false), 3840);
    CHECK_EQ(ultrawide_width_limit(configured, true), 7680);
    CHECK_EQ(ultrawide_width_limit(configured, false), 3840);
    CHECK_EQ(ultrawide_width_limit(8191, true), 8190);
}

NXTEST(resolution_scale_yields_to_render_ratio) {
    int pct = 0;
    const char* warn = nullptr;
    CHECK(parse_resolution_percent("native", &pct, &warn));
    CHECK_EQ(pct, 100);
    CHECK(parse_resolution_percent("balanced", &pct, &warn));
    CHECK_EQ(pct, 67);
    CHECK(parse_resolution_percent("50%", &pct, &warn));
    CHECK_EQ(pct, 50);
    CHECK(parse_resolution_percent("off", &pct, &warn));
    CHECK_EQ(pct, 0);
    CHECK(near(resolution_ratio(0, 75), 0.75));
    CHECK(near(resolution_ratio(1.0, 50), 1.0));   // an explicit render_ratio wins
    CHECK(near(resolution_ratio(0, 0), 0));
    CHECK(!parse_resolution_percent("10", &pct, &warn));
}

NXTEST(present_filter_integer_scale_and_aa) {
    CHECK(present_use_nearest(true, PresentFilter::Game));
    CHECK(!present_use_nearest(false, PresentFilter::Game));
    CHECK(!present_use_nearest(true, PresentFilter::Linear));
    CHECK(present_use_nearest(false, PresentFilter::Nearest));

    const PictureRect exact = fit_picture(1920, 1080, 1920, 1080, true, false);
    CHECK(near(exact.w, 1920));
    CHECK(near(exact.h, 1080));
    const PictureRect doubled = fit_picture(1920, 1080, 3840, 2160, true, true);
    CHECK(near(doubled.w, 3840));
    CHECK(near(doubled.h, 2160));
    const PictureRect boxed = fit_picture(1920, 1080, 2560, 1440, true, true);
    CHECK(near(boxed.w, 1920));
    CHECK(near(boxed.h, 1080));
    CHECK(near(boxed.x, (2560 - 1920) / 2.0));
    const PictureRect down = fit_picture(3840, 2160, 1920, 1080, true, true);
    CHECK(near(down.w, 1920));
    CHECK(near(down.h, 1080));

    AaChoice aa;
    CHECK(resolve_aa("off", 0, "game", &aa));
    CHECK(aa.filter == PresentFilter::Game);
    CHECK(!aa.portrait);
    CHECK(resolve_aa("off", 2, "game", &aa));
    CHECK(aa.filter == PresentFilter::Linear);
    CHECK(!aa.portrait);
    CHECK(resolve_aa("off", 4, "game", &aa));
    CHECK(aa.portrait);
    CHECK_EQ(aa.aniso_floor, 4);
    CHECK(resolve_aa("portrait", 0, "game", &aa));
    CHECK(aa.portrait);
    CHECK(aa.filter == PresentFilter::Linear);
    CHECK(resolve_aa("off", 4, "nearest", &aa));   // output_filter wins over msaa
    CHECK(aa.filter == PresentFilter::Nearest);
    CHECK(!aa.portrait);
    CHECK(!resolve_aa("nope", 0, "game", &aa));
}

NXTEST(sampler_policy_and_post_toggles) {
    SamplerPolicyIn nearest{kMinNearest, kMagNearest, 0, 0, 1};
    const SamplerPolicyOut plain = apply_sampler_policy(nearest, 0, 0, false);
    CHECK_EQ(plain.min_filter, kMinNearest);
    CHECK_EQ(plain.mag_filter, kMagNearest);

    const SamplerPolicyOut portrait = apply_sampler_policy(nearest, 0, 0, true);
    CHECK_EQ(portrait.min_filter, kMinLinear);
    CHECK_EQ(portrait.mag_filter, kMagLinear);

    SamplerPolicyIn world{kMinLinearMipNearest, kMagLinear, 0, 0, 1};
    const SamplerPolicyOut sharp = apply_sampler_policy(world, 8, -0.5f, false);
    CHECK(near(sharp.max_anisotropy, 8));
    CHECK(near(sharp.lod_bias, -0.5));

    SamplerPolicyIn shadow{kMinLinearMipNearest, kMagLinear, 1, 0, 1};
    const SamplerPolicyOut held = apply_sampler_policy(shadow, 16, -1, true);
    CHECK_EQ(held.min_filter, kMinLinearMipNearest);
    CHECK(near(held.max_anisotropy, 1));
    CHECK(near(held.lod_bias, 0));

    double strength = -1;
    const char* warn = nullptr;
    CHECK(!parse_post_toggle("", 0, 4, &strength, &warn));
    CHECK(!parse_post_toggle("default", 0, 4, &strength, &warn));
    CHECK(parse_post_toggle("off", 0, 4, &strength, &warn));
    CHECK(near(strength, 0));
    CHECK(parse_post_toggle("on", 0, 2, &strength, &warn));
    CHECK(near(strength, 1));
    CHECK(parse_post_toggle("2.5", 0, 2, &strength, &warn));
    CHECK(near(strength, 2));
    CHECK(!parse_post_toggle("lots", 0, 4, &strength, &warn));
}
