// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <doctest/doctest.h>

#include <chrono>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include <editor/process.hpp>
#include <tests/support/test_support.hpp>

namespace
{
    // Runs @p arguments through `cmake -E` to its end; its exit code, and its output lines in @p lines.
    int run_cmake(const std::vector<std::string>& arguments,
                  std::vector<std::string>& lines,
                  const std::filesystem::path& working_directory = {})
    {
        std::vector<std::string> all{"-E"};
        all.insert(all.end(), arguments.begin(), arguments.end());
        std::string error;
        const std::unique_ptr<editor::child_process> child = editor::child_process::start(
            editor::process_command{ALPHAEDITOR_TEST_CMAKE, all, working_directory}, error);
        REQUIRE_MESSAGE(child != nullptr, error);
        const int code = child->wait();
        child->take_lines(lines);
        return code;
    }
} // namespace

TEST_CASE("process: a child's output arrives line by line, and its exit code once it has exited")
{
    std::vector<std::string> lines;
    CHECK(run_cmake({"echo", "first line"}, lines) == 0);
    REQUIRE(lines.size() == 1);
    CHECK(lines[0] == "first line");

    lines.clear();
    CHECK(run_cmake({"false"}, lines) != 0);
}

TEST_CASE("process: a child runs in the working directory it is given")
{
    const tests::temporary_directory directory;
    std::vector<std::string> lines;
    CHECK(run_cmake({"touch", "made_here.txt"}, lines, directory.path()) == 0);
    CHECK(std::filesystem::exists(directory.path() / "made_here.txt"));
}

TEST_CASE("process: polling a child reports nothing until it has exited and its output is read")
{
    std::string error;
    const std::unique_ptr<editor::child_process> child = editor::child_process::start(
        editor::process_command{ALPHAEDITOR_TEST_CMAKE, {"-E", "echo", "polled"}, {}}, error);
    REQUIRE(child != nullptr);
    std::optional<int> code;
    std::vector<std::string> lines;
    while (!code.has_value())
    {
        child->take_lines(lines);
        code = child->exit_code();
    }
    child->take_lines(lines);
    CHECK(*code == 0);
    REQUIRE(lines.size() == 1);
    CHECK(lines[0] == "polled");
}

TEST_CASE("process: a program or a working directory that does not exist is refused")
{
    std::string error;
    CHECK(editor::child_process::start(editor::process_command{"alpha_editor_no_such_program", {}, {}}, error) ==
          nullptr);
    CHECK_FALSE(error.empty());

    error.clear();
    const tests::temporary_directory directory;
    CHECK(editor::child_process::start(
              editor::process_command{ALPHAEDITOR_TEST_CMAKE, {"-E", "echo"}, directory.path() / "missing"}, error) ==
          nullptr);
    CHECK_FALSE(error.empty());
}

TEST_CASE("process: a terminated child reports a failure")
{
    std::string error;
    const std::unique_ptr<editor::child_process> child =
        editor::child_process::start(editor::process_command{ALPHAEDITOR_TEST_CMAKE, {"-E", "sleep", "30"}, {}}, error);
    REQUIRE(child != nullptr);
    child->terminate();
    CHECK(child->wait() != 0);
}

TEST_CASE("process: the executable's directory is the one the running test runner lives in")
{
    const std::filesystem::path directory = editor::executable_directory();
    REQUIRE_FALSE(directory.empty());
    std::error_code error;
    CHECK(std::filesystem::is_directory(directory, error));
    CHECK((std::filesystem::is_regular_file(directory / "alpha_editor_tests", error) ||
           std::filesystem::is_regular_file(directory / "alpha_editor_tests.exe", error)));
}

TEST_CASE("process: a detached process runs on its own, in the working directory it is given")
{
    const tests::temporary_directory directory;
    editor::process_command command;
    command.program = ALPHAEDITOR_TEST_CMAKE;
    command.arguments = {"-E", "touch", "started"};
    command.working_directory = directory.path();
    std::string error;
    REQUIRE_MESSAGE(editor::launch_detached(command, {"ALPHAENGINE_PROJECT"}, error), error);
    std::error_code ignored;
    for (int attempt = 0; attempt < 200 && !std::filesystem::exists(directory.path() / "started", ignored); ++attempt)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds{50});
    }
    CHECK(std::filesystem::exists(directory.path() / "started", ignored));

    command.program = directory.path() / "no_such_program";
    CHECK_FALSE(editor::launch_detached(command, {}, error));
}
