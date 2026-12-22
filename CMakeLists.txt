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
# What the engine needs set before project(): the Development configuration
# of a multi-config generator and the oldest macOS the build runs on.
include("${CMAKE_CURRENT_SOURCE_DIR}/alpha/cmake/AlphaEnginePreProject.cmake")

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

option(ALPHAEDITOR_BUILD_TESTS "Build the editor's unit tests (alpha_editor_tests)" ${PROJECT_IS_TOP_LEVEL})
# The prebuilt player the Build window ships a scripted game with
# (player/): a second, Release build of the engine, so a build that does not
# package games can leave it out.
option(ALPHAEDITOR_BUILD_PLAYER "Build the prebuilt player (AlphaPlayer) the Build window ships scripted games with"
    ${PROJECT_IS_TOP_LEVEL})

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
# SDL, which AlphaEngine::imgui brings in the tools configurations alone, is
# called in every one (editor/data_layers.cpp compares names with it): the
# one the engine links, shared with the shared engine.
if(ALPHAENGINE_SHARED)
    target_link_libraries(alpha_editor PRIVATE SDL3::SDL3-shared)
else()
    target_link_libraries(alpha_editor PRIVATE SDL3::SDL3-static)
endif()
target_link_libraries(alpha_editor_runner PUBLIC alpha_editor)
target_link_libraries(alpha_overlay_runner PUBLIC alpha_editor)

# The game modules of AlphaSamples (the submodule samples/, src/), built as
# the game module library its projects name, AlphaSamplesGameplay, as the
# samples' own runner builds it (samples/src/CMakeLists.txt): with the
# shared engine a library beside the editor's executables, where the
# application finds a library a project names by its name alone, loads it
# for the projects that name it and reloads it when it is rebuilt; with the
# static engine linked into them. The editor's executables hold no game code
# of their own, so a project's modules come from its library, which the
# editor's Game code section rebuilds. Only the samples' sources, plugins,
# projects and content are used: their own build and the engine submodule
# they pin are not.
set(alpha_samples_gameplay_sources
    samples/src/custom_material_demo_module.cpp
    samples/src/library.cpp
    samples/src/post_tint_demo_module.cpp
    samples/src/save_game_demo_module.cpp
)
set(alpha_samples_gameplay_features "")
if("physics" IN_LIST ALPHAENGINE_FEATURES)
    list(APPEND alpha_samples_gameplay_sources samples/src/native_sample_module.cpp)
    list(APPEND alpha_samples_gameplay_features physics)
endif()
alpha_add_game_module(AlphaSamplesGameplay
    SOURCES ${alpha_samples_gameplay_sources}
    FEATURES ${alpha_samples_gameplay_features})

# The samples' plugins (samples/plugins/), where alpha_add_game(... PLUGINS)
# finds banner, the reference plugin, whose module the plugin project
# installs; the editor's runners register it (app::register_plugins).
list(APPEND ALPHAENGINE_PLUGIN_PATH "${PROJECT_SOURCE_DIR}/samples/plugins")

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
# multi-config generator), name the samples' module library and plugin, and
# run the samples' showcase when no project is named: AlphaEditor writes the
# project.json beside them, a copy of samples/projects/showcase/project.json
# whose content root is samples/content/, which AlphaOverlay shares.
# AlphaEditor is built with the table of shader variants of the samples'
# content shaders (samples/projects/showcase/variants.json, beside its
# project), which a configuration without the tools runs on; AlphaOverlay,
# which names no project and so no content its content shaders come from,
# outside the tools configurations runs the projects that use none.
alpha_add_game(AlphaEditor
    PROJECT samples/projects/showcase/project.json
    CONTENT samples/content
    MODULE_LIBRARIES AlphaSamplesGameplay
    PLUGINS banner
    NO_MAIN)
target_link_libraries(AlphaEditor PRIVATE alpha_editor_runner)

alpha_add_game(AlphaOverlay
    MODULE_LIBRARIES AlphaSamplesGameplay
    PLUGINS banner
    NO_MAIN)
target_link_libraries(AlphaOverlay PRIVATE alpha_overlay_runner)

# With the shared engine, the library goes beside the executables, and a
# second build of it, whose crate rain falls twice as fast and says so, to
# next/ beside them, where the application does not look: CI's acceptance
# copies it over the library while the editor plays the native sample,
# which reloads it, as a rebuild would.
if(TARGET AlphaEngine::engine_shared)
    set_target_properties(AlphaSamplesGameplay PROPERTIES
        LIBRARY_OUTPUT_DIRECTORY "$<TARGET_FILE_DIR:AlphaEditor>"
        RUNTIME_OUTPUT_DIRECTORY "$<TARGET_FILE_DIR:AlphaEditor>")
    alpha_add_game_module(AlphaSamplesGameplayNext
        SOURCES ${alpha_samples_gameplay_sources}
        FEATURES ${alpha_samples_gameplay_features})
    target_compile_definitions(AlphaSamplesGameplayNext PRIVATE ALPHA_SAMPLES_NEXT_BUILD=1)
    set_target_properties(AlphaSamplesGameplayNext PROPERTIES
        OUTPUT_NAME AlphaSamplesGameplay
        LIBRARY_OUTPUT_DIRECTORY "$<TARGET_FILE_DIR:AlphaEditor>/next"
        RUNTIME_OUTPUT_DIRECTORY "$<TARGET_FILE_DIR:AlphaEditor>/next")
    add_dependencies(AlphaEditor AlphaSamplesGameplayNext)
