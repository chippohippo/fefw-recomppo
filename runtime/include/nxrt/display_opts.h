// SPDX-License-Identifier: GPL-3.0-or-later
// Optional graphics and display policy for Fortune's Weave (stream 5). Pure functions: no config, no hooks.
// Every option defaults to the game's own picture. fefw_display.cpp reads the [fefw] keys and the NVN back end applies
// the sampler, present-filter and integer-scale results. A later mod menu can bind the same keys.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>

namespace nxrt::display {

inline std::string norm_key(std::string s) {
    size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\t')) ++a;
    size_t b = s.size();
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t')) --b;
    for (size_t i = a; i < b; ++i) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        if (c >= 'A' && c <= 'Z') s[i] = static_cast<char>(c - 'A' + 'a');
    }
    return s.substr(a, b - a);
}

// ---- frame rate --------------------------------------------------------------------------------------------------------------------
// [fefw] fps_target. Off keeps fps60 / fps120. A fixed rate stores that target and a display rate that divides both it and 60, so
// menus stay at 60 while gameplay presents at the target. Uncapped stores 240 (the top of the per-frame fix scale) and steps by the
// measured frame time. The present override is the cap (1000): a 0 override would fall back to the title's 60 Hz.
enum class FpsMode : uint8_t { Off = 0, Fixed, Uncapped };

struct FpsPlan {
    FpsMode mode = FpsMode::Off;
    int target = 0;          // gameplay target written into the graphics object
    int display = 0;         // display rate written with it (a multiple of the target and of 60 when that fits)
    int cap_floor = 0;       // numeric [display] fps_limit is raised to this
    bool exact_step = false; // the time-manager step becomes the measured frame time
    bool pace = true;        // false: pace at cap_floor instead of `display` (a 0 override falls back to the title's 60)
    const char* warning = nullptr;
};

// Smallest positive multiple of 60 that is also a multiple of `hz`, or `hz` when that multiple would pass 1080.
inline int display_rate_for(int hz) {
    if (hz <= 0) return 0;
    int a = hz, b = 60;
    while (b) {
        const int t = a % b;
        a = b;
        b = t;
    }
    const long long lcm = static_cast<long long>(hz) / a * 60;
    if (lcm < hz || lcm > 1080) return hz;
    return static_cast<int>(lcm);
}

inline FpsPlan parse_fps_target(const std::string& raw, bool fps_sync) {
    FpsPlan p;
    const std::string s = norm_key(raw);
    if (s.empty() || s == "0" || s == "off" || s == "game" || s == "default") return p;
    if (s == "uncapped" || s == "unlimited" || s == "unlocked" || s == "max") {
        p.mode = FpsMode::Uncapped;
        p.target = 240;
        p.display = 240;
        p.cap_floor = 1000;
        p.exact_step = true;
        p.pace = false;
        return p;
    }
    char* end = nullptr;
    const long hz = std::strtol(s.c_str(), &end, 10);
    if (end == s.c_str() || *end != '\0' || hz < 48 || hz > 360) {
        p.warning = "use 48..360 or uncapped";
        return p;
    }
    p.mode = FpsMode::Fixed;
    p.target = static_cast<int>(hz);
    p.display = display_rate_for(p.target);
    p.cap_floor = p.target;
    p.exact_step = fps_sync;
    p.pace = true;
    return p;
}

// ---- cutscenes ---------------------------------------------------------------------------------------------------------------------
// How a 16:9 movie is placed on a wider target. Game and Aspect16 match the existing centred pillarbox. Aspect21 crops the frame
// to 21:9 (the viewport is the 16:9 rect whose centre is that 21:9 window, so its origin can be negative). Fill crops to the
// target's own shape. Stretch maps the frame onto the whole target.
enum class CutsceneBars : uint8_t { Game = 0, Aspect16, Aspect21, Fill, Stretch };

struct CutsceneViewport {
    int x = 0, y = 0, w = 0, h = 0;
};

inline const char* cutscene_bars_name(CutsceneBars m) {
    switch (m) {
        case CutsceneBars::Game: return "game";
        case CutsceneBars::Aspect16: return "16:9";
        case CutsceneBars::Aspect21: return "21:9";
        case CutsceneBars::Fill: return "fill";
        case CutsceneBars::Stretch: return "stretch";
    }
    return "game";
}

