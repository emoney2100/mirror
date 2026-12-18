// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// Fermi 2D copies a single slice of a possibly multi-slice block-linear surface. These tests
// check that the software blitter (Swizzle/UnswizzleSubrect) and the texture cache path
// (single-slice image that keeps the block depth) both address slice 0 only.

#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "video_core/textures/decoders.h"

import common.types;

using namespace Tegra::Texture;

namespace {

// Unique value per (slice, x, y, byte) so any mis-addressing is visible.
u8 Pattern(u32 z, u32 x, u32 y, u32 b) {
    return static_cast<u8>((z * 97) ^ (x * 13) ^ (y * 31) ^ (b * 7) ^ ((x + y) >> 3));
}

struct Volume {
    u32 w, h, d, bpp;
    std::vector<u8> linear;
    Volume(u32 w_, u32 h_, u32 d_, u32 bpp_) : w{w_}, h{h_}, d{d_}, bpp{bpp_} {
        linear.resize(size_t{w} * h * d * bpp);
        for (u32 z = 0; z < d; ++z)
            for (u32 y = 0; y < h; ++y)
                for (u32 x = 0; x < w; ++x)
                    for (u32 b = 0; b < bpp; ++b)
                        linear[((size_t{z} * h + y) * w + x) * bpp + b] = Pattern(z, x, y, b);
    }
    bool SubrectMatches(const std::vector<u8>& out, u32 z, u32 x0, u32 y0, u32 ex, u32 ey) const {
        for (u32 y = 0; y < ey; ++y)
            for (u32 x = 0; x < ex; ++x)
                for (u32 b = 0; b < bpp; ++b)
                    if (out[(size_t{y} * ex + x) * bpp + b] != Pattern(z, x0 + x, y0 + y, b))
                        return false;
        return true;
    }
};

void RunCase(u32 w, u32 h, u32 d, u32 bpp, u32 bh, u32 bd) {
    Volume vol(w, h, d, bpp);
    const size_t tiled_size = CalculateSize(true, bpp, w, h, d, bh, bd);
    std::vector<u8> tiled(tiled_size, 0xCD);
    SwizzleTexture(tiled, vol.linear, bpp, w, h, d, bh, bd);

    // Sanity: full round trip of the 3D surface.
    std::vector<u8> round(vol.linear.size());
    UnswizzleTexture(round, tiled, bpp, w, h, d, bh, bd);
    CHECK(round == vol.linear);

    // 1. Software blitter source read: Fermi2D src with depth=d, layer=0, full and offset rects.
    const u32 rects[][4] = {{0, 0, w, h}, {5, 3, w / 2, h / 3}, {w - 9, h - 7, 9, 7}, {17, 33, 1, 1}};
    for (const auto& r : rects) {
        std::vector<u8> out(size_t{r[2]} * r[3] * bpp);
        UnswizzleSubrect(out, tiled, bpp, w, h, d, r[0], r[1], r[2], r[3], bh, bd, r[2] * bpp);
        CHECK(vol.SubrectMatches(out, 0, r[0], r[1], r[2], r[3]));
    }

    // 2. Texture cache source image: ImageInfo(Fermi2D::Surface) uses depth=1 and keeps the block
    //    depth (AdjustMipBlockSize keeps it for single-level images). Must read slice 0.
    {
        std::vector<u8> out(size_t{w} * h * bpp);
        UnswizzleTexture(out, tiled, bpp, w, h, 1, bh, bd);
        CHECK(vol.SubrectMatches(out, 0, 0, 0, w, h));
    }

    // 3. Sensitivity check: if the block depth were dropped, slice 0 would be misread.
    if (bd > 0 && h > (8u << bh)) {
        std::vector<u8> out(size_t{w} * h * bpp);
        UnswizzleTexture(out, tiled, bpp, w, h, 1, bh, 0);
        CHECK(!vol.SubrectMatches(out, 0, 0, 0, w, h));
    }

    // 4. Software blitter destination write into slice 0 of a multi-slice surface must leave the
    //    other slices untouched (their GOBs are interleaved with slice 0 when bd > 0).
    {
        std::vector<u8> dst = tiled;
        const u32 x0 = 3, y0 = 9, ex = w / 2, ey = h / 2;
        std::vector<u8> fill(size_t{ex} * ey * bpp, 0x5A);
        SwizzleSubrect(dst, fill, bpp, w, h, d, x0, y0, ex, ey, bh, bd, ex * bpp);
        std::vector<u8> after(vol.linear.size());
        UnswizzleTexture(after, dst, bpp, w, h, d, bh, bd);
        bool slice0_ok = true, others_ok = true;
        for (u32 z = 0; z < d; ++z)
            for (u32 y = 0; y < h; ++y)
                for (u32 x = 0; x < w; ++x)
                    for (u32 b = 0; b < bpp; ++b) {
                        const u8 v = after[((size_t{z} * h + y) * w + x) * bpp + b];
                        const bool inside = z == 0 && x >= x0 && x < x0 + ex && y >= y0 &&
                                            y < y0 + ey;
                        const u8 expect = inside ? 0x5A : Pattern(z, x, y, b);
                        if (v != expect) {
                            (z == 0 ? slice0_ok : others_ok) = false;
                        }
                    }
        CHECK(slice0_ok);
        CHECK(others_ok);
    }

    // 5. Single-slice surfaces (the common case) still behave exactly as before.
    if (d == 1) {
        std::vector<u8> out(size_t{w} * h * bpp);
        UnswizzleSubrect(out, tiled, bpp, w, h, 1, 0, 0, w, h, bh, bd, w * bpp);
        CHECK(out == vol.linear);
    }
}

} // Anonymous namespace

TEST_CASE("Fermi2D::MultiSliceSwizzle", "[video_core]") {
    for (u32 bpp : {1u, 2u, 4u, 8u, 16u}) {
        for (u32 d : {1u, 2u, 3u, 4u, 8u}) {
            for (u32 bd = 0; bd <= 3; ++bd) {
                for (u32 bh = 0; bh <= 4; ++bh) {
                    RunCase(96, 80, d, bpp, bh, bd);
                }
            }
        }
    }
    RunCase(300, 37, 5, 4, 2, 2);
}
