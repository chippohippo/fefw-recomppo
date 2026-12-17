// SPDX-License-Identifier: GPL-3.0-or-later
// Stream 5 local toggles (include/nxrt/display_opts.h). One summary line at start for the keys that are on. The values themselves are
// applied where they take effect: the frame-rate plan in fefw_play.cpp, the movie viewport and HUD inset in fefw_wide.cpp, the output
// cap and render scale in fefw_res.cpp, samplers and the present filter in gfx_tuning / the NVN present, post strengths in extras_state.
//
// Keys, all off by default so a stock fefw.ini is unchanged:
//   [fefw] fps_target            0 | 48..360 | uncapped
//   [fefw] fps_sync              0 | 1     (exact measured steps; uncapped forces this)
//   [fefw] cutscene_bars         game | 16:9 | 21:9 | fill | stretch
//   [fefw] hud_inset             0..20 percent
//   [fefw] ultrawide_max_aspect  0 | 21:9 | 32:9 | 48:9 | number
//   [fefw] ultrawide_max_width   0 | 3840..8192
//   [fefw] resolution_scale      0 | 25..100 | quarter | half | balanced | quality | native
//   [fefw] anisotropy            0 | 2 | 4 | 8 | 16
//   [fefw] texture_lod_bias      0 | -2..2
//   [fefw] msaa                  0 | 2 | 4     (present-filter quality; the deferred scene stays one sample)
//   [fefw] aa                    off | linear | portrait
//   [fefw] output_filter         game | linear | nearest | portrait
//   [fefw] integer_scale         0 | 1
//   [fefw] post_bloom            default | off | on | 0..4
//   [fefw] post_dof              default | off | on | 0..2
//   [fefw] post_sharpen          default | off | on | 0..3
//   [fefw] post_motion_blur      default | off | on | 0..2
//   [fefw] post_vignette         default | off | on | 0..2
#include "fefw_game.h"

#include <string>

#include "nxrt/config.h"
#include "nxrt/display_opts.h"
#include "nxrt/log.h"

namespace nxrt::games::fefw {

void display_log() {
    using namespace nxrt::display;
    const std::string fps = config_get_str("fefw", "fps_target", "0");
    const bool sync = config_get_bool("fefw", "fps_sync", false);
    const FpsPlan plan = parse_fps_target(fps, sync);
    const std::string bars = config_get_str("fefw", "cutscene_bars", "game");
    const std::string inset = config_get_str("fefw", "hud_inset", "0");
    const std::string aspect = config_get_str("fefw", "ultrawide_max_aspect", "0");
    const std::string width = config_get_str("fefw", "ultrawide_max_width", "0");
    const std::string scale = config_get_str("fefw", "resolution_scale", "0");
    const std::string aniso = config_get_str("fefw", "anisotropy", "0");
    const std::string lod = config_get_str("fefw", "texture_lod_bias", "0");
    const std::string msaa = config_get_str("fefw", "msaa", "0");
    const std::string aa = config_get_str("fefw", "aa", "off");
    const std::string of = config_get_str("fefw", "output_filter", "game");
    const bool integer = config_get_bool("fefw", "integer_scale", false);
    const bool post = !config_get_str("fefw", "post_bloom", "").empty() || !config_get_str("fefw", "post_dof", "").empty() ||
                      !config_get_str("fefw", "post_sharpen", "").empty() || !config_get_str("fefw", "post_motion_blur", "").empty() ||
                      !config_get_str("fefw", "post_vignette", "").empty();
    const bool any = plan.mode != FpsMode::Off || norm_key(bars) != "game" || norm_key(inset) != "0" || norm_key(aspect) != "0" ||
                     norm_key(width) != "0" || norm_key(scale) != "0" || norm_key(aniso) != "0" || norm_key(lod) != "0" ||
                     norm_key(msaa) != "0" || (norm_key(aa) != "off" && norm_key(aa) != "game") ||
                     (norm_key(of) != "game" && norm_key(of) != "off") || integer || post;
    if (plan.warning) NXLOG_W("fefw", "[fefw] fps_target = %s: %s", fps.c_str(), plan.warning);
    if (!any) return;
    NXLOG_I("fefw",
            "display options: fps_target %s%s, cutscene_bars %s, hud_inset %s, max aspect %s, max width %s, resolution_scale %s, "
            "anisotropy %s, lod bias %s, msaa %s, aa %s, output_filter %s, integer_scale %d, post %s",
            fps.c_str(), sync ? " (fps_sync)" : "", bars.c_str(), inset.c_str(), aspect.c_str(), width.c_str(), scale.c_str(),
            aniso.c_str(), lod.c_str(), msaa.c_str(), aa.c_str(), of.c_str(), integer ? 1 : 0, post ? "set" : "default");
}

}  // namespace nxrt::games::fefw
