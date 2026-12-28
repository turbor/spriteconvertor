// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 David Heremans
//
// This program is free software: you can redistribute it and/or modify it under the terms of the
// GNU General Public License as published by the Free Software Foundation, either version 3 of the
// License, or (at your option) any later version. It is distributed WITHOUT ANY WARRANTY; without
// even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
// See the LICENSE file, or <https://www.gnu.org/licenses/>.

// Loading, conversion and saving, shared by the GUI and the command line tool.
#pragma once
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <numeric>
#include <string>
#define STBI_WINDOWS_UTF8
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"
#include "optimizer.h"

struct App {
    char imagePath[512] = "", palPath[512] = "";
    std::string status = "Load an image and a .pl5 palette (or drop the files on the window).";

    msx::Palette pal{};
    std::vector<uint8_t> palData;     // raw file, may hold several 32-byte palettes
    int palBank = 0;

    int w = 0, h = 0;
    bool isSc5 = false;
    std::vector<uint8_t> source;      // PNG: RGBA, SC5: one index per pixel
    std::vector<uint8_t> indexed;     // palette index or TRANSPARENT

    unsigned texture = 0;              // GL name, used by the GUI only
    std::vector<uint8_t> rgba;        // picture of the image panel
    bool textureDirty = false;
    float zoom = 3.0f;
    bool showConverted = true;
    int background = 0;               // palette index treated as transparent
    int maxSprites = 4;
    int selX = -1, selY = -1;
    msx::Result result;
    msx::Converter converter;

    msx::Palette basePal{};           // as loaded; pal is basePal reordered by perm
    msx::Perm perm = msx::identity();
    bool palHeader = false;
    std::vector<uint8_t> pixels;      // full image in the new indices, for saving
    std::vector<uint8_t> sc5File;
    std::array<bool, 16> locked{};
    msx::Optimizer optimizer;
    bool optimising = false;
    std::string report;
    int selColor = 0;
    bool solidBackground = false;     // tile previews: one colour instead of the checkerboard
    float backColor[3] = {1.0f, 0.0f, 1.0f};
    unsigned spriteTexture = 0;         // whole image as the sprites would show it
    bool showSprites = false, spritesDirty = true;
    int spriteWrong = 0, spriteCount = 0;
    bool remapOnSwap = true;          // off: only the palette entries move
    bool keepImageColors = false;     // on: a newly loaded palette does not recolour SC5/GE5
    std::vector<uint8_t> raw;         // image as loaded, before downscaling
    int rawW = 0, rawH = 0;
    int scaleChoice = 0;              // 0 = automatic
    int detected = 1, factor = 1;
};

// Paths are UTF-8, also on Windows.
static std::filesystem::path fsPath(const std::string& p) { return std::filesystem::u8path(p); }

