// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file process.hpp
 * @brief A child process the editor runs and watches without waiting on it: a build tool (@c cmake,
 *        @c alpha_cook) whose output the Build window shows line by line while the frame loop goes on.
 *
 * The child's standard output and standard error are one stream, read on a thread of its own, so a chatty tool
 * never blocks on a full pipe; the editor takes the complete lines read so far once a frame (@ref
 * child_process::take_lines) and asks whether the child has exited. On POSIX systems the child is started with
 * @c posix_spawnp, on Windows with @c CreateProcessW; a program named without a directory is looked up on the
 * @c PATH. Device-free, so the unit tests run real children (@c cmake @c -E).
 */

#pragma once

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace editor
{
    /**
     * @brief The directory the running executable lives in, or an empty path when the platform cannot say: where
     *        the files installed beside the editor (the cook tool, the prebuilt player, the default project) are.
     */
    std::filesystem::path executable_directory();

    /** @brief The running executable's own path, or an empty path when the platform cannot say. */
    std::filesystem::path executable_path();

    /** @brief What to run: the program, its arguments (without the program itself) and the working directory. */
    struct process_command
    {
        std::filesystem::path program;
        std::vector<std::string> arguments;
        /** @brief The child's working directory; empty for the editor's own. */
        std::filesystem::path working_directory;
    };

    /**
     * @brief Starts @p command as a process of its own that outlives the editor: its output goes where the editor's
     *        does, and it runs with the editor's environment less the variables @p unset_environment names. False,
     *        with the reason in @p error, when it could not be started.
     */
    bool launch_detached(const process_command& command,
                         const std::vector<std::string>& unset_environment,
                         std::string& error);

    /** @brief A running, or finished, child process (see the file notes). */
    class child_process
    {
    public:
        /**
         * @brief Starts @p command; nothing, with the reason in @p error, when it cannot be started (no such
         *        program, no such working directory).
         */
        static std::unique_ptr<child_process> start(const process_command& command, std::string& error);

        ~child_process();

        child_process(const child_process&) = delete;
        child_process& operator=(const child_process&) = delete;
        child_process(child_process&&) = delete;
        child_process& operator=(child_process&&) = delete;

        /**
         * @brief Moves the complete lines the child has written since the last call onto @p lines, without their
         *        line ends; once the child has exited and its output is drained, the last line too, unterminated.
         */
        void take_lines(std::vector<std::string>& lines);

        /** @brief The child's exit code once it has exited and its output has been read to the end; else nothing. */
        std::optional<int> exit_code();

        /** @brief Blocks until the child has exited and its output has been read to the end; its exit code. */
        int wait();

        /** @brief Ends the child (and, on POSIX, its process group) at once; @ref exit_code then reports it. */
        void terminate();

        struct impl;

    private:
        explicit child_process(std::unique_ptr<impl> state);
        std::unique_ptr<impl> m_impl;
    };
} // namespace editor
