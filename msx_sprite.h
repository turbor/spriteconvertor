// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 David Heremans
//
// This program is free software: you can redistribute it and/or modify it under the terms of the
// GNU General Public License as published by the Free Software Foundation, either version 3 of the
// License, or (at your option) any later version. It is distributed WITHOUT ANY WARRANTY; without
// even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
// See the LICENSE file, or <https://www.gnu.org/licenses/>.

// MSX2 (V9938) sprite mode 2: convert a 16x16 block of palette indices into OR-combined sprites.
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <map>
#include <vector>

namespace msx {

struct RGB { uint8_t r = 0, g = 0, b = 0; };
using Palette = std::array<RGB, 16>;
using Tile = std::array<std::array<uint8_t, 16>, 16>;   // [y][x] palette index, TRANSPARENT = empty
constexpr uint8_t TRANSPARENT = 255;
constexpr uint8_t CC = 0x40;                            // colour table: OR with previous sprite

inline int colorDist(RGB a, RGB b) {
    int dr = a.r - b.r, dg = a.g - b.g, db = a.b - b.b;
    return 2 * dr * dr + 4 * dg * dg + 3 * db * db;
}

struct Sprite {
    uint8_t pattern[32] = {};   // 16 bytes left half, then 16 bytes right half
    uint8_t color[16] = {};     // per line: colour | CC
};

struct Result {
    std::vector<Sprite> sprites;   // lowest number (highest priority) first
    int wrongPixels = 0;
};

// One way of programming a single scanline.
struct LineConfig {
    uint16_t mask;                 // bit c set = colour c can be shown
    std::vector<uint8_t> attr;     // one colour byte per sprite, CC=0 starts a group
};

class Converter {
public:
    Converter() {
        // Every group (1 CC=0 sprite + up to 3 CC=1 sprites) and the colours it can produce.
        std::vector<LineConfig> groups[5];
        for (int bits = 1; bits < (1 << 15); ++bits) {
            std::vector<uint8_t> cols;
            for (int i = 0; i < 15; ++i)
                if (bits & (1 << i)) cols.push_back(uint8_t(i + 1));
            if (cols.size() > 4) continue;
            LineConfig g{0, {}};
            for (int s = 1; s < (1 << cols.size()); ++s) {
                int v = 0;
                for (size_t i = 0; i < cols.size(); ++i)
                    if (s & (1 << i)) v |= cols[i];
                g.mask |= uint16_t(1 << v);
            }
            for (size_t i = 0; i < cols.size(); ++i)
                g.attr.push_back(uint8_t(cols[i] | (i ? CC : 0)));
            groups[cols.size()].push_back(g);
        }
        // Combine groups; keep only the cheapest way to reach each colour set.
        std::vector<LineConfig> level[5];
        std::map<uint16_t, bool> seen;
        level[0].push_back({0, {}});
        for (int k = 1; k <= 4; ++k)
            for (int size = 1; size <= k; ++size)
                for (const auto& base : level[k - size])
                    for (const auto& g : groups[size]) {
                        uint16_t m = base.mask | g.mask;
                        if (seen.count(m)) continue;
                        seen[m] = true;
                        LineConfig c{m, base.attr};
                        c.attr.insert(c.attr.end(), g.attr.begin(), g.attr.end());
                        level[k].push_back(c);
                    }
        for (auto& l : level) configs_.insert(configs_.end(), l.begin(), l.end());
    }

    // maxSprites 1..4. Four sprites are always enough for an exact 15-colour result.
    Result convert(const Tile& tile, const Palette& pal, int maxSprites) const {
        Result res;
        int dist[16][16];
        for (int a = 0; a < 16; ++a)
            for (int b = 0; b < 16; ++b) dist[a][b] = colorDist(pal[a], pal[b]);

        for (int y = 0; y < 16; ++y) {
            int count[16] = {};
            for (int x = 0; x < 16; ++x)
                if (tile[y][x] != TRANSPARENT) ++count[tile[y][x]];

            const LineConfig* best = &configs_[0];   // empty
            long bestErr = -1;
            bool any = false;
            for (int c = 0; c < 16; ++c) any |= count[c] > 0;
            for (const auto& cfg : configs_) {
                if (!any) break;
                if (cfg.attr.empty()) continue;
                if ((int)cfg.attr.size() > maxSprites) break;   // sorted by sprite count
                long err = 0;
                for (int c = 0; c < 16; ++c) {
                    if (!count[c]) continue;
                    int d = 1 << 30;
                    for (int v = 1; v < 16; ++v)
                        if (cfg.mask & (1 << v)) d = std::min(d, dist[c][v]);
                    err += long(d) * count[c];
                    if (bestErr >= 0 && err >= bestErr) break;
                }
                if (bestErr < 0 || err < bestErr) { bestErr = err; best = &cfg; }
                if (bestErr == 0) break;
            }

            const size_t n = best->attr.size();
            if (res.sprites.size() < n) res.sprites.resize(n);
            for (size_t i = 0; i < n; ++i) res.sprites[i].color[y] = best->attr[i];

            for (int x = 0; x < 16; ++x) {
                uint8_t want = tile[y][x];
                if (want == TRANSPARENT) continue;
                // Find the group + subset whose OR is closest to the wanted colour.
                int bestD = 1 << 30, bestBits = 0;
                for (size_t start = 0; start < n;) {
                    size_t end = start + 1;
                    while (end < n && (best->attr[end] & CC)) ++end;
                    for (int s = 1; s < (1 << (end - start)); ++s) {
                        int v = 0;
                        for (size_t i = start; i < end; ++i)
                            if (s & (1 << (i - start))) v |= best->attr[i] & 15;
                        if (dist[want][v] < bestD) { bestD = dist[want][v]; bestBits = s << start; }
                    }
                    start = end;
                }
                if (bestD != 0 || !bestBits) ++res.wrongPixels;
                for (size_t i = 0; i < n; ++i)
                    if (bestBits & (1 << i))
                        res.sprites[i].pattern[(x / 8) * 16 + y] |= uint8_t(0x80 >> (x & 7));
            }
        }
        return res;
    }

    const std::vector<LineConfig>& configs() const { return configs_; }

private:
    std::vector<LineConfig> configs_;
};

inline bool spriteBit(const Sprite& s, int x, int y) {
    return s.pattern[(x / 8) * 16 + y] & (0x80 >> (x & 7));
}

// Emulates how the VDP mixes the stacked sprites.
inline Tile render(const std::vector<Sprite>& sp) {
    Tile t;
    for (int y = 0; y < 16; ++y)
        for (int x = 0; x < 16; ++x) {
            t[y][x] = TRANSPARENT;
            for (size_t i = 0; i < sp.size();) {
                bool hit = false;
                int v = 0;
                size_t j = i;
                do {
                    if (spriteBit(sp[j], x, y)) { hit = true; v |= sp[j].color[y] & 15; }
                    ++j;
                } while (j < sp.size() && (sp[j].color[y] & CC));
                if (hit) { t[y][x] = uint8_t(v); break; }
                i = j;
            }
        }
    return t;
}

}  // namespace msx
