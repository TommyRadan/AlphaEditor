// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file build_plan.hpp
 * @brief How the editor builds a project into a folder that runs on its own, and the runner that carries it out:
 *        the Build window's work.
 *
 * A **scripted** game (a project that names no game module: scene files and Lua scripts) needs no compiler: its
 * content is cooked (@c alpha_cook, into loose files or one archive) into the output folder, and the prebuilt
 * player the editor ships beside itself (@c player/, a Release game with no native code) is copied in beside the
 * cooked content and the @c project.json the cook writes. The player carries the shader variants of the engine's
 * own shaders only, so a project that lists variants of its content's shaders (@c variants.json beside its
 * project file) is refused: it needs a native build, whose table holds them.
 *
 * A **native** game (a project that names game modules) is built through its CMake project, the first directory
 * above the project file whose @c CMakeLists.txt declares a @c project() (or the one the request names):
 * configured and built in the requested configuration in a build directory beside the output folder, installed
 * into the output folder (the game's @c alpha_package_game() rules: the executable, its cooked content and what it
 * loads), and the installed @c project.json pointed at the project being built when the game's package carries
 * several. Either kind is then zipped beside the output folder, when asked.
 *
 * The plan is data: the tools it runs (@ref process_command) and the file steps between them, which @ref
 * build_runner carries out one after the other without blocking the frame loop. Device-free, so the unit tests
 * check the plans and run them with real tools.
 */

#pragma once

#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <editor/process.hpp>

namespace editor
{
    /** @brief What builds a game: its content alone, or its native code through its CMake project. */
    enum class game_kind
    {
        scripted,
        native,
    };

    /** @brief What to build, and how. */
    struct build_request
    {
        /** @brief The project: its @c project.json, or the directory holding it. */
        std::filesystem::path project;
        /** @brief The build configuration of a native game (Debug, Development or Release). */
        std::string configuration{"Release"};
        /** @brief The folder the game is built into; cleared first. */
        std::filesystem::path output;
        /** @brief A scripted game's content packed into one archive (@c content.apak) rather than loose files. */
        bool archive{false};
        /** @brief Zips the folder into @c <output>.zip beside it once it is built. */
        bool zip{true};
        /** @brief A native game's CMake project; empty to find it above the project file. */
        std::filesystem::path cmake_project;
        /** @brief Extra arguments to a native game's CMake configure (a generator, a cache entry). */
        std::vector<std::string> cmake_arguments;
    };

    /** @brief The tools a build runs, and the prebuilt player. */
    struct build_tools
    {
        /** @brief CMake: a native game's build and every zip. */
        std::filesystem::path cmake{"cmake"};
        /** @brief The engine's cook tool, @c alpha_cook. */
        std::filesystem::path cook;
        /** @brief The engine's built-in content, which the cook takes what the game uses from; empty for the
         *         cook's own default. */
        std::filesystem::path engine_content;
        /** @brief The prebuilt player's folder (@c player/ beside the editor). */
        std::filesystem::path player;
        /**
         * @brief The engine's source tree the editor was built from, handed to a native game's configure as
         *        @c ALPHAENGINE_DIR when its CMake project has no engine of its own (@c alpha/ beside it, or
         *        @c ../alpha) and the request names none; empty to hand none.
         */
        std::filesystem::path engine_source;
    };

    /** @brief One step of a build. */
    struct build_step
    {
        enum class kind
        {
            /** @brief Runs @ref command. */
            run,
            /** @brief Removes @ref path and everything in it, and makes it again, empty. */
            clear_directory,
            /** @brief Copies the prebuilt player from @ref source into @ref path (see @ref copy_player). */
            copy_player,
            /** @brief Points the @c project.json in @ref path at the packaged project @ref project_name (see
             *         @ref select_project). */
            select_project,
            /** @brief Copies the newest file named as @ref path is under the build tree @ref source over @ref path
             *         (see @ref install_library). */
            install_library,
        };

        kind type{kind::run};
        /** @brief What the step does, for the log. */
        std::string title;
        process_command command;
        std::filesystem::path path;
        std::filesystem::path source;
        std::string project_name;
    };