inline bool parse_cutscene_bars(const std::string& raw, CutsceneBars* out, const char** warning) {
    const std::string s = norm_key(raw);
    if (warning) *warning = nullptr;
    if (s.empty() || s == "game" || s == "0" || s == "off" || s == "default") {
        *out = CutsceneBars::Game;
        return true;
    }
    if (s == "16:9" || s == "16x9" || s == "pillar" || s == "pillarbox") {
        *out = CutsceneBars::Aspect16;
        return true;
    }
    if (s == "21:9" || s == "21x9" || s == "cinematic") {
        *out = CutsceneBars::Aspect21;
        return true;
    }
    if (s == "fill" || s == "crop") {
        *out = CutsceneBars::Fill;
        return true;
    }
    if (s == "stretch") {
        *out = CutsceneBars::Stretch;
        return true;
    }
    *out = CutsceneBars::Game;
    if (warning) *warning = "use game, 16:9, 21:9, fill or stretch";
    return false;
}

inline CutsceneViewport cutscene_viewport(int tw, int th, CutsceneBars mode) {
    CutsceneViewport v;
    if (tw <= 0 || th <= 0) return v;
    if (mode == CutsceneBars::Stretch) {
        v.w = tw;
        v.h = th;
        return v;
    }
    if (mode == CutsceneBars::Fill) {
        v.w = tw;
        v.h = static_cast<int>(std::lround(static_cast<double>(tw) * 9.0 / 16.0));
        v.y = (th - v.h) / 2;
        return v;
    }
    if (mode == CutsceneBars::Aspect21) {
        const int vw = std::min(tw, static_cast<int>(std::lround(static_cast<double>(th) * 21.0 / 9.0)));
        v.w = vw;
        v.h = static_cast<int>(std::lround(static_cast<double>(vw) * 9.0 / 16.0));
        v.x = (tw - v.w) / 2;
        v.y = (th - v.h) / 2;
        return v;
    }
    // Game and 16:9: the centred pillarbox the movie hook used before this key.
    const int inner = std::min(tw, static_cast<int>(std::lround(static_cast<double>(th) * 16.0 / 9.0)));
    v.x = (tw - inner) / 2;
    v.w = inner;
    v.h = th;
    return v;
}

// ---- HUD safe inset ----------------------------------------------------------------------------------------------------------------
// [fefw] hud_inset, percent 0..20 of the extra width past 16:9. 0 leaves the HUD mode's factor alone. A 16:9 HUD (factor 1) is unchanged.
inline bool parse_hud_inset(const std::string& raw, int* percent, const char** warning) {
    const std::string s = norm_key(raw);
    if (warning) *warning = nullptr;
    if (s.empty() || s == "0" || s == "off" || s == "game") {
        *percent = 0;
        return true;
    }
    std::string n = s;
    if (!n.empty() && n.back() == '%') n.pop_back();
    char* end = nullptr;
    const double v = std::strtod(n.c_str(), &end);
    if (end == n.c_str() || *end != '\0' || v < 0.0 || v > 20.0) {
        *percent = 0;
        if (warning) *warning = "use 0..20 (percent)";
        return false;
    }
    *percent = static_cast<int>(std::lround(v));
    return true;
}

inline float hud_with_inset(float hud_k, int inset_percent) {
    if (!(hud_k > 1.0f) || inset_percent <= 0) return hud_k;
    const float t = std::clamp(inset_percent, 0, 20) / 100.0f;
    return 1.0f + (hud_k - 1.0f) * (1.0f - t);
}

// ---- super-ultrawide ----------------------------------------------------------------------------------------------------------------
// [fefw] ultrawide_max_aspect: 0 keeps the output's own shape. A cap (21:9, 32:9, 48:9 or a number above 16:9) narrows a wider output
// so the 3D view does not open all the way to a triple-monitor span. The window then pillarboxes that picture.
inline bool parse_max_aspect(const std::string& raw, double* aspect, const char** warning) {
    const std::string s = norm_key(raw);
    if (warning) *warning = nullptr;
    if (s.empty() || s == "0" || s == "off" || s == "game" || s == "none") {
        *aspect = 0;
        return true;
    }
    double v = 0;
    const size_t colon = s.find(':');
    if (colon != std::string::npos) {
        char* e1 = nullptr;
        char* e2 = nullptr;
        const double a = std::strtod(s.c_str(), &e1);
        const double b = std::strtod(s.c_str() + colon + 1, &e2);
        if (e1 != s.c_str() + colon || !e2 || *e2 != '\0' || !(a > 0) || !(b > 0)) {
            *aspect = 0;
            if (warning) *warning = "use 21:9, 32:9, 48:9 or a number";
            return false;
        }
        v = a / b;
    } else {
        char* end = nullptr;
        v = std::strtod(s.c_str(), &end);
        if (end == s.c_str() || *end != '\0') {
            *aspect = 0;
            if (warning) *warning = "use 21:9, 32:9, 48:9 or a number";
            return false;
        }
    }
    if (v < 16.0 / 9.0 - 0.01 || v > 6.0) {
        *aspect = 0;
        if (warning) *warning = "aspect must be from 16:9 to 6:1";
        return false;
    }
    *aspect = v;
    return true;
}

