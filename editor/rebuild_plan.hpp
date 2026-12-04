// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file rebuild_plan.hpp
 * @brief Rebuilding the game code of the open project while the editor runs it: the plan that builds the project's
 *        game module libraries through its CMake project and puts each where the application loaded it from, so the
 *        application reloads it (app/module_libraries.hpp), and the compiler diagnostics picked out of the build's
 *        output.
 *
 * The plan configures the game's CMake project once, into a development build directory beside its other builds
 * (@ref development_build_directory), in the editor's own configuration: a module library is refused unless it was
 * built with the engine's version, toolset and configuration. It then builds the targets of the libraries the
 * project names (@c module_libraries: a bare name is its target, a path names the target by its file's stem), and
 * copies each built library over the file the application loaded it from (@ref loaded_library_file, which follows
 * the application's lookup: beside the executable, then in the project's directory). The editor carries the plan out
 * with a @ref build_runner and, once it succeeds, emits @c runtime::reload_module_libraries.
 *
 * Device-free and ImGui-free: the unit tests check the plan on temporary directories and the parser on compiler
 * output.
 */

#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <editor/build_plan.hpp>

namespace editor
{
    /** @brief What to rebuild: the open project, its libraries, and how to configure its CMake project. */
    struct rebuild_request
    {
        /** @brief The project file. */
        std::filesystem::path project;
        /** @brief The project's @c module_libraries, as it names them. */
        std::vector<std::string> module_libraries;
        /** @brief The editor's own configuration (@c Debug or @c Development), which the libraries must match. */
        std::string configuration{"Debug"};
        /** @brief The CMake project to build from; empty for the first one above the project. */
        std::filesystem::path cmake_project;
        /** @brief Extra configure arguments (a generator, compilers, launchers). */
        std::vector<std::string> cmake_arguments;
        /** @brief The directory the application looks in first for a bare library name: the executable's. */
        std::filesystem::path executable_directory;
    };

    /** @brief The development build directory of @p cmake_project for @p configuration: @c build/editor-<config>. */
    std::filesystem::path development_build_directory(const std::filesystem::path& cmake_project,
                                                      const std::string& configuration);

    /** @brief The platform's file name of the library @p name: @c Gameplay.dll, @c Gameplay.so, @c Gameplay.dylib. */
    std::string library_file_name(std::string_view name);

    /** @brief The CMake target that builds the library a project names @p name: the name, or a path's file stem. */
    std::string library_target(std::string_view name);

    /**
     * @brief The file the application loaded the library @p name of @p project_file from: for a bare name, the first
     *        of the platform's file in @p executable_directory and in the project's directory that exists, else the
     *        project's; for a name with a directory or an extension, that path from the project's directory.
     */
    std::filesystem::path loaded_library_file(const std::filesystem::path& project_file,
                                              std::string_view name,
                                              const std::filesystem::path& executable_directory);

    /**
     * @brief The plan that rebuilds @p request's libraries with @p tools: configure (when the development build
     *        directory holds no configured build), build their targets, and install each over the file it was loaded
     *        from. Nothing, with the reason in @p error, when the project names no library or no CMake project is
     *        found above it.
     */
    std::optional<build_plan>
    plan_rebuild(const rebuild_request& request, const build_tools& tools, std::string& error);

    /** @brief How bad a compiler diagnostic is. */
    enum class diagnostic_severity
    {
        error,
        warning,
        note
    };

    /** @brief A diagnostic a compiler or linker wrote, picked out of a line of its output. */
    struct compiler_diagnostic
    {
        diagnostic_severity severity{diagnostic_severity::error};
        /** @brief The file it names, as written. */
        std::string file;
        /** @brief Its line and column; 0 when not given. */
        int line{0};
        int column{0};
        /** @brief The message after the severity. */
        std::string message;
    };

    /**
     * @brief The diagnostic in @p line: GCC's and Clang's @c file:line[:column]: error|warning|note: message, and
     *        MSVC's @c file(line[,column]): error|warning C1234: message (a fatal error is an error); nothing for any
     *        other line.
     */
    std::optional<compiler_diagnostic> parse_diagnostic(std::string_view line);
} // namespace editor
