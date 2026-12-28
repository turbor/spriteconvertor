// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 David Heremans
//
// This program is free software: you can redistribute it and/or modify it under the terms of the
// GNU General Public License as published by the Free Software Foundation, either version 3 of the
// License, or (at your option) any later version. It is distributed WITHOUT ANY WARRANTY; without
// even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
// See the LICENSE file, or <https://www.gnu.org/licenses/>.

// MSX2 tile -> mode 2 sprite converter. GUI; see cli.h for command line use.
#include <GLFW/glfw3.h>
#include <filesystem>
#include <string>
#include <nfd.h>
#include "imgui.h"
#include "imgui_impl_glfw.h"
#include "imgui_impl_opengl3.h"
#include "cli.h"

// Folder to start a dialog in: the given folder, or the one holding the given file.
static std::string startFolder(const char* text) {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (!text || !*text) return "";
    fs::path p = fs::absolute(fs::u8path(text), ec);
    if (ec) return "";
    if (!fs::is_directory(p, ec)) p = p.parent_path();   // also works for a mistyped file name
    if (!fs::is_directory(p, ec)) return "";
    return p.make_preferred().u8string();                // Windows needs backslashes
}

// Native open/save dialog. Returns an empty string when cancelled.
static std::string fileDialog(App& a, bool save, const char* name, const char* spec,
                              const char* defaultName = nullptr, const char* startAt = nullptr) {
    std::string folder = startFolder(startAt);
    const nfdu8char_t* dir = folder.empty() ? nullptr : folder.c_str();
    nfdu8filteritem_t filter{name, spec};
    nfdu8char_t* out = nullptr;
    nfdresult_t r = save ? NFD_SaveDialogU8(&out, &filter, 1, dir, defaultName)
                         : NFD_OpenDialogU8(&out, &filter, 1, dir);
    if (r == NFD_ERROR) a.status = std::string("File dialog failed: ") + NFD_GetError();
    if (r != NFD_OKAY) return "";
    std::string path = out;
    NFD_FreePathU8(out);
    return path;
}

static void uploadTexture(GLuint& tex, int w, int h, const std::vector<uint8_t>& rgba) {
    if (!tex) glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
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

static void exportAsm(App& a) {
    std::string path = fileDialog(a, true, "Assembler source", "asm", "sprites.asm");
    if (!path.empty()) writeAsm(a, path);
}

// Asks for both names before writing anything.
static void saveOptimised(App& a) {
    bool ge5 = lowerExt(a.imagePath) == "ge5";
    std::string imgOut;
    if (fitsSc5(a)) {
        imgOut = fileDialog(a, true, "MSX screen 5 image", ge5 ? "ge5" : "sc5",
                            ge5 ? "optimised.ge5" : "optimised.sc5");
        if (imgOut.empty()) return;
    }
    std::string palOut = fileDialog(a, true, "Palette", "pl5", "optimised.pl5");
    if (palOut.empty()) return;
    bool ok = writePalette(a, palOut) && (imgOut.empty() || writeImage(a, imgOut));
    a.status = !ok ? "Could not save the files."
               : imgOut.empty() ? "Saved the palette only (no image that fits SC5)." : "Saved the palette and image.";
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
            if (a.solidBackground)
                empty = ImGui::ColorConvertFloat4ToU32({a.backColor[0], a.backColor[1], a.backColor[2], 1});
            dl->AddRectFilled(p, q, c == msx::TRANSPARENT ? empty : col(a.pal[c]));
        }
    ImGui::Dummy(ImVec2(16 * cell, 16 * cell));
}

// Converts every tile and draws what the sprites would display.
static void buildSpriteImage(App& a) {
    std::vector<uint8_t> rgba(size_t(a.w) * a.h * 4, 0);
    a.spriteWrong = a.spriteCount = 0;
    for (int ty = 0; ty * 16 < a.h; ++ty)
        for (int tx = 0; tx * 16 < a.w; ++tx) {
            msx::Result r = a.converter.convert(tileAt(a, tx, ty), a.pal, a.maxSprites);
            msx::Tile out = msx::render(r.sprites);
            a.spriteWrong += r.wrongPixels;
            a.spriteCount += int(r.sprites.size());
            for (int y = 0; y < 16 && ty * 16 + y < a.h; ++y)
                for (int x = 0; x < 16 && tx * 16 + x < a.w; ++x) {
                    size_t i = size_t(ty * 16 + y) * a.w + tx * 16 + x;
                    int c = out[y][x];
                    if (c == msx::TRANSPARENT) {   // background shows through
                        if (!a.isSc5 && a.source[i * 4 + 3] < 128) continue;
                        c = a.background;
                    }
                    msx::RGB v = a.pal[c];
                    rgba[i * 4] = v.r; rgba[i * 4 + 1] = v.g; rgba[i * 4 + 2] = v.b; rgba[i * 4 + 3] = 255;
                }
        }
    uploadTexture(a.spriteTexture, a.w, a.h, rgba);
    a.spritesDirty = false;
}

