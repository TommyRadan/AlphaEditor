# SPDX-License-Identifier: MIT
# Copyright (c) 2015-2026 Tomislav Radanovic

# AlphaEditor, the editor for AlphaEngine games, built on the engine as a
# separate project: the engine is the git submodule alpha/, added with
# add_subdirectory() as a game adds it, and the editor is a tool built
# against the engine's tools contract (AlphaEngine::tools, the tools API:
# the public API and every engine header; AlphaEngine::imgui) that plugs
# into the engine's extension points for tools (alpha/runtime/tool.hpp).
# CMake 3.25 is the oldest the engine builds
# with, and so the oldest this project builds with.
cmake_minimum_required(VERSION 3.25)

# The oldest macOS the engine runs on, which a top-level project sets
# before its project() call (see the engine's root CMakeLists.txt).
if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin" AND NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "13.3" CACHE STRING "The oldest macOS the build runs on")
endif()

project(AlphaEditor C CXX)

# ImGui's Metal backend, which the editor's overlay draws through on
# Apple platforms, is Objective-C++, and the editor's executables link
# it.
if(APPLE)
    enable_language(OBJCXX)
endif()

# The editor is a tool, which only a tools build has (Debug and
# Development; see the engine's root CMakeLists.txt): Debug is the default
# build type, and a multi-config generator lists Development among its
# configurations, as the engine's own top-level build does.
get_property(alpha_editor_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(NOT alpha_editor_multi_config AND NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Debug)
endif()
set(ALPHAENGINE_DEVELOPMENT_CONFIGURATION ON CACHE BOOL
    "Add the Development configuration to a multi-config generator's configurations")

option(ALPHAEDITOR_BUILD_TESTS "Build the editor's unit tests (alpha_editor_tests)" ${PROJECT_IS_TOP_LEVEL})

add_subdirectory(alpha)

# The editor and its runners:
#
#   alpha_editor          the editor: the standalone editor and the debug
#                         overlay, their ImGui panels and gizmos (tools
#                         builds), and the device-free logic beneath
#                         them, which every configuration compiles
#   alpha_editor_runner   the standalone editor's main(), which AlphaEditor
#                         links
#   alpha_overlay_runner  the main() of a game with the editor's debug
#                         overlay drawn over it, which AlphaOverlay links
#
# A runner is an object library holding main(): it constructs the
# application, registers one of the editor's tools with it, calls the
# game's entry point (app::register_modules) and runs it.
add_library(alpha_editor STATIC)
add_library(alpha_editor_runner OBJECT)
add_library(alpha_overlay_runner OBJECT)
add_subdirectory(editor)

# Editor code includes its own headers by their path from this
# repository's root (<editor/command_stack.hpp>), and the engine's by
# theirs from the engine's (<runtime/scene.hpp>), through the tools API,
# AlphaEngine::tools: the static modules, or the shared engine with
# ALPHAENGINE_SHARED, and the build settings (C++20, libc++ under Clang,
# the sanitizers) the engine's code compiles with. AlphaEngine::imgui is
# ImGui and ImGuizmo, with the ALPHAENGINE_HAS_IMGUI definition, in the
# tools configurations only; it is public, so every target that includes
# the editor's headers sees the same definition.
target_include_directories(alpha_editor PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(alpha_editor PUBLIC AlphaEngine::tools AlphaEngine::imgui)
target_link_libraries(alpha_editor_runner PUBLIC alpha_editor)
target_link_libraries(alpha_overlay_runner PUBLIC alpha_editor)

# The game modules of AlphaSamples' native sample (the submodule samples/,
# src/), which the editor's executables link so they open every project
# under samples/projects/, the ones that install a game module among them.
# Only its sources, projects and content are used: the samples' own build
# and the engine submodule they pin are not.
set(alpha_sample_sources
    samples/src/custom_material_demo_module.cpp
    samples/src/modules.cpp
    samples/src/native_sample_module.cpp
    samples/src/post_tint_demo_module.cpp
)

# The executables, games defined with the engine's alpha_add_game()
# (alpha/cmake/AlphaEngineGame.cmake) with the main() of one of the
# editor's runners in place of the game's:
#
#   AlphaEditor   the standalone editor: opens a project under the editor
#                 in edit mode (a tools build only; elsewhere it exits at
#                 once with an error)
#   AlphaOverlay  the game with the editor's debug overlay drawn over it
#                 (in a tools build; the plain game elsewhere)
#
# Both are written to Binaries/ (Binaries/<configuration>/ with a
# multi-config generator) and run the samples' showcase when no project is
# named: AlphaEditor writes the project.json beside them, a copy of
# samples/projects/showcase/project.json whose content root is
# samples/content/, which AlphaOverlay shares. AlphaEditor is built with the
# table of shader variants of the samples' content shaders
# (samples/projects/showcase/variants.json, beside its project), which a
# configuration without the tools runs on; AlphaOverlay, which names no
# project and so no content its content shaders come from, outside the
# tools configurations runs the projects that use none.
alpha_add_game(AlphaEditor
    PROJECT samples/projects/showcase/project.json
    CONTENT samples/content
    SOURCES ${alpha_sample_sources}
    NO_MAIN)
target_link_libraries(AlphaEditor PRIVATE alpha_editor_runner)

alpha_add_game(AlphaOverlay
    SOURCES ${alpha_sample_sources}
    NO_MAIN)
target_link_libraries(AlphaOverlay PRIVATE alpha_overlay_runner)

set(alpha_editor_targets alpha_editor alpha_editor_runner alpha_overlay_runner AlphaEditor AlphaOverlay)

# The editor's unit tests: its device-free logic, with no window, GPU
# device or audio device (tests/).
if(ALPHAEDITOR_BUILD_TESTS)
    include(FetchContent)
    # doctest under the FetchContent name and pin the engine's own tests
    # use, so a build that has both fetches it once.
    FetchContent_Declare(
        doctest
        GIT_REPOSITORY https://github.com/doctest/doctest.git
        GIT_TAG v2.4.12
        GIT_SHALLOW TRUE
        SYSTEM
    )
    FetchContent_MakeAvailable(doctest)
    add_executable(alpha_editor_tests)
    add_subdirectory(tests)
    # The tests link the editor, and through it the tools API alone: they
    # register no table of precompiled shader variants, and the engine
    # compiles a shader at run time should one need it.
    target_link_libraries(alpha_editor_tests PRIVATE alpha_editor doctest::doctest)
    alpha_windows_manifest(alpha_editor_tests)
    list(APPEND alpha_editor_targets alpha_editor_tests)
endif()

# The engine's compiler settings and warnings (libc++ under Clang, -Wall
# -Wextra and the rest, /W4 on MSVC, ALPHAENGINE_WARNINGS_AS_ERRORS), the
# same as the engine's own targets have.
foreach(target IN LISTS alpha_editor_targets)
    alpha_target_settings(${target})
endforeach()

# Binaries/ at the top level, as the engine's own build writes its
# executables there.
if(PROJECT_IS_TOP_LEVEL)
    set_target_properties(AlphaEditor AlphaOverlay PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${PROJECT_SOURCE_DIR}/Binaries)
    if(TARGET alpha_editor_tests)
        set_target_properties(alpha_editor_tests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${PROJECT_SOURCE_DIR}/Binaries)
    endif()
endif()
