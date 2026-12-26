// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 David Heremans
//
// This program is free software: you can redistribute it and/or modify it under the terms of the
// GNU General Public License as published by the Free Software Foundation, either version 3 of the
// License, or (at your option) any later version. It is distributed WITHOUT ANY WARRANTY; without
// even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
// See the LICENSE file, or <https://www.gnu.org/licenses/>.

// MSX2 tile -> mode 2 sprite converter. Usage: msx2sprite [image.png|image.sc5] [palette.pl5]
#include <GLFW/glfw3.h>
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <filesystem>
#include <string>
#include <nfd.h>
#include "imgui.h"
#include "imgui_impl_glfw.h"
#include "imgui_impl_opengl3.h"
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

    GLuint texture = 0;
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
};

// Native open/save dialog. Returns an empty string when cancelled.
static std::string fileDialog(App& a, bool save, const char* name, const char* spec,
                              const char* defaultName = nullptr) {
    nfdu8filteritem_t filter{name, spec};
    nfdu8char_t* out = nullptr;
    nfdresult_t r = save ? NFD_SaveDialogU8(&out, &filter, 1, nullptr, defaultName)
                         : NFD_OpenDialogU8(&out, &filter, 1, nullptr);
    if (r == NFD_ERROR) a.status = std::string("File dialog failed: ") + NFD_GetError();
    if (r != NFD_OKAY) return "";
    std::string path = out;
    NFD_FreePathU8(out);
    return path;
}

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
    std::vector<uint8_t> rgba(size_t(a.w) * a.h * 4, 0);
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
    if (!a.texture) glGenTextures(1, &a.texture);
    glBindTexture(GL_TEXTURE_2D, a.texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, a.w, a.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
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

static void loadPalette(App& a) {
    auto d = readFile(a.palPath);
    a.palHeader = d.size() >= 39 && d[0] == 0xFE;
    if (a.palHeader) d.erase(d.begin(), d.begin() + 7);   // BSAVE header
    if (d.size() < 32) { a.status = "Palette not loaded: need at least 32 bytes."; return; }
    a.palData = d;
    a.palBank = 0;
    a.status = "Palette loaded.";
    applyPalette(a);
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

static void loadImage(App& a) {
    std::string ext = lowerExt(a.imagePath);
    if (ext == "png") {
        int w, h, n;
        stbi_uc* px = stbi_load(a.imagePath, &w, &h, &n, 4);
        if (!px) { a.status = std::string("PNG not loaded: ") + stbi_failure_reason(); return; }
        GLint maxTex = 0;
        glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxTex);
        if (w > maxTex || h > maxTex) { stbi_image_free(px); a.status = "PNG is too large."; return; }
        a.source.assign(px, px + size_t(w) * h * 4);
        stbi_image_free(px);
        a.w = w; a.h = h; a.isSc5 = false;
        a.sc5File.clear();
    } else {
        auto d = readFile(a.imagePath);
        if (d.size() < 7 + 128 || d[0] != 0xFE) {
            a.status = "SC5/GE5 not loaded: expected an uncompressed BSAVE file.";
            return;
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
    a.selX = a.selY = -1;
    a.perm = msx::identity();
    a.optimising = false;
    a.report.clear();
    a.status = "Image loaded. Click a 16x16 tile.";
    refresh(a);
    if (ext == "ge5") {
        a.status = loadEmbeddedPalette(a, a.sc5File)
                       ? "GE5 loaded with its own palette. Click a 16x16 tile."
                       : "GE5 loaded, but it holds no palette: load a .pl5.";
    }
}

// Writes every non-empty tile as assembler data.
static void exportAsm(App& a) {
    std::string path = fileDialog(a, true, "Assembler source", "asm", "sprites.asm");
    if (path.empty()) return;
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
                f << "tile_" << tx << "_" << ty << "_spr" << i << "_pattern:\n";
                db(r.sprites[i].pattern, 32);
                f << "tile_" << tx << "_" << ty << "_spr" << i << "_color:\n";
                db(r.sprites[i].color, 16);
            }
        }
    a.status = f ? "Exported " + std::to_string(tiles) + " tiles to " + path : "Could not write " + path;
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
    msx::Perm next = a.perm;
    for (auto& p : next) p = uint8_t(p == x ? y : p == y ? x : p);
    setPerm(a, next);
}

// MSX2 channels are 3 bits, so the sliders run from 0 to 7.
static void colorSliders(App& a) {
    int i = 0;
    while (a.perm[i] != a.selColor) ++i;   // entry in the loaded order
    uint8_t* d = &a.palData[a.palBank * 32 + i * 2];
    int v[3] = {(d[0] >> 4) & 7, d[1] & 7, d[0] & 7};
    ImGui::Text("Colour %d", a.selColor);
    bool changed = false;
    const char* names[3] = {"R", "G", "B"};
    for (int c = 0; c < 3; ++c) {
        ImGui::SetNextItemWidth(250);
        changed |= ImGui::SliderInt(names[c], &v[c], 0, 7, "%d", ImGuiSliderFlags_AlwaysClamp);
    }
    if (!changed) return;
    d[0] = uint8_t((v[0] << 4) | v[2]);
    d[1] = uint8_t(v[1]);
    auto scale = [](int n) { return uint8_t(n * 255 / 7); };
    a.basePal[i] = {scale(v[0]), scale(v[1]), scale(v[2])};
    a.report.clear();
    refresh(a);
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

// optimised.pl5 keeps the original layout; optimised.sc5 holds the remapped pixels.
static void saveOptimised(App& a) {
    std::vector<uint8_t> pal = a.palData;
    if (pal.size() < size_t(a.palBank + 1) * 32) { a.status = "Load a palette first."; return; }
    for (int i = 0; i < 16; ++i)
        std::copy_n(&a.palData[a.palBank * 32 + i * 2], 2, &pal[a.palBank * 32 + a.perm[i] * 2]);
    bool fits = a.w && a.w <= 256 && a.h <= 256;
    bool ge5 = lowerExt(a.imagePath) == "ge5";
    std::string imgOut;
    if (fits) {
        imgOut = fileDialog(a, true, "MSX screen 5 image", ge5 ? "ge5" : "sc5",
                            ge5 ? "optimised.ge5" : "optimised.sc5");
        if (imgOut.empty()) return;
    }
    std::string palOut = fileDialog(a, true, "Palette", "pl5", "optimised.pl5");
    if (palOut.empty()) return;
    auto header = [](size_t start, size_t len) {
        size_t end = start + len - 1;
        return std::vector<uint8_t>{0xFE, uint8_t(start), uint8_t(start >> 8),
                                    uint8_t(end), uint8_t(end >> 8), 0, 0};
    };
    std::ofstream pf(fsPath(palOut), std::ios::binary);
    if (a.palHeader) {
        auto h = header(0x7680, pal.size());
        pf.write((const char*)h.data(), h.size());
    }
    pf.write((const char*)pal.data(), pal.size());

    if (!fits) { a.status = pf ? "Saved the palette only (no image that fits SC5)." : "Could not save the palette."; return; }
    std::vector<uint8_t> out = a.sc5File;
    if (!a.isSc5) {
        out = header(0, 212 * 128);
        out.resize(7 + 212 * 128, uint8_t(a.background * 0x11));
    }
    for (int y = 0; y < a.h && 7 + (y + 1) * 128 <= int(out.size()); ++y)
        for (int x = 0; x < a.w; ++x) {
            uint8_t& b = out[7 + y * 128 + x / 2];
            uint8_t v = a.pixels[y * a.w + x];
            b = (x & 1) ? uint8_t((b & 0xF0) | v) : uint8_t((b & 0x0F) | (v << 4));
        }
    // A full VRAM dump also carries the palette table.
    if (a.isSc5 && out.size() >= 7 + 0x76A0) std::copy_n(&pal[a.palBank * 32], 32, &out[7 + 0x7680]);
    std::ofstream f(fsPath(imgOut), std::ios::binary);
    f.write((const char*)out.data(), out.size());
    a.status = f && pf ? std::string("Saved the palette and image.") : std::string("Could not save the files.");
}

static ImU32 col(msx::RGB c) { return IM_COL32(c.r, c.g, c.b, 255); }

// Draws a 16x16 grid; colorOf returns a palette index or TRANSPARENT.
template <class F>
static void drawGrid(const App& a, float cell, F colorOf) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 o = ImGui::GetCursorScreenPos();
    for (int y = 0; y < 16; ++y)
        for (int x = 0; x < 16; ++x) {
            ImVec2 p(o.x + x * cell, o.y + y * cell), q(p.x + cell, p.y + cell);
            int c = colorOf(x, y);
            ImU32 empty = (x + y) & 1 ? IM_COL32(55, 55, 55, 255) : IM_COL32(75, 75, 75, 255);
            dl->AddRectFilled(p, q, c == msx::TRANSPARENT ? empty : col(a.pal[c]));
        }
    ImGui::Dummy(ImVec2(16 * cell, 16 * cell));
}

static void imagePanel(App& a) {
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 300);
    ImGui::InputText("Image (.png/.sc5/.ge5)", a.imagePath, sizeof a.imagePath);
    ImGui::SameLine();
    if (ImGui::Button("Load##img")) loadImage(a);
    ImGui::SameLine();
    if (ImGui::Button("Browse...##img")) {
        std::string p = fileDialog(a, false, "Images", "png,sc5,ge5");
        if (!p.empty()) { std::snprintf(a.imagePath, sizeof a.imagePath, "%s", p.c_str()); loadImage(a); }
    }
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 300);
    ImGui::InputText("Palette (.pl5)", a.palPath, sizeof a.palPath);
    ImGui::SameLine();
    if (ImGui::Button("Load##pal")) loadPalette(a);
    ImGui::SameLine();
    if (ImGui::Button("Browse...##pal")) {
        std::string p = fileDialog(a, false, "Palette", "pl5");
        if (!p.empty()) { std::snprintf(a.palPath, sizeof a.palPath, "%s", p.c_str()); loadPalette(a); }
    }
    ImGui::SetNextItemWidth(150);
    ImGui::SliderFloat("Zoom", &a.zoom, 1.0f, 8.0f, "%.0fx");
    ImGui::SameLine();
    if (ImGui::Checkbox("Show in MSX palette", &a.showConverted)) refresh(a);
    ImGui::TextUnformatted(a.status.c_str());

    ImGui::BeginChild("canvas", ImVec2(0, 0), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
    if (a.w) {
        float z = float(int(a.zoom + 0.5f));
        ImVec2 o = ImGui::GetCursorScreenPos();
        ImGui::Image((ImTextureID)(intptr_t)a.texture, ImVec2(a.w * z, a.h * z));
        if (ImGui::IsItemClicked()) {
            ImVec2 m = ImGui::GetMousePos();
            a.selX = int((m.x - o.x) / (16 * z));
            a.selY = int((m.y - o.y) / (16 * z));
            a.result = a.converter.convert(tileAt(a, a.selX, a.selY), a.pal, a.maxSprites);
        }
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImU32 grid = IM_COL32(255, 255, 255, 50);
        for (int x = 0; x <= a.w; x += 16) dl->AddLine({o.x + x * z, o.y}, {o.x + x * z, o.y + a.h * z}, grid);
        for (int y = 0; y <= a.h; y += 16) dl->AddLine({o.x, o.y + y * z}, {o.x + a.w * z, o.y + y * z}, grid);
        if (a.selX >= 0) {
            ImVec2 p(o.x + a.selX * 16 * z, o.y + a.selY * 16 * z);
            dl->AddRect(p, {p.x + 16 * z, p.y + 16 * z}, IM_COL32(255, 220, 0, 255), 0, 0, 2);
        }
    }
    ImGui::EndChild();
}

