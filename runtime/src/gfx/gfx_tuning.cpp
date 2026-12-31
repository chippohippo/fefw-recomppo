// SPDX-License-Identifier: GPL-3.0-or-later
#include "nxrt/gfx_tuning.h"

#include "nxrt/config.h"
#include "nxrt/display_opts.h"
#include "nxrt/log.h"

namespace nxrt::gfx {

Tuning& tuning() {
    static Tuning t;
    return t;
}

bool present_use_nearest(bool one_to_one) {
    const int f = tuning().output_filter.load(std::memory_order_relaxed);
    const auto mode = f == 1 ? display::PresentFilter::Linear : f == 2 ? display::PresentFilter::Nearest : display::PresentFilter::Game;
    return display::present_use_nearest(one_to_one, mode);
}

bool integer_scale_enabled() { return tuning().integer_scale.load(std::memory_order_relaxed) != 0; }

void apply_fefw_display_tuning(int display_aniso, double display_lod) {
    const char* warn = nullptr;
    int msaa = 0;
    if (!display::parse_msaa(config_get_str("fefw", "msaa", "0"), &msaa, &warn) && warn)
        NXLOG_W("gfx", "[fefw] msaa: %s", warn);
    display::AaChoice aa;
    if (!display::resolve_aa(config_get_str("fefw", "aa", "off"), msaa, config_get_str("fefw", "output_filter", "game"), &aa) && aa.warning)
        NXLOG_W("gfx", "[fefw] %s", aa.warning);

    int aniso = display_aniso;
    if (aniso <= 0) {
        int level = 0;
        const char* aw = nullptr;
        if (!display::parse_anisotropy(config_get_str("fefw", "anisotropy", "0"), &level, &aw) && aw)
            NXLOG_W("gfx", "[fefw] anisotropy: %s", aw);
        aniso = level > 0 ? level : aa.aniso_floor;
    }
    tuning().anisotropy.store(aniso, std::memory_order_relaxed);

    float bias = static_cast<float>(display_lod < -2.0 ? -2.0 : display_lod > 2.0 ? 2.0 : display_lod);
    if (display_lod == 0.0) {
        double extra = 0;
        const char* bw = nullptr;
        if (!display::parse_lod_bias(config_get_str("fefw", "texture_lod_bias", "0"), &extra, &bw) && bw)
            NXLOG_W("gfx", "[fefw] texture_lod_bias: %s", bw);
        if (extra != 0.0) bias = static_cast<float>(extra);
    }
    tuning().lod_bias.store(bias, std::memory_order_relaxed);
    tuning().portrait_filter.store(aa.portrait ? 1 : 0, std::memory_order_relaxed);
    tuning().output_filter.store(static_cast<int>(aa.filter), std::memory_order_relaxed);
    tuning().integer_scale.store(config_get_bool("fefw", "integer_scale", false) ? 1 : 0, std::memory_order_relaxed);
}

}  // namespace nxrt::gfx
