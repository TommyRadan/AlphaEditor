# SPDX-License-Identifier: MIT
# Copyright (c) 2015-2026 Tomislav Radanovic

# AlphaPlayer, the prebuilt player the editor ships beside itself: a game
# with no native code, built in Release, which runs any scripted game (scene
# files and Lua scripts) whose cooked content it is copied next to. The
# editor's Build window copies its installed folder (the executable and the
# files it loads) into a scripted game's output folder, beside the content
# and project.json alpha_cook writes there (see editor/build_plan.hpp).
#
# A project of its own, which AlphaEditor's build configures in Release as
# an external project of the same engine sources (ALPHAEDITOR_BUILD_PLAYER,
# the root CMakeLists.txt): the editor itself is a tools build, the player
# what a game ships. ALPHAENGINE_DIR names the engine's source tree.
cmake_minimum_required(VERSION 3.25)

if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin" AND NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "13.3" CACHE STRING "The oldest macOS the build runs on")
endif()

project(AlphaPlayer C CXX)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()

# What ships links with link-time optimisation, as the engine's own
# top-level Release build does.
set(ALPHAENGINE_LTO ON CACHE BOOL "Link-time optimisation of the first-party targets in Release")

set(ALPHAENGINE_DIR "${PROJECT_SOURCE_DIR}/../alpha" CACHE PATH "The engine's source tree")
add_subdirectory("${ALPHAENGINE_DIR}" alpha)

# The player runs the project.json beside it, which the game's cook writes;
# alpha_package_game() needs a project to package, so the player is
# packaged with a placeholder of empty content, whose files the Build
# window leaves out when it copies the player.
alpha_add_game(AlphaPlayer
    PROJECT placeholder/project.json
    CONTENT placeholder/content)
alpha_target_settings(AlphaPlayer)
alpha_package_game(AlphaPlayer)
