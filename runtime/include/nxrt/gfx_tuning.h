// SPDX-License-Identifier: GPL-3.0-or-later
// Display tuning that the NVN back end reads on the render thread (S10): texture filtering overrides. Play mode writes them
// from the settings page; the sampler cache includes them in its key, so a change takes effect on the next draw without a restart.
#pragma once
#include <atomic>

namespace nxrt::gfx {

struct Tuning {
    std::atomic<int> anisotropy{0};        // 0 = what the game's samplers ask for; 2, 4, 8, 16 = at least this much on every filtering sampler
    std::atomic<float> lod_bias{0.0f};     // added to the LOD bias of every sampler (negative = sharper)
    std::atomic<int> portrait_filter{0};   // 1: nearest colour samplers become linear ([fefw] aa = portrait, or msaa = 4)
    std::atomic<int> output_filter{0};     // 0 game (nearest at 1:1), 1 force linear, 2 force nearest ([fefw] output_filter / aa / msaa)
    std::atomic<int> integer_scale{0};     // 1: the present letterboxes to a whole multiple of the source ([fefw] integer_scale)
    std::atomic<float> render_scale{0.0f};  // the NVN back end's resolution scale from the game's play settings ([display] render_scale); 0 = not set
    // A game's live scale on some floats of one fragment shader's uniform block (Pokopia: the fog strength on its height-fog pass). When the
    // scale is not 1, that block is bound from a copy in the upload ring with the chosen floats multiplied; the game's memory is left alone.
    std::atomic<uint64_t> ufs_hash{0};     // the fragment shader's hash (its 16 hex digits as a number); 0 = off
    std::atomic<int> ufs_block{-1};        // the uniform block (NVN index, the N of fp_cN)
    std::atomic<uint32_t> ufs_mask{0};     // bit i: the float at byte offset 4 * i of the block
    std::atomic<float> ufs_scale{1.0f};
};

Tuning& tuning();                          // process-wide

// Folds [fefw] anisotropy, texture_lod_bias, aa, msaa, output_filter and integer_scale into the tuning atomics. A display-page
// anisotropy or LOD bias that is not 0 wins over the [fefw] key. Safe from the play thread; the render thread reads the atomics.
void apply_fefw_display_tuning(int display_aniso, double display_lod);
// Present sampler: nearest when the picture is 1:1, unless [fefw] output_filter / aa / msaa says otherwise.
bool present_use_nearest(bool one_to_one);
bool integer_scale_enabled();

}  // namespace nxrt::gfx