    /** @brief The steps that build a project, in order. */
    struct build_plan
    {
        game_kind kind{game_kind::scripted};
        /** @brief The game's name, from its project. */
        std::string name;
        std::vector<build_step> steps;
        /** @brief The zip the plan writes, or empty. */
        std::filesystem::path package;
    };

    /**
     * @brief The plan that builds @p request with @p tools, or nothing with the reason in @p error: the project
     *        cannot be read, a scripted game lists content shader variants or there is no prebuilt player, a native
     *        game has no CMake project, or the output folder holds the project or is the root of a file system.
     */
    std::optional<build_plan> plan_build(const build_request& request, const build_tools& tools, std::string& error);

    /**
     * @brief The CMake project a native game in @p start (a project's directory) builds from: the first directory
     *        from @p start upward whose @c CMakeLists.txt declares a @c project(); nothing when there is none.
     */
    std::optional<std::filesystem::path> find_cmake_project(const std::filesystem::path& start);

    /** @brief The prebuilt player's executable in @p player, or nothing when the folder holds none. */
    std::optional<std::filesystem::path> find_player(const std::filesystem::path& player);

    /**
     * @brief Copies the prebuilt player's folder @p player into @p output: its executable and the files it loads,
     *        without the placeholder project it is packaged with (its @c project.json, @c content/,
     *        @c content.apak and @c projects/), which the game's own take the place of. False, with the reason in
     *        @p error, when a file cannot be copied.
     */
    bool copy_player(const std::filesystem::path& player, const std::filesystem::path& output, std::string& error);

    /**
     * @brief Makes the packaged project @p name the one the game in @p output runs with no arguments: writes
     *        @c output/projects/<name>/project.json as @c output/project.json, with the content root the packaged
     *        @c project.json names. Does nothing when the package carries no such project, which is then the one
     *        it runs already. False, with the reason in @p error, when a file cannot be read or written.
     */
    bool select_project(const std::filesystem::path& output, const std::string& name, std::string& error);

    /**
     * @brief Puts the newest file under @p build_tree named as @p destination is (a library a build wrote,
     *        wherever its target put it) in place of @p destination, the file the application loaded: copied beside
     *        it under a temporary name, then renamed over it, so the destination is never seen half written. False,
     *        with the reason in @p error and no temporary file left, when the tree holds no such file or it cannot be
     *        put there.
     */
    bool install_library(const std::filesystem::path& build_tree,
                         const std::filesystem::path& destination,
                         std::string& error);

    /**
     * @brief Carries out a @ref build_plan step by step: @ref update starts the next step, runs a file step at
     *        once and polls a running tool, so it never blocks; the log holds a heading per step, every line the
     *        tools write and the reason a step failed. A failed step ends the build.
     */
    class build_runner
    {
    public:
        explicit build_runner(build_plan plan);
        ~build_runner();

        build_runner(const build_runner&) = delete;
        build_runner& operator=(const build_runner&) = delete;
        build_runner(build_runner&&) = delete;
        build_runner& operator=(build_runner&&) = delete;

        /** @brief Advances the build; false once it has finished. */
        bool update();

        /** @brief Runs the build to its end, blocking; whether it succeeded. */
        bool run_to_end();

        /** @brief Ends the running tool and the build, which then reports failure. */
        void cancel();

        bool finished() const noexcept
        {
            return m_finished;
        }

        bool succeeded() const noexcept
        {
            return m_finished && m_succeeded;
        }

        /** @brief The index of the step running, or the count of steps once finished. */
        std::size_t current_step() const noexcept
        {
            return m_step;
        }

        const build_plan& plan() const noexcept
        {
            return m_plan;
        }

        /** @brief Moves the log lines written since the last call onto @p lines. */
        void take_log(std::vector<std::string>& lines);

    private:
        void fail(const std::string& reason);
        void finish_step();

        build_plan m_plan;
        std::size_t m_step{0};
        bool m_finished{false};
        bool m_succeeded{false};
        std::unique_ptr<child_process> m_child;
        std::vector<std::string> m_log;
    };
} // namespace editor
