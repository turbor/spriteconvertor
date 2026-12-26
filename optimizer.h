// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 David Heremans
//
// This program is free software: you can redistribute it and/or modify it under the terms of the
// GNU General Public License as published by the Free Software Foundation, either version 3 of the
// License, or (at your option) any later version. It is distributed WITHOUT ANY WARRANTY; without
// even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
// See the LICENSE file, or <https://www.gnu.org/licenses/>.

// Reorders palette entries (never changes the colours) so tiles need fewer sprites / lose less colour.
#pragma once
#include <cmath>
#include <numeric>
#include <random>
#include "msx_sprite.h"

namespace msx {

using Perm = std::array<uint8_t, 16>;   // perm[old index] = new index

inline Perm identity() { Perm p; std::iota(p.begin(), p.end(), 0); return p; }

class Optimizer {
public:
    // tiles use indices of `pal`; locked[i] keeps entry i where it is.
    void start(const Converter& conv, const std::vector<Tile>& tiles, const Palette& pal,
               const std::array<bool, 16>& locked, int maxSprites) {
        maxSprites_ = maxSprites;
        // Minimum sprites for every set of indices: start from exact masks, then spread to subsets.
        need_.assign(65536, 99);
        need_[0] = 0;
        for (const auto& c : conv.configs())
            need_[c.mask] = std::min<uint8_t>(need_[c.mask], uint8_t(c.attr.size()));
        for (int b = 0; b < 16; ++b)
            for (int m = 0; m < 65536; ++m)
                if (!(m & (1 << b))) need_[m] = std::min(need_[m], need_[m | (1 << b)]);

        // Identical colours form one class, so any copy can satisfy a pixel.
        for (int i = 0; i < 16; ++i) {
            class_[i] = i;
            for (int j = 0; j < i; ++j)
                if (colorDist(pal[i], pal[j]) == 0) { class_[i] = class_[j]; break; }
        }
        for (int a = 0; a < 16; ++a)
            for (int b = 0; b < 16; ++b) dist_[a][b] = colorDist(pal[a], pal[b]);

        lines_.clear();
        tiles_.clear();
        std::map<std::array<uint16_t, 16>, int> ids;
        for (const Tile& t : tiles) {
            std::array<int, 16> refs;
            for (int y = 0; y < 16; ++y) {
                std::array<uint16_t, 16> hist{};
                for (uint8_t v : t[y])
                    if (v != TRANSPARENT) ++hist[class_[v]];
                auto it = ids.emplace(hist, int(lines_.size()));
                if (it.second) lines_.push_back(hist);
                refs[y] = it.first->second;
            }
            tiles_.push_back(refs);
        }
        free_.clear();
        for (int i = 0; i < 16; ++i)
            if (!locked[i]) free_.push_back(i);

        memo_.assign(65536, 0);
        stamp_.assign(65536, 0);
        generation_ = 0;
        iter_ = 0;
        cur_ = best_ = identity();
        curScore_ = bestScore_ = score(cur_);
    }

    // Runs simulated annealing for one slice; returns true when finished.
    bool step(int iterations) {
        if (free_.size() < 2) return true;
        std::uniform_int_distribution<size_t> pick(0, free_.size() - 1);
        std::uniform_real_distribution<double> unit(0, 1);
        for (int n = 0; n < iterations && iter_ < TOTAL; ++n, ++iter_) {
            const int run = TOTAL / RESTARTS;
            if (iter_ % run == 0 && iter_) { cur_ = best_; curScore_ = bestScore_; shuffle(); }
            int a = free_[pick(rng_)], b = free_[pick(rng_)];
            Perm next = cur_;
            int ia = -1, ib = -1;   // which old entries sit at positions a and b
            for (int i = 0; i < 16; ++i) {
                if (next[i] == a) ia = i;
                if (next[i] == b) ib = i;
            }
            if (class_[ia] == class_[ib]) continue;   // swapping copies changes nothing
            std::swap(next[ia], next[ib]);
            double s = score(next);
            // Temperature relative to the score, cooling within each restart.
            double temp = (curScore_ * 0.02 + 1) * std::pow(0.01, double(iter_ % run) / run);
            if (s <= curScore_ || unit(rng_) < std::exp((curScore_ - s) / temp)) {
                cur_ = next;
                curScore_ = s;
                if (s < bestScore_) { best_ = next; bestScore_ = s; }
            }
        }
        return iter_ >= TOTAL;
    }