// Narrows *w so w/h is at most max_aspect. Returns true when the width changed. Even widths.
inline bool cap_output_size(int* w, int* h, double max_aspect) {
    if (!w || !h || !(max_aspect > 0) || *h <= 0 || *w <= 0) return false;
    if (static_cast<double>(*w) / static_cast<double>(*h) <= max_aspect + 1e-4) return false;
    int nw = static_cast<int>(std::lround(static_cast<double>(*h) * max_aspect));
    nw &= ~1;
    if (nw < 64) nw = 64;
    if (nw >= *w) return false;
    *w = nw;
    return true;
}

// [fefw] ultrawide_max_width: 0 keeps 5120 when the render-target pool has room, else 3840. A set width is 3840..8192, even.
inline bool parse_max_width(const std::string& raw, int* width, const char** warning) {
    const std::string s = norm_key(raw);
    if (warning) *warning = nullptr;
    if (s.empty() || s == "0" || s == "off" || s == "game") {
        *width = 0;
        return true;
    }
    char* end = nullptr;
    const long v = std::strtol(s.c_str(), &end, 10);
    if (end == s.c_str() || *end != '\0' || v < 3840 || v > 8192) {
        *width = 0;
        if (warning) *warning = "use 0 or 3840..8192";
        return false;
    }
    *width = static_cast<int>(v) & ~1;
    return true;
}

inline int ultrawide_width_limit(int configured, bool pool_room) {
    const int built = pool_room ? 5120 : 3840;
    if (configured <= 0) return built;
    const int c = std::clamp(configured & ~1, 3840, 8192);
    if (!pool_room) return std::min(c, 3840);
    return c;
}

// ---- render scale ------------------------------------------------------------------------------------------------------------------
// [fefw] resolution_scale, used only when [fefw] render_ratio is 0 and [fefw] render is empty. 0 keeps the game's own ratio.
inline bool parse_resolution_percent(const std::string& raw, int* percent, const char** warning) {
    const std::string s = norm_key(raw);
    if (warning) *warning = nullptr;
    if (s.empty() || s == "0" || s == "off" || s == "game") {
        *percent = 0;
        return true;
    }
    if (s == "native" || s == "full") {
        *percent = 100;
        return true;
    }
    if (s == "quality") {
        *percent = 75;
        return true;
    }
    if (s == "balanced") {
        *percent = 67;
        return true;
    }
    if (s == "half" || s == "performance") {
        *percent = 50;
        return true;
    }
    if (s == "quarter") {
        *percent = 25;
        return true;
    }
    std::string n = s;
    if (!n.empty() && n.back() == '%') n.pop_back();
    char* end = nullptr;
    const double v = std::strtod(n.c_str(), &end);
    if (end == n.c_str() || *end != '\0' || v < 25.0 || v > 100.0) {
        *percent = 0;
        if (warning) *warning = "use off, 25..100, quarter, half, balanced, quality or native";
        return false;
    }
    *percent = static_cast<int>(std::lround(v));
    return true;
}

// render_ratio wins when it is set. Otherwise the percent becomes a fraction. 0 means the game's own ratio.
inline double resolution_ratio(double render_ratio, int percent) {
    if (render_ratio > 0) return render_ratio;
    if (percent <= 0) return 0;
    return static_cast<double>(percent) / 100.0;
}

// ---- filtering and presentation ----------------------------------------------------------------------------------------------------
// NVN min/mag filter values (nvn.h). Kept here so the policy can be tested without the NVN headers.
constexpr int kMinNearest = 0;
constexpr int kMinLinear = 1;
constexpr int kMinNearestMipNearest = 2;
constexpr int kMinLinearMipNearest = 3;
constexpr int kMagNearest = 0;
constexpr int kMagLinear = 1;

