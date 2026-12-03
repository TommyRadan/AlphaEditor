# SPDX-License-Identifier: MIT
# Copyright (c) 2015-2026 Tomislav Radanovic

# AlphaEditor, the editor for AlphaEngine games, built on the engine as a
# separate project: the engine is the git submodule alpha/, added with
# add_subdirectory() as a game adds it, and the editor is a tool built
# against its tools API (alpha_tools_api: the public API and every engine
# header) that plugs into the engine's extension points for tools
# (alpha/runtime/tool.hpp). CMake 3.25 is the oldest the engine builds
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

# The editor lives in this repository, not in the engine's build.
set(ALPHAENGINE_BUILD_EDITOR OFF CACHE BOOL "The editor is AlphaEditor's, not the engine's" FORCE)

option(ALPHAEDITOR_BUILD_TESTS "Build the editor's unit tests (alpha_editor_tests)" ${PROJECT_IS_TOP_LEVEL})

add_subdirectory(alpha)

# The engine's tools gate: true in the configurations that have the tools
# (Debug and Development), as a generator expression.
get_property(ALPHAENGINE_TOOLS_ENABLED GLOBAL PROPERTY ALPHAENGINE_TOOLS_ENABLED)

# The engine's sanitizers (ALPHAENGINE_SANITIZE, the -fsanitize= value),
# which the engine applies to its own directory, apply to the editor's
# targets as well, so the whole executable is instrumented alike.
if(ALPHAENGINE_SANITIZE)
    add_compile_options(-fsanitize=${ALPHAENGINE_SANITIZE} -fno-omit-frame-pointer)
    add_link_options(-fsanitize=${ALPHAENGINE_SANITIZE})
endif()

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
# theirs from the engine's (<runtime/scene.hpp>), through the tools API.
# ImGui and ImGuizmo, which the engine fetches and builds, are linked in
# the tools configurations only.
target_include_directories(alpha_editor PUBLIC ${PROJECT_SOURCE_DIR})
#
# With the shared engine (ALPHAENGINE_SHARED) the editor takes the tools
# API's include path and links the shared library in place of the static
# modules the tools API links, so the executables hold one engine.
if(ALPHAENGINE_SHARED)
    target_include_directories(alpha_editor PUBLIC
        $<TARGET_PROPERTY:alpha_tools_api,INTERFACE_INCLUDE_DIRECTORIES>)
    target_link_libraries(alpha_editor PUBLIC alpha_engine_shared)
else()
    target_link_libraries(alpha_editor PUBLIC alpha_tools_api)
endif()
target_link_libraries(alpha_editor PRIVATE $<${ALPHAENGINE_TOOLS_ENABLED}:imgui>)
target_compile_definitions(alpha_editor PUBLIC $<${ALPHAENGINE_TOOLS_ENABLED}:ALPHAENGINE_HAS_IMGUI>)
# The engine's headers are C++20, which the tools API, unlike
# AlphaEngine::Engine, does not require of what links it.
target_compile_features(alpha_editor PUBLIC cxx_std_20)
target_link_libraries(alpha_editor_runner PUBLIC alpha_editor)
target_link_libraries(alpha_overlay_runner PUBLIC alpha_editor)

# The game modules of the engine's native sample (alpha/external/), which
# the editor's executables link so they open every project under
# alpha/projects/, the ones that install a game module among them.
set(alpha_sample_sources
    alpha/external/custom_material_demo_module.cpp
    alpha/external/modules.cpp
    alpha/external/native_sample_module.cpp
    alpha/external/post_tint_demo_module.cpp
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
# multi-config generator) and run the engine's showcase when no project is
# named: AlphaEditor writes the project.json beside them, a copy of
# alpha/projects/showcase/project.json whose content root is
# alpha/content/, which AlphaOverlay shares.
alpha_add_game(AlphaEditor
    PROJECT alpha/projects/showcase/project.json
    CONTENT alpha/content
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
    # AlphaEngine::Engine, as a game's executable links it, for the
    # precompiled shader variants and the link settings it carries.
    target_link_libraries(alpha_editor_tests PRIVATE alpha_editor AlphaEngine::Engine doctest::doctest)
    # The engine's manifest, which makes UTF-8 the process's code page on
    # MSVC, as alpha_add_game() gives a game's executable.
    if(MSVC)
        target_sources(alpha_editor_tests PRIVATE alpha/platform/windows/alpha_engine.manifest)
    endif()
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
