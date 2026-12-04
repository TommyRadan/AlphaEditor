// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

#include <core/os/os.hpp>
#include <editor/build_plan.hpp>
#include <editor/rebuild_plan.hpp>
#include <tests/support/test_support.hpp>

namespace
{
    namespace fs = std::filesystem;

    // Writes @p relative (with its directories) under @p root holding @p text.
    fs::path write(const fs::path& root, const fs::path& relative, const std::string& text)
    {
        fs::create_directories((root / relative).parent_path());
        std::ofstream file{root / relative, std::ios::binary};
        file << text;
        return root / relative;
    }

    // A game's CMake project at @p root with a project that names the library Gameplay.
    fs::path make_game(const fs::path& root)
    {
        write(root, "CMakeLists.txt", "cmake_minimum_required(VERSION 3.25)\nproject(Game CXX)\n");
        return write(root,
                     "project/project.json",
                     R"({"format": "alphaengine.project", "version": 1, "name": "Game", "modules": ["gameplay"],)"
                     R"( "module_libraries": ["Gameplay"]})");
    }

    bool has_argument(const editor::build_step& step, const std::string& argument)
    {
        const std::vector<std::string>& arguments = step.command.arguments;
        return std::find(arguments.begin(), arguments.end(), argument) != arguments.end();
    }
} // namespace

TEST_CASE("rebuild plan: a library's file and target follow the name the project gives it")
{
    CHECK(editor::library_target("Gameplay") == "Gameplay");
    CHECK(editor::library_target("libs/Gameplay.so") == "Gameplay");
    const std::string file = editor::library_file_name("Gameplay");
    CHECK(file.starts_with("Gameplay."));

    const tests::temporary_directory directory;
    const fs::path project = directory.write_file("game/project.json", "{}");
    const fs::path executable = directory.path() / "bin";
    fs::create_directories(executable);
    // Not beside the executable: the project's directory, where the application looks next.
    CHECK(editor::loaded_library_file(project, "Gameplay", executable) ==
          (directory.path() / "game" / file).lexically_normal());
    write(executable, file, "");
    CHECK(editor::loaded_library_file(project, "Gameplay", executable) == (executable / file).lexically_normal());
    // A path is the project directory's.
    CHECK(editor::loaded_library_file(project, "libs/Gameplay.so", executable) ==
          (directory.path() / "game" / "libs" / "Gameplay.so").lexically_normal());
}

TEST_CASE("rebuild plan: configure once, build the libraries' targets and put each where it was loaded")
{
    const tests::temporary_directory directory;
    const fs::path project = make_game(directory.path() / "game");
    editor::rebuild_request request;
    request.project = project;
    request.module_libraries = {"Gameplay"};
    request.configuration = "Development";
    request.cmake_arguments = {"-G", "Ninja"};
    editor::build_tools tools;
    tools.engine_source = directory.path() / "engine";

    std::string error;
    std::optional<editor::build_plan> plan = editor::plan_rebuild(request, tools, error);
    REQUIRE_MESSAGE(plan.has_value(), error);
    REQUIRE(plan->steps.size() == 3);
    const fs::path build = editor::development_build_directory(directory.path() / "game", "Development");
    CHECK(build == (directory.path() / "game" / "build" / "editor-development").lexically_normal());

    const editor::build_step& configure = plan->steps[0];
    CHECK(configure.type == editor::build_step::kind::run);
    CHECK(has_argument(configure, "-DCMAKE_BUILD_TYPE=Development"));
    CHECK(has_argument(configure, core::os::path_to_utf8(build)));
    CHECK(has_argument(configure, "Ninja"));
    CHECK(has_argument(configure, "-DALPHAENGINE_DIR=" + core::os::path_to_utf8(tools.engine_source)));

    const editor::build_step& compile = plan->steps[1];
    CHECK(has_argument(compile, "--build"));
    CHECK(has_argument(compile, "--target"));
    CHECK(has_argument(compile, "Gameplay"));
    CHECK(has_argument(compile, "Development"));

    const editor::build_step& install = plan->steps[2];
    CHECK(install.type == editor::build_step::kind::install_library);
    CHECK(install.source == build);
    CHECK(install.path ==
          (directory.path() / "game" / "project" / editor::library_file_name("Gameplay")).lexically_normal());

    // Once configured, a rebuild only builds.
    write(build, "CMakeCache.txt", "");
    plan = editor::plan_rebuild(request, tools, error);
    REQUIRE(plan.has_value());
    REQUIRE(plan->steps.size() == 2);
    CHECK(has_argument(plan->steps[0], "--build"));
}