enum class PresentFilter : uint8_t { Game = 0, Linear, Nearest };

struct AaChoice {
    PresentFilter filter = PresentFilter::Game;
    bool portrait = false;   // nearest UI/portrait samplers become linear
    int aniso_floor = 0;     // used when no anisotropy is set anywhere else
    const char* warning = nullptr;
};

inline bool parse_anisotropy(const std::string& raw, int* level, const char** warning) {
    const std::string s = norm_key(raw);
    if (warning) *warning = nullptr;
    if (s.empty() || s == "0" || s == "off" || s == "game") {
        *level = 0;
        return true;
    }
    char* end = nullptr;
    const long v = std::strtol(s.c_str(), &end, 10);
    if (end == s.c_str() || *end != '\0' || (v != 2 && v != 4 && v != 8 && v != 16)) {
        *level = 0;
        if (warning) *warning = "use 0, 2, 4, 8 or 16";
        return false;
    }
    *level = static_cast<int>(v);
    return true;
}

inline bool parse_lod_bias(const std::string& raw, double* bias, const char** warning) {
    const std::string s = norm_key(raw);
    if (warning) *warning = nullptr;
    if (s.empty() || s == "0" || s == "off" || s == "game") {
        *bias = 0;
        return true;
    }
    char* end = nullptr;
    const double v = std::strtod(s.c_str(), &end);
    if (end == s.c_str() || *end != '\0' || v < -2.0 || v > 2.0) {
        *bias = 0;
        if (warning) *warning = "use -2..2";
        return false;
    }
    *bias = v;
    return true;
}

inline bool parse_msaa(const std::string& raw, int* samples, const char** warning) {
    const std::string s = norm_key(raw);
    if (warning) *warning = nullptr;
    if (s.empty() || s == "0" || s == "off" || s == "game") {
        *samples = 0;
        return true;
    }
    char* end = nullptr;
    const long v = std::strtol(s.c_str(), &end, 10);
    if (end == s.c_str() || *end != '\0' || (v != 2 && v != 4)) {
        *samples = 0;
        if (warning) *warning = "use 0, 2 or 4 (presentation quality, not a multisample G-buffer)";
        return false;
    }
    *samples = static_cast<int>(v);
    return true;
}

inline PresentFilter present_filter_from_name(const std::string& s, bool* portrait) {
    if (portrait) *portrait = false;
    if (s == "linear" || s == "bilinear") return PresentFilter::Linear;
    if (s == "nearest" || s == "point") return PresentFilter::Nearest;
    if (s == "portrait" || s == "portrait_linear") {
        if (portrait) *portrait = true;
        return PresentFilter::Linear;
    }
    return PresentFilter::Game;
}

// [fefw] output_filter wins when it is not "game". Otherwise [fefw] msaa 2 is linear present filtering and 4 also filters
// point-sampled portraits and asks for 4x anisotropy. Otherwise [fefw] aa. The deferred scene stays one sample: the game's
// targets and shaders are single-sample, so these steps are the present filter and the sampler policy.
inline bool resolve_aa(const std::string& aa, int msaa, const std::string& output_filter, AaChoice* out) {
    *out = AaChoice{};
    const std::string of = norm_key(output_filter);
    const std::string a = norm_key(aa);
    bool named = false;
    if (!of.empty() && of != "game" && of != "0" && of != "off" && of != "default") {
        bool portrait = false;
        const PresentFilter f = present_filter_from_name(of, &portrait);
        if (f == PresentFilter::Game && !portrait) {
            out->warning = "output_filter: use game, linear, nearest or portrait";
            return false;
        }
        out->filter = f;
        out->portrait = portrait;
        named = true;
    }
    if (!named && msaa == 4) {
        out->filter = PresentFilter::Linear;
        out->portrait = true;
        out->aniso_floor = 4;
        named = true;
    } else if (!named && msaa == 2) {
        out->filter = PresentFilter::Linear;
        named = true;
    }
    if (!named && !a.empty() && a != "off" && a != "0" && a != "game" && a != "default") {
        bool portrait = false;
        const PresentFilter f = present_filter_from_name(a, &portrait);
        if (f == PresentFilter::Game && !portrait) {
            out->warning = "aa: use off, linear or portrait";
            return false;
        }
        out->filter = f;
        out->portrait = portrait;
    }
    return out->warning == nullptr;
}