static void imagePanel(App& a) {
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 300);
    ImGui::InputText("Image (.png/.sc5/.ge5)", a.imagePath, sizeof a.imagePath);
    ImGui::SameLine();
    bool browse_img = false;
    if (ImGui::Button("Load##img")) {
        if (a.imagePath[0]) loadImage(a);
        else browse_img = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Browse...##img") || browse_img) {
        std::string p = fileDialog(a, false, "Images", "png,sc5,ge5", nullptr, a.imagePath);
        if (!p.empty()) { std::snprintf(a.imagePath, sizeof a.imagePath, "%s", p.c_str()); loadImage(a); }
    }
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 300);
    ImGui::InputText("Palette (.pl5)", a.palPath, sizeof a.palPath);
    ImGui::SameLine();
    bool browse_pal = false;
    if (ImGui::Button("Load##pal")) {
        if (a.palPath[0]) loadPalette(a);
        else browse_pal = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Browse...##pal") || browse_pal) {
        std::string p = fileDialog(a, false, "Palette", "pl5", nullptr,
                                   a.palPath[0] ? a.palPath : a.imagePath);
        if (!p.empty()) { std::snprintf(a.palPath, sizeof a.palPath, "%s", p.c_str()); loadPalette(a); }
    }
    ImGui::SetNextItemWidth(150);
    ImGui::SliderFloat("Zoom", &a.zoom, 1.0f, 8.0f, "%.0fx");
    ImGui::SameLine();
    if (ImGui::Checkbox("Show in MSX palette", &a.showConverted)) refresh(a);
    ImGui::SameLine();
    ImGui::Checkbox("Show sprite result", &a.showSprites);
    if (a.showSprites && a.w) {
        if (a.spritesDirty) buildSpriteImage(a);
        ImGui::Text("%d sprites, %d wrong pixels", a.spriteCount, a.spriteWrong);
    }
    const char* scales[] = {"Auto", "1x", "2x", "3x", "4x", "8x"};
    const int values[] = {0, 1, 2, 3, 4, 8};
    int current = 0;
    while (values[current] != a.scaleChoice) ++current;
    ImGui::SetNextItemWidth(100);
    if (ImGui::Combo("Downscale", &current, scales, 6)) {
        a.scaleChoice = values[current];
        if (a.rawW) applyScale(a);
    }
    if (a.rawW) {
        ImGui::SameLine();
        ImGui::Text("detected %dx: %dx%d -> %dx%d", a.detected, a.rawW, a.rawH, a.w, a.h);
    }
    ImGui::TextUnformatted(a.status.c_str());

    ImGui::BeginChild("canvas", ImVec2(0, 0), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
    if (a.w) {
        if (a.textureDirty) { uploadTexture(a.texture, a.w, a.h, a.rgba); a.textureDirty = false; }
        float z = float(int(a.zoom + 0.5f));
        ImVec2 o = ImGui::GetCursorScreenPos();
        ImGui::Image((ImTextureID)(intptr_t)(a.showSprites ? a.spriteTexture : a.texture), ImVec2(a.w * z, a.h * z));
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
    ImGui::Checkbox("Swap also renumbers image pixels", &a.remapOnSwap);
    ImGui::Checkbox("Keep image colours on palette load", &a.keepImageColors);
    colorSliders(a);
    int banks = int(a.palData.size() / 32);
    if (banks > 1) {
        ImGui::SetNextItemWidth(150);
        if (ImGui::SliderInt("Palette no.", &a.palBank, 0, banks - 1)) { freezeColors(a); applyPalette(a); }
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

    ImGui::Checkbox("Solid background", &a.solidBackground);
    ImGui::SameLine();
    ImGui::BeginDisabled(!a.solidBackground);
    ImGui::SetNextItemWidth(140);
    ImGui::ColorEdit3("##background", a.backColor, ImGuiColorEditFlags_DisplayHex);
    ImGui::EndDisabled();
}

int main(int argc, char** argv) {
    if (wantsCli(argc, argv)) return runCli(argc, argv);   // no window needed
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
        float topHeight = ImGui::GetContentRegionAvail().y - 285;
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
