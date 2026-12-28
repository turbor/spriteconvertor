# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 David Heremans
#
# This program is free software: you can redistribute it and/or modify it under the terms of the
# GNU General Public License as published by the Free Software Foundation, either version 3 of the
# License, or (at your option) any later version. It is distributed WITHOUT ANY WARRANTY; without
# even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
# See the LICENSE file, or <https://www.gnu.org/licenses/>.

cmake_minimum_required(VERSION 3.16)
project(msx2sprite C CXX)
set(CMAKE_CXX_STANDARD 17)
include(FetchContent)

option(MSX2_CLI_ONLY "Build only the command line tool" OFF)

FetchContent_Declare(stb GIT_REPOSITORY https://github.com/nothings/stb.git GIT_TAG master)
FetchContent_MakeAvailable(stb)

if(MSX2_CLI_ONLY)
    add_executable(msx2sprite cli_main.cpp)
    target_include_directories(msx2sprite PRIVATE ${stb_SOURCE_DIR})
    return()
endif()

set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
FetchContent_Declare(glfw GIT_REPOSITORY https://github.com/glfw/glfw.git GIT_TAG 3.4)
FetchContent_Declare(imgui GIT_REPOSITORY https://github.com/ocornut/imgui.git GIT_TAG v1.91.5)
FetchContent_Declare(nfd GIT_REPOSITORY https://github.com/btzy/nativefiledialog-extended.git GIT_TAG v1.2.1)
FetchContent_MakeAvailable(glfw imgui nfd)
find_package(OpenGL REQUIRED)

# Windows: make dialogs open in the requested folder instead of the last used one.
set(nfd_win ${nfd_SOURCE_DIR}/src/nfd_win.cpp)
file(READ ${nfd_win} nfd_code)
string(REPLACE "SetDefaultFolder(folder)" "SetFolder(folder /* altered by msx2sprite */)" nfd_new "${nfd_code}")
if(NOT nfd_new STREQUAL nfd_code)
    file(WRITE ${nfd_win} "${nfd_new}")
endif()

add_executable(msx2sprite main.cpp
    ${imgui_SOURCE_DIR}/imgui.cpp ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_glfw.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp)
target_include_directories(msx2sprite PRIVATE ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends ${stb_SOURCE_DIR})
target_link_libraries(msx2sprite PRIVATE glfw OpenGL::GL nfd)