inline bool present_use_nearest(bool one_to_one, PresentFilter filter) {
    if (filter == PresentFilter::Linear) return false;
    if (filter == PresentFilter::Nearest) return true;
    return one_to_one;
}

struct PictureRect {
    double x = 0, y = 0, w = 0, h = 0;
};

// The present rectangle. integer_scale letterboxes to the largest whole multiple of the source that fits; a source larger than
// the destination keeps the normal aspect fit.
inline PictureRect fit_picture(double cw, double ch, double dw, double dh, bool keep_aspect, bool integer_scale) {
    if (!(cw > 0) || !(ch > 0) || !(dw > 0) || !(dh > 0) || !keep_aspect) return {0, 0, dw, dh};
    double pw = 0, ph = 0;
    if (integer_scale && dw + 1e-6 >= cw && dh + 1e-6 >= ch) {
        const int s = std::max(1, static_cast<int>(std::min(std::floor(dw / cw), std::floor(dh / ch))));
        pw = cw * s;
        ph = ch * s;
    } else {
        const double a = cw / ch, b = dw / dh;
        if (a > b) {
            pw = dw;
            ph = dw / a;
        } else {
            ph = dh;
            pw = dh * a;
        }
    }
    return {(dw - pw) * 0.5, (dh - ph) * 0.5, pw, ph};
}

struct SamplerPolicyIn {
    int min_filter = 0, mag_filter = 0, compare_mode = 0;
    float lod_bias = 0, max_anisotropy = 1;
};

struct SamplerPolicyOut {
    int min_filter = 0, mag_filter = 0;
    float lod_bias = 0, max_anisotropy = 1;
};

inline bool min_filter_mips(int min_filter) { return min_filter >= kMinNearestMipNearest; }

inline bool min_filter_linear(int min_filter) {
    return min_filter == kMinLinear || min_filter == kMinLinearMipNearest || min_filter == 5;   // LINEAR_MIPMAP_LINEAR
}

// Shadow comparison samplers are left alone. Portrait filtering turns a nearest (or nearest-mip-nearest) colour sampler into the
// linear equivalent. Anisotropy and LOD bias then follow the same rules as the display page: mipped linear samplers only.
inline SamplerPolicyOut apply_sampler_policy(const SamplerPolicyIn& in, int aniso, float lod_bias, bool portrait) {
    SamplerPolicyOut o{in.min_filter, in.mag_filter, in.lod_bias, in.max_anisotropy};
    if (in.compare_mode != 0) return o;
    if (portrait && in.mag_filter == kMagNearest) {
        if (in.min_filter == kMinNearest) {
            o.mag_filter = kMagLinear;
            o.min_filter = kMinLinear;
        } else if (in.min_filter == kMinNearestMipNearest) {
            o.mag_filter = kMagLinear;
            o.min_filter = kMinLinearMipNearest;
        }
    }
    const bool mips = min_filter_mips(o.min_filter);
    if (aniso > 1 && mips && min_filter_linear(o.min_filter) && o.mag_filter == kMagLinear)
        o.max_anisotropy = std::max(o.max_anisotropy, static_cast<float>(aniso));
    if (lod_bias != 0.0f && mips) o.lod_bias += lod_bias;
    return o;
}

// ---- post toggles ------------------------------------------------------------------------------------------------------------------
// [fefw] post_bloom / post_dof / post_sharpen / post_motion_blur / post_vignette. Empty or "default" leaves the [hdr] strength.
// "off" forces 0, "on" forces 1, a number is clamped to the effect's range. An explicit [hdr] key wins over these.
inline bool parse_post_toggle(const std::string& raw, double lo, double hi, double* out, const char** warning) {
    const std::string s = norm_key(raw);
    if (warning) *warning = nullptr;
    if (s.empty() || s == "default" || s == "game") return false;
    if (s == "off" || s == "false" || s == "no") {
        *out = 0;
        return true;
    }
    if (s == "on" || s == "true" || s == "yes") {
        *out = std::clamp(1.0, lo, hi);
        return true;
    }
    char* end = nullptr;
    const double v = std::strtod(s.c_str(), &end);
    if (end == s.c_str() || *end != '\0') {
        if (warning) *warning = "use default, off, on or a number";
        return false;
    }
    *out = std::clamp(v, lo, hi);
    return true;
}

}  // namespace nxrt::display