static void palettePanel(App& a) {
    ImGui::TextUnformatted("Palette \nClick: edit. Drag: swap. Right-click: transparent.\nCtrl-click: lock.");
    int from = -1, to = -1;
    for (int i = 0; i < 16; ++i) {
        msx::RGB c = a.pal[i];
        ImGui::PushID(i);
        ImVec4 rgba(c.r / 255.f, c.g / 255.f, c.b / 255.f, 1);
        if (ImGui::ColorButton("##c", rgba, ImGuiColorEditFlags_NoAlpha | ImGuiColorEditFlags_NoDragDrop,
                               ImVec2(36, 36)) && !ImGui::GetIO().KeyCtrl)
            a.selColor = i;
        if (ImGui::BeginDragDropSource()) {
            ImGui::SetDragDropPayload("PAL_INDEX", &i, sizeof i);
            ImGui::Text("Swap colour %d", i);
            ImGui::EndDragDropSource();
        }
        if (ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("PAL_INDEX")) {
                from = *static_cast<const int*>(p->Data);
                to = i;
            }
            ImGui::EndDragDropTarget();
        }
        if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) { a.background = i; refresh(a); }
        if (ImGui::IsItemClicked() && ImGui::GetIO().KeyCtrl) a.locked[i] = !a.locked[i];
        ImVec2 p = ImGui::GetItemRectMin();
        if (a.locked[i]) ImGui::GetWindowDrawList()->AddText({p.x + 24, p.y + 20}, IM_COL32(255, 0, 255, 255), "L");
        char label[4];
        std::snprintf(label, sizeof label, "%d", i);
        bool dark = c.r * 3 + c.g * 6 + c.b < 1200;
        ImGui::GetWindowDrawList()->AddText({p.x + 3, p.y + 2}, dark ? IM_COL32_WHITE : IM_COL32_BLACK, label);
        if (i == a.background)
            ImGui::GetWindowDrawList()->AddRect(p, ImGui::GetItemRectMax(), IM_COL32(255, 0, 255, 255), 0, 0, 3);
        if (i == a.selColor)
            ImGui::GetWindowDrawList()->AddRect({p.x - 2, p.y - 2}, {p.x + 38, p.y + 38}, IM_COL32_WHITE);
        ImGui::PopID();
        if (i % 8 != 7) ImGui::SameLine();
    }
    if (from >= 0 && from != to) swapColors(a, from, to);
    colorSliders(a);
    int banks = int(a.palData.size() / 32);
    if (banks > 1) {
        ImGui::SetNextItemWidth(150);
        if (ImGui::SliderInt("Palette no.", &a.palBank, 0, banks - 1)) applyPalette(a);
    }
    ImGui::Spacing();
    ImGui::SetNextItemWidth(150);
    if (ImGui::SliderInt("Max sprites/tile", &a.maxSprites, 1, 4)) refresh(a);
    if (ImGui::Button("Export all tiles (sprites.asm)") && a.w) exportAsm(a);
    ImGui::Separator();
    if (ImGui::Button("Optimise palette") && a.w) startOptimise(a);
    if (a.optimising) ImGui::ProgressBar(a.optimizer.progress(), ImVec2(250, 0));
    if (ImGui::Button("Original order")) setPerm(a, msx::identity());
    if (ImGui::Button("Save palette + SC5")) saveOptimised(a);
    ImGui::TextUnformatted(a.report.c_str());
}