endif()

set(alpha_editor_targets alpha_editor alpha_editor_runner alpha_overlay_runner AlphaEditor AlphaOverlay)

# The engine's cook tool beside the editor, where the Build window runs it
# from, copied after every link of the editor.
add_custom_command(TARGET AlphaEditor POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:AlphaEngine::cook>" "$<TARGET_FILE_DIR:AlphaEditor>"
    VERBATIM)

# The template a new project starts from, AlphaSamples' hello_world, in
# templates/ beside the editor, where the Projects window copies it from;
# and the engine the editor is built from, which a new native project
# builds against when it has no engine of its own (editor/project_files.hpp).
add_custom_command(TARGET AlphaEditor POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${PROJECT_SOURCE_DIR}/samples/hello_world"
        "$<TARGET_FILE_DIR:AlphaEditor>/templates/hello_world"
    VERBATIM)
target_compile_definitions(alpha_editor PRIVATE ALPHAEDITOR_ENGINE_SOURCE_DIR="${PROJECT_SOURCE_DIR}/alpha")

# How the editor itself is built, which the game code it rebuilds and
# reloads must match (a module library built with another toolset,
# configuration or form of the engine is refused): the generator, the
# compilers and their flags, the shared engine, and the configuration, one
# configure argument per line, read by editor/rebuild_panel.cpp.
set(alpha_editor_build_arguments "-G\n${CMAKE_GENERATOR}")
foreach(variable IN ITEMS CMAKE_C_COMPILER CMAKE_CXX_COMPILER CMAKE_CXX_FLAGS CMAKE_OSX_DEPLOYMENT_TARGET
        CMAKE_C_COMPILER_LAUNCHER CMAKE_CXX_COMPILER_LAUNCHER ALPHAENGINE_SHARED)
    if(DEFINED ${variable} AND NOT "${${variable}}" STREQUAL "")
        string(APPEND alpha_editor_build_arguments "\n-D${variable}=${${variable}}")
    endif()
endforeach()
file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/alpha_editor_generated/$<CONFIG>/editor_build.hpp"
    CONTENT "// Generated by AlphaEditor's CMakeLists.txt: how the editor was built.\n#pragma once\n\nnamespace editor\n{\n    inline constexpr const char* k_editor_configuration = \"$<CONFIG>\";\n    inline constexpr const char* k_editor_build_arguments = R\"(${alpha_editor_build_arguments})\";\n}\n")
target_include_directories(alpha_editor PRIVATE "${CMAKE_BINARY_DIR}/alpha_editor_generated/$<CONFIG>")

# The prebuilt player (player/CMakeLists.txt), configured as a project of
# its own on the same engine sources and built in Release, whatever the
# editor's configuration, with the editor's compilers and options; its
# package (the executable and the files it loads) is installed into
# player/ beside the editor, where the Build window copies it from. Its
# fetched dependencies go to its own build tree.
if(ALPHAEDITOR_BUILD_PLAYER)
    include(ExternalProject)
    set(alpha_player_arguments
        -DALPHAENGINE_DIR=${PROJECT_SOURCE_DIR}/alpha
        -DCMAKE_BUILD_TYPE=Release
        -DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}
        -DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER})
    foreach(variable IN ITEMS CMAKE_C_COMPILER_LAUNCHER CMAKE_CXX_COMPILER_LAUNCHER CMAKE_CXX_FLAGS
            CMAKE_OSX_DEPLOYMENT_TARGET CMAKE_DISABLE_PRECOMPILE_HEADERS ALPHAENGINE_WARNINGS_AS_ERRORS)
        if(DEFINED ${variable})
            list(APPEND alpha_player_arguments "-D${variable}=${${variable}}")
        endif()
    endforeach()
    ExternalProject_Add(alpha_player
        SOURCE_DIR ${PROJECT_SOURCE_DIR}/player
        BINARY_DIR ${CMAKE_BINARY_DIR}/player-build
        CMAKE_GENERATOR ${CMAKE_GENERATOR}
        CMAKE_GENERATOR_PLATFORM ${CMAKE_GENERATOR_PLATFORM}
        CMAKE_ARGS ${alpha_player_arguments}
        BUILD_COMMAND ${CMAKE_COMMAND} --build <BINARY_DIR> --config Release
        INSTALL_COMMAND ${CMAKE_COMMAND} --install <BINARY_DIR> --config Release
            --prefix $<TARGET_FILE_DIR:AlphaEditor>/player
        BUILD_ALWAYS ON
        USES_TERMINAL_CONFIGURE ON
        USES_TERMINAL_BUILD ON)
    add_dependencies(alpha_player AlphaEditor)
endif()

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