    float progress() const { return float(iter_) / TOTAL; }
    const Perm& best() const { return best_; }

private:
    static constexpr int TOTAL = 24000, RESTARTS = 4;

    void shuffle() {
        for (size_t i = free_.size(); i > 1; --i) {
            int a = free_[i - 1], b = free_[rng_() % i];
            for (auto& p : cur_) p = uint8_t(p == a ? b : p == b ? a : p);
        }
        curScore_ = score(cur_);
    }

    // Fewest sprites showing all colour classes in `set`, trying every duplicate.
    int minSprites(int set, int posMask, const std::array<uint16_t, 16>& where) const {
        if (!set) return need_[posMask];
        int c = 0;
        while (!(set & (1 << c))) ++c;
        int best = 99;
        for (int m = where[c]; m; m &= m - 1)
            best = std::min(best, minSprites(set & ~(1 << c), posMask | (m & -m), where));
        return best;
    }

    double score(const Perm& perm) {
        ++generation_;
        std::array<uint16_t, 16> where{};
        for (int i = 0; i < 16; ++i) where[class_[i]] |= uint16_t(1 << perm[i]);
        auto cost = [&](int set) {
            if (stamp_[set] != generation_) {
                stamp_[set] = generation_;
                memo_[set] = uint8_t(minSprites(set, 0, where));
            }
            return int(memo_[set]);
        };

        std::vector<std::pair<double, int>> res;   // per unique line: colour error, sprites
        res.reserve(lines_.size());
        for (const auto& h : lines_) {
            int set = 0;
            for (int c = 0; c < 16; ++c)
                if (h[c]) set |= 1 << c;
            double err = 0;
            int n = cost(set);
            if (n > maxSprites_) {   // over the limit: find the best subset of colours to keep
                err = 1e12;
                for (int sub = (set - 1) & set; sub; sub = (sub - 1) & set) {
                    double e = 0;
                    for (int c = 0; c < 16 && e < err; ++c) {
                        if (!h[c] || (sub & (1 << c))) continue;
                        int d = 1 << 30;
                        for (int k = 0; k < 16; ++k)
                            if (sub & (1 << k)) d = std::min(d, dist_[c][k]);
                        e += double(d) * h[c];
                    }
                    if (e < err && cost(sub) <= maxSprites_) { err = e; n = cost(sub); }
                }
            }
            res.push_back({err, n});
        }
        double error = 0, sprites = 0, lineSum = 0;
        for (const auto& t : tiles_) {
            int most = 0;
            for (int id : t) {
                error += res[id].first;
                lineSum += res[id].second;
                most = std::max(most, res[id].second);
            }
            sprites += most;
        }
        // Colour error dominates, then sprites per tile, then sprites per line.
        return error * 1000 + sprites * 100 + lineSum;
    }

    std::vector<uint8_t> need_, memo_;
    std::vector<uint32_t> stamp_;
    uint32_t generation_ = 0;
    std::vector<std::array<uint16_t, 16>> lines_;
    std::vector<std::array<int, 16>> tiles_;
    std::vector<int> free_;
    int class_[16], dist_[16][16], maxSprites_ = 4, iter_ = 0;
    Perm cur_, best_;
    double curScore_ = 0, bestScore_ = 0;
    std::mt19937 rng_{12345};
};

}  // namespace msx