static void spritePanel(App& a) {
    if (a.selX < 0) { ImGui::TextUnformatted("Click a tile in the image to see its sprites."); return; }
    ImGui::Text("Tile %d,%d: %d sprite(s), %d pixel(s) approximated", a.selX, a.selY,
                int(a.result.sprites.size()), a.result.wrongPixels);
    const float cell = 10;
    for (size_t i = 0; i < a.result.sprites.size(); ++i) {
        const msx::Sprite& s = a.result.sprites[i];
        ImGui::BeginGroup();
        ImGui::Text("Sprite %d", int(i));
        drawGrid(a, cell, [&](int x, int y) {
            return msx::spriteBit(s, x, y) ? (s.color[y] & 15) : msx::TRANSPARENT;
        });
        ImGui::EndGroup();
        ImGui::SameLine(0, 4);
        ImGui::BeginGroup();   // per-line colour table, '+' marks CC (OR) lines
        ImGui::TextUnformatted("col");
        ImVec2 o = ImGui::GetCursorScreenPos();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        for (int y = 0; y < 16; ++y) {
            int c = s.color[y] & 15;
            if (!c) continue;
            ImVec2 p(o.x, o.y + y * cell);
            dl->AddRectFilled(p, {p.x + cell, p.y + cell - 1}, col(a.pal[c]));
            char t[8];
            std::snprintf(t, sizeof t, "%d%s", c, s.color[y] & msx::CC ? "+" : "");
            dl->AddText(ImGui::GetFont(), cell + 1, {p.x + cell + 3, p.y - 1}, IM_COL32_WHITE, t);
        }
        ImGui::Dummy(ImVec2(cell + 28, 16 * cell));
        ImGui::EndGroup();
        ImGui::SameLine(0, 16);
    }
    msx::Tile out = msx::render(a.result.sprites);
    ImGui::BeginGroup();
    ImGui::TextUnformatted("Result");
    drawGrid(a, cell, [&](int x, int y) { return int(out[y][x]); });
    ImGui::EndGroup();
    msx::Tile in = tileAt(a, a.selX, a.selY);
    ImGui::SameLine(0, 16);
    ImGui::BeginGroup();
    ImGui::TextUnformatted("Source tile");
    drawGrid(a, cell, [&](int x, int y) { return int(in[y][x]); });
    ImGui::EndGroup();
}