TEST_CASE("rebuild plan: a project with no library or no CMake project is refused, with the reason")
{
    const tests::temporary_directory directory;
    editor::rebuild_request request;
    request.project = make_game(directory.path() / "game");
    std::string error;
    CHECK_FALSE(editor::plan_rebuild(request, {}, error).has_value());
    CHECK(error.find("no game module library") != std::string::npos);

    request.project = directory.write_file("loose/project.json", "{}");
    request.module_libraries = {"Gameplay"};
    CHECK_FALSE(editor::plan_rebuild(request, {}, error).has_value());
    CHECK(error.find("no CMake project") != std::string::npos);
}

TEST_CASE("rebuild plan: the newest library the build wrote is put over the loaded one")
{
    const tests::temporary_directory directory;
    const std::string file = editor::library_file_name("Gameplay");
    const fs::path build = directory.path() / "build";
    write(build, "old/" + file, "old");
    const fs::path fresh = write(build, "bin/" + file, "fresh");
    fs::last_write_time(fresh, fs::last_write_time(build / "old" / file) + std::chrono::seconds{5});
    const fs::path loaded = write(directory.path(), "project/" + file, "loaded");

    std::string error;
    REQUIRE_MESSAGE(editor::install_library(build, loaded, error), error);
    CHECK(tests::read_file(loaded) == "fresh");
    // Replaced by a rename: nothing but the library is left beside it.
    std::vector<fs::path> beside;
    for (const fs::directory_entry& entry : fs::directory_iterator{loaded.parent_path()})
    {
        beside.push_back(entry.path().filename());
    }
    CHECK(beside == std::vector<fs::path>{file});

    CHECK_FALSE(editor::install_library(directory.path() / "empty", loaded, error));
    CHECK(error.find(file) != std::string::npos);
}

TEST_CASE("rebuild plan: compiler diagnostics are picked out of the build's output")
{
    std::optional<editor::compiler_diagnostic> gnu =
        editor::parse_diagnostic("/src/game/module.cpp:42:7: error: 'spin' was not declared in this scope");
    REQUIRE(gnu.has_value());
    CHECK(gnu->severity == editor::diagnostic_severity::error);
    CHECK(gnu->file == "/src/game/module.cpp");
    CHECK(gnu->line == 42);
    CHECK(gnu->column == 7);
    CHECK(gnu->message == "'spin' was not declared in this scope");

    gnu = editor::parse_diagnostic("module.cpp:9: warning: unused variable 'x' [-Wunused-variable]");
    REQUIRE(gnu.has_value());
    CHECK(gnu->severity == editor::diagnostic_severity::warning);
    CHECK(gnu->line == 9);
    CHECK(gnu->column == 0);

    const std::optional<editor::compiler_diagnostic> msvc =
        editor::parse_diagnostic(R"(C:\src\game\module.cpp(42,7): error C2065: 'spin': undeclared identifier)");
    REQUIRE(msvc.has_value());
    CHECK(msvc->file == R"(C:\src\game\module.cpp)");
    CHECK(msvc->line == 42);
    CHECK(msvc->column == 7);
    CHECK(msvc->message == "'spin': undeclared identifier");

    const std::optional<editor::compiler_diagnostic> note =
        editor::parse_diagnostic("/src/a.hpp:3:1: note: declared here");
    REQUIRE(note.has_value());
    CHECK(note->severity == editor::diagnostic_severity::note);
    const std::optional<editor::compiler_diagnostic> fatal =
        editor::parse_diagnostic("/src/a.cpp:1:10: fatal error: missing.hpp: No such file or directory");
    REQUIRE(fatal.has_value());
    CHECK(fatal->severity == editor::diagnostic_severity::error);

    CHECK_FALSE(editor::parse_diagnostic("[12/40] Building CXX object module.cpp.o").has_value());
    CHECK_FALSE(editor::parse_diagnostic("ninja: build stopped: subcommand failed.").has_value());
}
