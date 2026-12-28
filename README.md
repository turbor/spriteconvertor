# MSX2 sprite converter

Converts 16x16 tiles of a PNG, SC5 or GE5 image into MSX2 sprite mode 2 data, using OR-colour (CC bit)
sprite combinations.

## Requirements

- CMake 3.16 or newer
- Git (CMake uses it to download the libraries)
- A C++17 compiler
- OpenGL 3.2 or newer
- An internet connection for the first configure

Dear ImGui, GLFW, stb and Native File Dialog Extended are downloaded automatically.

## Linux

**Install the GTK 3 development package and the other dependencies before building.**

Ubuntu or Debian:

```sh
sudo apt install libgtk-3-dev
sudo apt install build-essential cmake git pkg-config libgl-dev xorg-dev libwayland-dev libxkbcommon-dev
```

Fedora:

```sh
sudo dnf install gtk3-devel gcc-c++ cmake git pkgconf-pkg-config mesa-libGL-devel \
    wayland-devel libxkbcommon-devel libXcursor-devel libXi-devel libXinerama-devel libXrandr-devel
```

Build and run:

```sh
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
./build/msx2sprite
```

## Windows

Install [Visual Studio](https://visualstudio.microsoft.com/) with the "Desktop development with C++"
workload, [CMake](https://cmake.org/download/) and [Git](https://git-scm.com/). Then, in a
Developer PowerShell:

```powershell
cmake -B build
cmake --build build --config Release --parallel
.\build\Release\msx2sprite.exe
```

## macOS

```sh
xcode-select --install
brew install cmake
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
./build/msx2sprite
```

## Usage

```sh
msx2sprite [image.png|image.sc5|image.ge5] [palette.pl5]
```

Files can also be opened with **Browse...** or dropped onto the window. Enlarged pixels (2x2, 4x4 and
so on) are detected and scaled down; use **Downscale** to override this. A GE5 image uses its stored
palette. Click a tile to inspect its sprites.

## Troubleshooting

- `gtk+-3.0` not found: install the GTK 3 development package, delete the `build` folder and configure again.
- X11 or Wayland errors while configuring GLFW: install the remaining Linux packages listed above.

## Command line

With three file names, or any `--` option, no window is opened:

```sh
msx2sprite <image> <palette.pl5 | -> <output.asm> [options]
msx2sprite --help
```

`-` uses the palette stored in a GE5 image. The exit code is non-zero on failure.

### Command line only build

This needs just CMake, Git and a C++17 compiler (no OpenGL, GTK or X11 packages):

```sh
cmake -B build-cli -DMSX2_CLI_ONLY=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-cli
```

With Visual Studio, add `--config Release` to the second command.

### Makefile example

Recipe lines must start with a tab.

```make
MSX2SPRITE ?= ./build-cli/msx2sprite
SPRITES := $(patsubst gfx/%.png,out/%.asm,$(wildcard gfx/*.png))

all: $(SPRITES)

out/%.asm: gfx/%.png gfx/game.pl5 | out
	$(MSX2SPRITE) $< gfx/game.pl5 $@ --prefix $* --scale 1

out:
	mkdir -p $@
```

## License

GPL-3.0-or-later, see [LICENSE](LICENSE). Library licenses are in
[THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md).