int main(int argc, char** argv) {
    if (!glfwInit()) return 1;
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 2);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GL_TRUE);
    GLFWwindow* win = glfwCreateWindow(1280, 900, "MSX2 sprite converter", nullptr, nullptr);
    if (!win) return 1;
    glfwMakeContextCurrent(win);
    glfwSwapInterval(1);

    if (NFD_Init() != NFD_OKAY) std::fprintf(stderr, "File dialogs unavailable: %s\n", NFD_GetError());
    static App app;
    glfwSetWindowUserPointer(win, &app);
    glfwSetDropCallback(win, [](GLFWwindow* w, int n, const char** paths) {
        App& a = *static_cast<App*>(glfwGetWindowUserPointer(w));
        for (int i = 0; i < n; ++i) {
            bool isPal = lowerExt(paths[i]) == "pl5";
            std::snprintf(isPal ? a.palPath : a.imagePath, sizeof a.palPath, "%s", paths[i]);
            isPal ? loadPalette(a) : loadImage(a);
        }
    });

    ImGui::CreateContext();
    ImGui_ImplGlfw_InitForOpenGL(win, true);
    ImGui_ImplOpenGL3_Init("#version 150");

    // Grey ramp until a .pl5 is loaded.
    for (int i = 0; i < 16; ++i) {
        app.palData.push_back(uint8_t((i / 2) * 0x11));
        app.palData.push_back(uint8_t(i / 2));
    }
    applyPalette(app);
    if (argc > 2) { std::snprintf(app.palPath, sizeof app.palPath, "%s", argv[2]); loadPalette(app); }
    if (argc > 1) { std::snprintf(app.imagePath, sizeof app.imagePath, "%s", argv[1]); loadImage(app); }

    while (!glfwWindowShouldClose(win)) {
        glfwPollEvents();
        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();

        ImGui::SetNextWindowPos({0, 0});
        ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
        ImGui::Begin("main", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove);
        float topHeight = ImGui::GetContentRegionAvail().y - 250;
        float imageWidth = ImGui::GetContentRegionAvail().x - 390;
        if (app.optimising) {   // a slice of about 30 ms per frame keeps the window responsive
            double until = glfwGetTime() + 0.03;
            bool done = false;
            while (!done && glfwGetTime() < until) done = app.optimizer.step(20);
            if (done) finishOptimise(app);
        }
        bool busy = app.optimising;
        ImGui::BeginDisabled(busy);
        ImGui::BeginChild("image", {imageWidth, topHeight});
        imagePanel(app);
        ImGui::EndChild();
        ImGui::SameLine();
        ImGui::BeginChild("palette", {0, topHeight});
        palettePanel(app);
        ImGui::EndChild();
        ImGui::EndDisabled();
        ImGui::BeginChild("sprites", {0, 0}, ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
        spritePanel(app);
        ImGui::EndChild();
        ImGui::End();

        ImGui::Render();
        int fw, fh;
        glfwGetFramebufferSize(win, &fw, &fh);
        glViewport(0, 0, fw, fh);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        glfwSwapBuffers(win);
    }
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    NFD_Quit();
    glfwTerminate();
}
