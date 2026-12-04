// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file project_files.hpp
 * @brief What the Projects window does to projects on disk: remember the recently opened ones, make a new one from
 *        a template, find the engine a project builds against and check it against the editor's, and the command
 *        that starts the editor again on another project.
 *
 * A project is a @c project.json (app/project.hpp) and the content beside it. A native one also has a CMake project
 * of its own above it, whose build finds the engine at @c alpha/ beside its @c CMakeLists.txt, at @c ../alpha, or
 * where the @c ALPHAENGINE_DIR cache variable says; a scripted one (Lua alone, no game modules) has none and runs on
 * the prebuilt player, whatever engine that was built from.
 *
 * The template a new project starts from is AlphaSamples' @c hello_world (installed beside the editor as
 * @c templates/hello_world): its @c CMakeLists.txt, which defines the game @c HelloWorld, its game module under
 * @c src/, its @c project.json and its content. A native project is the whole of it, the game renamed; a scripted
 * one is its project file, without the game module, and its content.
 *
 * Device-free and ImGui-free: the unit tests run every operation on temporary directories.
 */

#pragma once

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <editor/process.hpp>

namespace editor
{
    /** @brief How many projects the recent list keeps. */
    inline constexpr std::size_t k_recent_project_limit = 10;

    /**
     * @brief The recent projects @p file lists, newest first: an empty list when the file is missing or unreadable.
     *        Each is a project file's absolute path.
     */
    std::vector<std::filesystem::path> read_recent_projects(const std::filesystem::path& file);

    /** @brief Writes @p projects to @p file (its directory created); false, with the reason in @p error, on failure. */
    bool write_recent_projects(const std::filesystem::path& file,
                               const std::vector<std::filesystem::path>& projects,
                               std::string& error);

    /**
     * @brief Puts @p project (a project file or the directory holding one) at the front of @p projects as its
     *        absolute project file, dropping an earlier entry for the same file and any past
     *        @ref k_recent_project_limit.
     */
    void remember_project(std::vector<std::filesystem::path>& projects, const std::filesystem::path& project);

    /** @brief Whether a new project is a scripted game (Lua alone, on the prebuilt player) or a native one. */
    enum class project_kind
    {
        scripted,
        native
    };

    /** @brief A new project: made from @c template_directory as a directory of @c parent named after @c name. */
    struct new_project_request
    {
        std::filesystem::path template_directory;
        std::filesystem::path parent;
        /** @brief The game's name, as people read it: @c "My Game". */
        std::string name;
        project_kind kind{project_kind::scripted};
    };

    /**
     * @brief The directory a project named @p name is made in: its letters and digits lower-cased, every other run of
     *        characters an underscore (@c "My Game!" is @c my_game); empty when the name has no letter or digit.
     */
    std::string project_directory_name(std::string_view name);

    /**
     * @brief The CMake target a native project named @p name builds: its words with their first letters upper-cased,
     *        run together, with a leading underscore before a digit (@c "my game" is @c MyGame); empty when the name
     *        has no letter or digit.
     */
    std::string project_target_name(std::string_view name);

    /**
     * @brief Makes the project @p request describes from its template, in a new directory of its parent; the new
     *        project file, or nothing, with the reason in @p error, when the name has no letter or digit, the
     *        template is not one, the directory already exists or a file cannot be written. A native project's
     *        game is renamed after the project throughout its @c CMakeLists.txt; both kinds get the name in their
     *        project file, and a scripted one installs no game module.
     */
    std::optional<std::filesystem::path> create_project(const new_project_request& request, std::string& error);

    /** @brief An engine version: major, minor and patch. */
    struct engine_version
    {
        int major{0};
        int minor{0};
        int patch{0};

        friend auto operator<=>(const engine_version&, const engine_version&) = default;
    };

    /** @brief @p version as @c major.minor.patch. */
    std::string to_string(const engine_version& version);

    /** @brief Reads one to three dot-separated numbers (@c 0.3 is @c 0.3.0); nothing for anything else. */
    std::optional<engine_version> parse_engine_version(std::string_view text);

    /** @brief The engine a project builds against, as its files say. */
    struct project_engine
    {
        /** @brief Whether the project names game modules, so its game is built from a CMake project. */
        bool native{false};
        /** @brief The project's CMake project directory; empty for a project with none (a scripted one). */
        std::filesystem::path cmake_project;
        /** @brief The engine's source tree it finds by itself (@c alpha/ beside it, or @c ../alpha); empty for none. */
        std::filesystem::path engine_directory;
        /** @brief That engine's version (its root @c project(AlphaEngine VERSION ...)), when it has one. */
        std::optional<engine_version> pinned;
        /** @brief The oldest engine its game accepts (@c alpha_add_game's @c MIN_VERSION), when it names one. */
        std::optional<engine_version> minimum;
    };

    /** @brief The engine of the project whose file is @p project_file. */
    project_engine find_project_engine(const std::filesystem::path& project_file);

    /** @brief The version an engine's source tree @p engine_directory declares in its root @c CMakeLists.txt. */
    std::optional<engine_version> read_engine_version(const std::filesystem::path& engine_directory);

    /** @brief How a project's engine stands against the editor's. */
    enum class engine_compatibility
    {
        /** @brief A scripted project, which runs on the editor's player, or a pinned engine of the editor's version. */
        compatible,
        /** @brief A native project that no CMake project above it builds. */
        no_cmake_project,
        /** @brief A native project that finds no engine of its own: it builds against the editor's. */
        uses_editor_engine,
        /** @brief Its pinned engine is another version than the editor's. */
        different_version,
        /** @brief The editor's engine (or the one it pins) is older than its game's minimum. */
        older_than_minimum
    };

    /** @brief The outcome of @ref check_project_engine and a sentence saying it, for the Projects window. */
    struct engine_check
    {
        engine_compatibility result{engine_compatibility::compatible};
        std::string message;
    };

    /** @brief How @p project stands against an editor built on the engine @p editor. */
    engine_check check_project_engine(const project_engine& project, const engine_version& editor);

    /**
     * @brief What the Projects and Project Settings windows say about the game modules @p skipped the project names
     *        and the editor does not hold, which the application skipped when it opened it; empty when it skipped
     *        none.
     */
    std::string describe_skipped_modules(const std::vector<std::string>& skipped);

    /**
     * @brief The command that starts the editor @p executable again on @p project: the editor's own arguments
     *        @p arguments (its command line without @c argv[0]) less every @c --project option, then
     *        @c --project with @p project.
     */
    process_command relaunch_command(const std::filesystem::path& executable,
                                     const std::vector<std::string>& arguments,
                                     const std::filesystem::path& project);
} // namespace editor