static std::vector<uint8_t> readFile(const char* path) {
    std::ifstream f(fsPath(path), std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

static std::string lowerExt(const std::string& p) {
    auto dot = p.find_last_of('.');
    std::string e = dot == std::string::npos ? "" : p.substr(dot + 1);
    for (char& c : e) c = char(std::tolower((unsigned char)c));
    return e;
}

static msx::Tile tileAt(const App& a, int tx, int ty) {
    msx::Tile t;
    for (int y = 0; y < 16; ++y)
        for (int x = 0; x < 16; ++x) {
            int px = tx * 16 + x, py = ty * 16 + y;
            t[y][x] = (px < a.w && py < a.h) ? a.indexed[py * a.w + px] : msx::TRANSPARENT;
        }
    return t;
}

// Re-map the source to the palette, rebuild the texture and the selected tile.
static void refresh(App& a) {
    if (a.w == 0) return;
    for (int i = 0; i < 16; ++i) a.pal[a.perm[i]] = a.basePal[i];
    a.indexed.assign(size_t(a.w) * a.h, msx::TRANSPARENT);
    a.pixels.assign(size_t(a.w) * a.h, uint8_t(a.background));
    std::vector<uint8_t>& rgba = a.rgba;
    rgba.assign(size_t(a.w) * a.h * 4, 0);
    for (size_t i = 0; i < a.indexed.size(); ++i) {
        int idx = -1;
        if (a.isSc5) {
            idx = a.source[i];
        } else if (a.source[i * 4 + 3] >= 128) {
            msx::RGB c{a.source[i * 4], a.source[i * 4 + 1], a.source[i * 4 + 2]};
            idx = 0;
            for (int p = 1; p < 16; ++p)
                if (msx::colorDist(c, a.basePal[p]) < msx::colorDist(c, a.basePal[idx])) idx = p;
        }
        if (idx >= 0) a.pixels[i] = uint8_t(idx = a.perm[idx]);
        if (idx >= 0 && idx != a.background) {
            if (idx == 0) {   // sprites use colours 1..15: take the closest one
                idx = 1;
                for (int p = 2; p < 16; ++p)
                    if (msx::colorDist(a.pal[0], a.pal[p]) < msx::colorDist(a.pal[0], a.pal[idx])) idx = p;
            }
            a.indexed[i] = uint8_t(idx);
        }
        if (!a.showConverted && !a.isSc5) {
            std::copy_n(&a.source[i * 4], 4, &rgba[i * 4]);
        } else {
            int shown = a.isSc5 ? a.pixels[i] : idx;
            if (shown < 0) continue;
            msx::RGB c = a.pal[shown];
            rgba[i * 4] = c.r; rgba[i * 4 + 1] = c.g; rgba[i * 4 + 2] = c.b; rgba[i * 4 + 3] = 255;
        }
    }
    a.textureDirty = true;
    a.spritesDirty = true;
    if (a.selX >= 0) a.result = a.converter.convert(tileAt(a, a.selX, a.selY), a.pal, a.maxSprites);
}

static void applyPalette(App& a) {
    const uint8_t* d = a.palData.data() + a.palBank * 32;
    for (int i = 0; i < 16; ++i) {
        // byte 0: 0RRR0BBB, byte 1: 00000GGG
        auto scale = [](int v) { return uint8_t((v & 7) * 255 / 7); };
        a.basePal[i] = {scale(d[i * 2] >> 4), scale(d[i * 2 + 1]), scale(d[i * 2])};
    }
    a.perm = msx::identity();
    a.pal = a.basePal;
    a.optimising = false;
    a.report.clear();
    refresh(a);
}

// Largest n for which the image consists of n x n blocks of equal pixels.
static int detectScale(const App& a) {
    const int bpp = a.isSc5 ? 1 : 4;
    auto differs = [&](int p, int q) {
        return !std::equal(&a.raw[size_t(p) * bpp], &a.raw[size_t(p) * bpp] + bpp, &a.raw[size_t(q) * bpp]);
    };
    int g = std::gcd(a.rawW, a.rawH);
    bool anyEdge = false;
    for (int y = 0; y < a.rawH && g > 1; ++y)
        for (int x = 0; x < a.rawW; ++x) {
            int p = y * a.rawW + x;
            if (x && differs(p, p - 1)) { g = std::gcd(g, x); anyEdge = true; }
            if (y && differs(p, p - a.rawW)) { g = std::gcd(g, y); anyEdge = true; }
        }
    return anyEdge && g <= 16 ? g : 1;
}

// Rebuilds the working image from the loaded one, taking one pixel per block.
static void applyScale(App& a) {
    const int bpp = a.isSc5 ? 1 : 4, f = a.scaleChoice ? a.scaleChoice : a.detected;
    a.factor = f;
    a.w = (a.rawW + f - 1) / f;
    a.h = (a.rawH + f - 1) / f;
    a.source.resize(size_t(a.w) * a.h * bpp);
    for (int y = 0; y < a.h; ++y)
        for (int x = 0; x < a.w; ++x) {
            int sx = std::min(x * f + f / 2, a.rawW - 1), sy = std::min(y * f + f / 2, a.rawH - 1);
            std::copy_n(&a.raw[(size_t(sy) * a.rawW + sx) * bpp], bpp, &a.source[(size_t(y) * a.w + x) * bpp]);
        }
    a.selX = a.selY = -1;
    a.report.clear();
    refresh(a);
}

// Turns an indexed image into true colour, so another palette is matched to what is on screen.
static void freezeColors(App& a) {
    if (!a.keepImageColors || !a.isSc5) return;
    std::vector<uint8_t> rgba;
    rgba.reserve(a.raw.size() * 4);
    for (uint8_t v : a.raw) {
        int idx = a.perm[v];
        msx::RGB c = a.pal[idx];
        rgba.insert(rgba.end(), {c.r, c.g, c.b, uint8_t(idx == a.background ? 0 : 255)});
    }
    a.raw = std::move(rgba);
    a.isSc5 = false;
    applyScale(a);
}

static bool loadPalette(App& a) {
    auto d = readFile(a.palPath);
    a.palHeader = d.size() >= 39 && d[0] == 0xFE;
    if (a.palHeader) d.erase(d.begin(), d.begin() + 7);   // BSAVE header
    if (d.size() < 32) { a.status = "Palette not loaded: need at least 32 bytes."; return false; }
    freezeColors(a);
    a.palData = d;
    a.palBank = 0;
    a.status = "Palette loaded.";
    applyPalette(a);
    return true;
}

// GE5 files carry the palette in the VRAM dump, at address 0x7680 (32 bytes).
static bool loadEmbeddedPalette(App& a, const std::vector<uint8_t>& d) {
    size_t start = d[1] | (d[2] << 8);
    if (start > 0x7680) return false;
    size_t off = 7 + 0x7680 - start;
    if (d.size() < off + 32) return false;
    std::vector<uint8_t> p(d.begin() + off, d.begin() + off + 32);
    if (std::all_of(p.begin(), p.end(), [](uint8_t b) { return b == 0; })) return false;
    a.palData = p;
    a.palBank = 0;
    a.palHeader = false;
    applyPalette(a);
    return true;
}

static bool loadImage(App& a) {
    std::string ext = lowerExt(a.imagePath);
    if (ext == "png") {
        int w, h, n;
        stbi_uc* px = stbi_load(a.imagePath, &w, &h, &n, 4);
        if (!px) { a.status = std::string("PNG not loaded: ") + stbi_failure_reason(); return false; }
        if (w > 8192 || h > 8192) { stbi_image_free(px); a.status = "PNG is too large."; return false; }
        a.source.assign(px, px + size_t(w) * h * 4);
        stbi_image_free(px);
        a.w = w; a.h = h; a.isSc5 = false;
        a.sc5File.clear();
    } else {
        auto d = readFile(a.imagePath);
        if (d.size() < 7 + 128 || d[0] != 0xFE) {
            a.status = "SC5/GE5 not loaded: expected an uncompressed BSAVE file.";
            return false;
        }
        // Full VRAM dumps go past the bitmap (sprite/palette tables), so cap at 212 lines.
        size_t bytes = d.size() - 7;
        a.w = 256;
        a.h = int(bytes >= 0x8000 ? 256 : std::min<size_t>(bytes / 128, 212));
        a.isSc5 = true;
        a.sc5File = d;
        a.source.resize(size_t(a.w) * a.h);
        for (size_t i = 0; i < a.source.size(); ++i) {
            uint8_t b = d[7 + i / 2];
            a.source[i] = (i & 1) ? (b & 15) : (b >> 4);
        }
    }
    a.raw = a.source;
    a.rawW = a.w;
    a.rawH = a.h;
    a.detected = detectScale(a);
    a.scaleChoice = 0;
    a.perm = msx::identity();
    a.optimising = false;
    a.status = "Image loaded. Click a 16x16 tile.";
    applyScale(a);
    if (ext == "ge5") {
        a.status = loadEmbeddedPalette(a, a.sc5File)
                       ? "GE5 loaded with its own palette. Click a 16x16 tile."
                       : "GE5 loaded, but it holds no palette: load a .pl5.";
    }
    return true;
}

// Writes every non-empty tile as assembler data.
static bool writeAsm(App& a, const std::string& path, const std::string& prefix = "tile") {
    std::ofstream f(fsPath(path));
    int tiles = 0;
    auto db = [&](const uint8_t* d, int n) {
        for (int i = 0; i < n; ++i) {
            char b[8];
            std::snprintf(b, sizeof b, "0%02Xh", d[i]);
            f << (i % 16 ? "," : "    db ") << b << (i % 16 == 15 ? "\n" : "");
        }
    };
    for (int ty = 0; ty * 16 < a.h; ++ty)
        for (int tx = 0; tx * 16 < a.w; ++tx) {
            auto r = a.converter.convert(tileAt(a, tx, ty), a.pal, a.maxSprites);
            if (r.sprites.empty()) continue;
            ++tiles;
            for (size_t i = 0; i < r.sprites.size(); ++i) {
                f << prefix << "_" << tx << "_" << ty << "_spr" << i << "_pattern:\n";
                db(r.sprites[i].pattern, 32);
                f << prefix << "_" << tx << "_" << ty << "_spr" << i << "_color:\n";
                db(r.sprites[i].color, 16);
            }
        }
    f.close();
    a.status = f ? "Exported " + std::to_string(tiles) + " tiles to " + path : "Could not write " + path;
    return bool(f);
}

// Applies a new order; transparency and locks travel with their colours.
static void setPerm(App& a, const msx::Perm& next) {
    auto locked = a.locked;
    int bg = a.background, sel = a.selColor;
    for (int i = 0; i < 16; ++i) {
        int from = a.perm[i], to = next[i];
        a.locked[to] = locked[from];
        if (from == bg) a.background = to;
        if (from == sel) a.selColor = to;
    }
    a.perm = next;
    a.report.clear();
    refresh(a);
}

static void swapColors(App& a, int x, int y) {
    if (!a.remapOnSwap) {   // pixel numbers stay, so the image takes the moved colours
        int i = 0, j = 0;
        while (a.perm[i] != x) ++i;
        while (a.perm[j] != y) ++j;
        std::swap(a.basePal[i], a.basePal[j]);
        auto bank = a.palData.begin() + a.palBank * 32;
        std::swap_ranges(bank + i * 2, bank + i * 2 + 2, bank + j * 2);
        a.report.clear();
        refresh(a);
        return;
    }
    msx::Perm next = a.perm;
    for (auto& p : next) p = uint8_t(p == x ? y : p == y ? x : p);
    setPerm(a, next);
}

struct Stats { double error = 0; int wrong = 0, sprites = 0, most = 0; };

// Measures the current palette order with the real converter.
static Stats measure(const App& a) {
    Stats s;
    for (int ty = 0; ty * 16 < a.h; ++ty)
        for (int tx = 0; tx * 16 < a.w; ++tx) {
            msx::Tile in = tileAt(a, tx, ty);
            msx::Result r = a.converter.convert(in, a.pal, a.maxSprites);
            msx::Tile out = msx::render(r.sprites);
            for (int y = 0; y < 16; ++y)
                for (int x = 0; x < 16; ++x)
                    if (in[y][x] != msx::TRANSPARENT)
                        s.error += out[y][x] == msx::TRANSPARENT ? 1e6 : msx::colorDist(a.pal[in[y][x]], a.pal[out[y][x]]);
            s.wrong += r.wrongPixels;
            s.sprites += int(r.sprites.size());
            s.most = std::max(s.most, int(r.sprites.size()));
        }
    return s;
}

static void startOptimise(App& a) {
    std::vector<msx::Tile> tiles;
    for (int ty = 0; ty * 16 < a.h; ++ty)
        for (int tx = 0; tx * 16 < a.w; ++tx) tiles.push_back(tileAt(a, tx, ty));
    auto locked = a.locked;
    locked[0] = locked[a.background] = true;
    a.optimizer.start(a.converter, tiles, a.pal, locked, a.maxSprites);
    a.optimising = true;
}

static void finishOptimise(App& a) {
    a.optimising = false;
    Stats before = measure(a);
    msx::Perm old = a.perm, next;
    for (int i = 0; i < 16; ++i) next[i] = a.optimizer.best()[old[i]];
    a.perm = next;
    refresh(a);
    Stats after = measure(a);
    bool better = after.error < before.error || (after.error == before.error && after.sprites < before.sprites);
    if (!better) { a.perm = old; refresh(a); after = before; }
    char b[256];
    std::snprintf(b, sizeof b, "%s\nSprites: %d -> %d\nMost per tile: %d -> %d\nWrong pixels: %d -> %d",
                  better ? "Palette reordered." : "No better order found.",
                  before.sprites, after.sprites, before.most, after.most, before.wrong, after.wrong);
    a.report = b;
}

static std::vector<uint8_t> bsaveHeader(size_t start, size_t len) {
    size_t end = start + len - 1;
    return {0xFE, uint8_t(start), uint8_t(start >> 8), uint8_t(end), uint8_t(end >> 8), 0, 0};
}

// The loaded palette file with the current bank reordered.
static std::vector<uint8_t> currentPalette(const App& a) {
    std::vector<uint8_t> pal = a.palData;
    if (pal.size() < size_t(a.palBank + 1) * 32) return {};
    for (int i = 0; i < 16; ++i)
        std::copy_n(&a.palData[a.palBank * 32 + i * 2], 2, &pal[a.palBank * 32 + a.perm[i] * 2]);
    return pal;
}

static bool writePalette(const App& a, const std::string& path) {
    std::vector<uint8_t> pal = currentPalette(a);
    if (pal.empty()) return false;
    std::ofstream pf(fsPath(path), std::ios::binary);
    if (a.palHeader) {
        auto h = bsaveHeader(0x7680, pal.size());
        pf.write((const char*)h.data(), h.size());
    }
    pf.write((const char*)pal.data(), pal.size());

    pf.close();
    return bool(pf);
}

static bool fitsSc5(const App& a) { return a.w && a.w <= 256 && a.h <= 256; }

// SC5/GE5 with the current pixel numbers.
static bool writeImage(const App& a, const std::string& path) {
    std::vector<uint8_t> pal = currentPalette(a);
    if (pal.empty() || !fitsSc5(a)) return false;
    std::vector<uint8_t> out = a.sc5File;
    if (!out.empty() && a.factor > 1)
        std::fill(out.begin() + 7, out.begin() + std::min(out.size(), size_t(7 + 212 * 128)),
                  uint8_t(a.background * 0x11));
    if (out.empty()) {
        out = bsaveHeader(0, 212 * 128);
        out.resize(7 + 212 * 128, uint8_t(a.background * 0x11));
    }
    for (int y = 0; y < a.h && 7 + (y + 1) * 128 <= int(out.size()); ++y)
        for (int x = 0; x < a.w; ++x) {
            uint8_t& b = out[7 + y * 128 + x / 2];
            uint8_t v = a.pixels[y * a.w + x];
            b = (x & 1) ? uint8_t((b & 0xF0) | v) : uint8_t((b & 0x0F) | (v << 4));
        }
    // A full VRAM dump also carries the palette table.
    if (!a.sc5File.empty() && out.size() >= 7 + 0x76A0) std::copy_n(&pal[a.palBank * 32], 32, &out[7 + 0x7680]);
    std::ofstream f(fsPath(path), std::ios::binary);
    f.write((const char*)out.data(), out.size());
    f.close();
    return bool(f);
}
