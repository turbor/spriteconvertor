// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 David Heremans
//
// This program is free software: you can redistribute it and/or modify it under the terms of the
// GNU General Public License as published by the Free Software Foundation, either version 3 of the
// License, or (at your option) any later version. It is distributed WITHOUT ANY WARRANTY; without
// even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
// See the LICENSE file, or <https://www.gnu.org/licenses/>.

// Command line conversion, for use from Makefiles.
#pragma once
#include <cstdlib>
#include <cstring>
#include "core.h"

static const char* USAGE =
    "Usage: msx2sprite <image> <palette.pl5 | -> <output.asm> [options]\n"
    "  image                png, sc5 or ge5\n"
    "  -                    use the palette stored in a ge5 image\n"
    "  --max-sprites N      sprites per tile, 1-4 (default 4)\n"
    "  --scale N            downscale factor, 1-16 (default: detect)\n"
    "  --transparent N      transparent palette index, 0-15 (default 0)\n"
    "  --palette-bank N     palette number in a multi-palette pl5 (default 0)\n"
    "  --keep-colors        keep a ge5 image's colours when applying the pl5\n"
    "  --prefix NAME        label prefix (default tile)\n"
    "  --optimise           reorder the palette first (needs --save-palette)\n"
    "  --lock A,B,...       palette indices --optimise may not move\n"
    "  --save-palette FILE  write the resulting pl5\n"
    "  --save-image FILE    write the resulting sc5/ge5\n"
    "  --strict             fail if any pixel had to be approximated\n";

static bool wantsCli(int argc, char** argv) {
    for (int i = 1; i < argc; ++i)
        if (!std::strncmp(argv[i], "--", 2)) return true;
    return argc > 3;
}

static int cliError(const std::string& message) {
    std::fprintf(stderr, "msx2sprite: %s\n", message.c_str());
    return 1;
}

static bool parseInt(const std::string& s, int lo, int hi, int& out) {
    char* end = nullptr;
    long v = std::strtol(s.c_str(), &end, 10);
    if (s.empty() || *end || v < lo || v > hi) return false;
    out = int(v);
    return true;
}

static int runCli(int argc, char** argv) {
    static App a;
    std::vector<std::string> files;
    std::string prefix = "tile", savePal, saveImg;
    int scale = 0, bank = 0;
    bool optimise = false, strict = false;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--help") { std::fputs(USAGE, stdout); return 0; }
        if (arg.rfind("--", 0) != 0) { files.push_back(arg); continue; }
        if (arg == "--optimise") { optimise = true; continue; }
        if (arg == "--strict") { strict = true; continue; }
        if (arg == "--keep-colors") { a.keepImageColors = true; continue; }
        if (i + 1 >= argc) return cliError("missing value or unknown option: " + arg);
        std::string value = argv[++i];
        bool ok = true;
        if (arg == "--max-sprites") ok = parseInt(value, 1, 4, a.maxSprites);
        else if (arg == "--scale") ok = parseInt(value, 1, 16, scale);
        else if (arg == "--transparent") ok = parseInt(value, 0, 15, a.background);
        else if (arg == "--palette-bank") ok = parseInt(value, 0, 255, bank);
        else if (arg == "--prefix") prefix = value;
        else if (arg == "--save-palette") savePal = value;
        else if (arg == "--save-image") saveImg = value;
        else if (arg == "--lock") {
            for (size_t p = 0; ok && p <= value.size();) {
                size_t q = std::min(value.find(',', p), value.size());
                int n = 0;
                ok = parseInt(value.substr(p, q - p), 0, 15, n);
                if (ok) a.locked[n] = true;
                p = q + 1;
            }
        } else return cliError("unknown option: " + arg);
        if (!ok) return cliError("invalid value for " + arg + ": " + value);
    }
    if (files.size() != 3) { std::fputs(USAGE, stderr); return 1; }
    if (optimise && savePal.empty())
        return cliError("--optimise changes the colour numbers, so --save-palette is required");

    std::snprintf(a.imagePath, sizeof a.imagePath, "%s", files[0].c_str());
    if (!loadImage(a)) return cliError(files[0] + ": " + a.status);
    if (scale) { a.scaleChoice = scale; applyScale(a); }

    if (files[1] != "-") {
        std::snprintf(a.palPath, sizeof a.palPath, "%s", files[1].c_str());
        if (!loadPalette(a)) return cliError(files[1] + ": " + a.status);
    } else if (a.palData.empty()) {
        return cliError("the image holds no palette, give a .pl5 file");
    }
    if (bank) {
        if (size_t(bank + 1) * 32 > a.palData.size()) return cliError("palette bank out of range");
        freezeColors(a);
        a.palBank = bank;
        applyPalette(a);
    }

    if (optimise) {
        startOptimise(a);
        while (!a.optimizer.step(1000)) {}
        finishOptimise(a);
        std::puts(a.report.c_str());
    }

    Stats stats = measure(a);
    if (strict && stats.wrong)
        return cliError(std::to_string(stats.wrong) + " pixels cannot be shown exactly");
    if (!writeAsm(a, files[2], prefix)) return cliError(a.status);
    if (!savePal.empty() && !writePalette(a, savePal)) return cliError("could not write " + savePal);
    if (!saveImg.empty() && !writeImage(a, saveImg)) return cliError("could not write " + saveImg);
    std::printf("%s (%d sprites, %d wrong pixels)\n", a.status.c_str(), stats.sprites, stats.wrong);
    return 0;
}
