// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include <app/project.hpp>
#include <editor/project_files.hpp>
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

    // A template shaped like AlphaSamples' hello_world: a game HelloWorld with a module, a scene and a script.
    fs::path make_template(const fs::path& root)
    {
        const fs::path directory = root / "templates" / "hello_world";
        write(directory,
              "CMakeLists.txt",
              "cmake_minimum_required(VERSION 3.25)\n"
              "project(HelloWorld VERSION 0.1.0 LANGUAGES CXX)\n"
              "set(hello_world_engine alpha)\n"
              "alpha_add_game(HelloWorld\n"
              "    PROJECT project.json\n"
              "    SOURCES src/hello_world.cpp\n"
              "    MIN_VERSION 0.1)\n"
              "alpha_package_game(HelloWorld)\n");
        write(directory, "src/hello_world.cpp", "// the game module\n");
        write(directory, "content/scenes/main.scene.json", "{}");
        write(directory, "content/scripts/hello.lua", "return {}\n");
        write(directory, "build/CMakeCache.txt", "");
        const nlohmann::json project{{"format", "alphaengine.project"},
                                     {"version", 1},
                                     {"name", "Hello world"},
                                     {"startup_scene", "scenes/main.scene.json"},
                                     {"modules", nlohmann::json::array({"hello_world"})}};
        write(directory, "project.json", project.dump(4));
        return directory;
    }

    nlohmann::json read_json(const fs::path& path)
    {
        return nlohmann::json::parse(tests::read_file(path));
    }

    // An engine source tree under @p directory declaring @p version.
    void make_engine(const fs::path& directory, const std::string& version)
    {
        write(directory, "CMakeLists.txt", "project(AlphaEngine VERSION " + version + " LANGUAGES C CXX)\n");
    }
} // namespace

TEST_CASE("project files: the recent list keeps each project once, newest first, up to its limit")
{
    const tests::temporary_directory directory;
    std::vector<fs::path> projects;
    editor::remember_project(projects, directory.path() / "a" / "project.json");
    editor::remember_project(projects, directory.path() / "b" / "project.json");
    fs::create_directories(directory.path() / "a");
    editor::remember_project(projects, directory.path() / "a");
    REQUIRE(projects.size() == 2);
    CHECK(projects[0] == (directory.path() / "a" / "project.json").lexically_normal());
    CHECK(projects[1] == (directory.path() / "b" / "project.json").lexically_normal());

    for (int index = 0; index < 20; ++index)
    {
        editor::remember_project(projects, directory.path() / std::to_string(index) / "project.json");
    }
    CHECK(projects.size() == editor::k_recent_project_limit);
    CHECK(projects.front() == (directory.path() / "19" / "project.json").lexically_normal());

    const fs::path file = directory.path() / "prefs" / "recent_projects.json";
    std::string error;
    REQUIRE(editor::write_recent_projects(file, projects, error));
    CHECK(editor::read_recent_projects(file) == projects);
}

TEST_CASE("project files: an unreadable recent list reads as empty")
{
    const tests::temporary_directory directory;
    CHECK(editor::read_recent_projects(directory.path() / "missing.json").empty());
    CHECK(editor::read_recent_projects(directory.write_file("broken.json", "{ not json")).empty());
    CHECK(editor::read_recent_projects(directory.write_file("other.json", R"({"projects": 3})")).empty());
}

TEST_CASE("project files: a project's directory and target are named after it")
{
    CHECK(editor::project_directory_name("My Game!") == "my_game");
    CHECK(editor::project_directory_name("  space-shooter 2 ") == "space_shooter_2");
    CHECK(editor::project_directory_name("!!!").empty());
    CHECK(editor::project_target_name("my game") == "MyGame");
    CHECK(editor::project_target_name("2d platformer") == "_2dPlatformer");
    CHECK(editor::project_target_name("").empty());
}

TEST_CASE("project files: a scripted project is the template's project file, without modules, and its content")
{
    const tests::temporary_directory directory;
    const editor::new_project_request request{
        make_template(directory.path()), directory.path() / "games", "Space Rocks", editor::project_kind::scripted};
    std::string error;
    const std::optional<fs::path> file = editor::create_project(request, error);
    REQUIRE_MESSAGE(file.has_value(), error);
    const fs::path project = directory.path() / "games" / "space_rocks";
    CHECK(*file == (project / "project.json").lexically_normal());
    CHECK(fs::is_regular_file(project / "content" / "scripts" / "hello.lua"));
    CHECK_FALSE(fs::exists(project / "CMakeLists.txt"));
    CHECK_FALSE(fs::exists(project / "src"));
    CHECK_FALSE(fs::exists(project / "build"));

    const nlohmann::json json = read_json(*file);
    CHECK(json["name"] == "Space Rocks");
    CHECK_FALSE(json.contains("modules"));
    CHECK(json["startup_scene"] == "scenes/main.scene.json");
    // The engine reads it as a project.
    const std::optional<app::project> read = app::read_project(*file, error);
    REQUIRE_MESSAGE(read.has_value(), error);
    CHECK(read->modules.empty());

    // A scripted project runs on the editor's player, whatever engine is around it.
    const editor::project_engine engine = editor::find_project_engine(*file);
    CHECK_FALSE(engine.native);
    CHECK(editor::check_project_engine(engine, {0, 1, 0}).result == editor::engine_compatibility::compatible);
}

TEST_CASE("project files: a native project is the whole template, its game renamed after the project")
{
    const tests::temporary_directory directory;
    const editor::new_project_request request{
        make_template(directory.path()), directory.path() / "games", "Space Rocks", editor::project_kind::native};
    std::string error;
    const std::optional<fs::path> file = editor::create_project(request, error);
    REQUIRE_MESSAGE(file.has_value(), error);
    const fs::path project = directory.path() / "games" / "space_rocks";
    CHECK(fs::is_regular_file(project / "src" / "hello_world.cpp"));
    CHECK(fs::is_regular_file(project / "content" / "scenes" / "main.scene.json"));
    CHECK_FALSE(fs::exists(project / "build"));

    const std::string cmake = tests::read_file(project / "CMakeLists.txt");
    CHECK(cmake.find("project(SpaceRocks VERSION") != std::string::npos);
    CHECK(cmake.find("alpha_add_game(SpaceRocks\n") != std::string::npos);
    CHECK(cmake.find("alpha_package_game(SpaceRocks)") != std::string::npos);
    CHECK(cmake.find("HelloWorld") == std::string::npos);
    // Names that only contain the old one are left alone.
    CHECK(cmake.find("hello_world_engine") != std::string::npos);

    const nlohmann::json json = read_json(*file);
    CHECK(json["name"] == "Space Rocks");
    CHECK(json["modules"] == nlohmann::json::array({"hello_world"}));
}

TEST_CASE("project files: a project is not made over an existing directory, nor from what is not a template")
{
    const tests::temporary_directory directory;
    const fs::path template_directory = make_template(directory.path());
    fs::create_directories(directory.path() / "games" / "taken");
    std::string error;
    CHECK_FALSE(editor::create_project(
                    {template_directory, directory.path() / "games", "Taken", editor::project_kind::scripted}, error)
                    .has_value());
    CHECK(error.find("already exists") != std::string::npos);

    CHECK_FALSE(editor::create_project(
                    {template_directory, directory.path() / "games", "?!", editor::project_kind::scripted}, error)
                    .has_value());
    CHECK_FALSE(
        editor::create_project(
            {directory.path() / "nothing", directory.path() / "games", "Game", editor::project_kind::scripted}, error)
            .has_value());
    CHECK_FALSE(fs::exists(directory.path() / "games" / "game"));
}

TEST_CASE("project files: engine versions read one to three numbers")
{
    CHECK(editor::parse_engine_version("0.3") == editor::engine_version{0, 3, 0});
    CHECK(editor::parse_engine_version("1.2.3") == editor::engine_version{1, 2, 3});
    CHECK(editor::parse_engine_version("2") == editor::engine_version{2, 0, 0});
    CHECK_FALSE(editor::parse_engine_version("1.2.3.4").has_value());
    CHECK_FALSE(editor::parse_engine_version("v1").has_value());
    CHECK(editor::engine_version{0, 9, 9} < editor::engine_version{1, 0, 0});
    CHECK(editor::to_string({0, 1, 2}) == "0.1.2");
}

TEST_CASE("project files: a native project's engine is the one it finds beside it, against the editor's")
{
    const tests::temporary_directory directory;
    const editor::new_project_request request{
        make_template(directory.path()), directory.path(), "Game", editor::project_kind::native};
    std::string error;
    const std::optional<fs::path> file = editor::create_project(request, error);
    REQUIRE_MESSAGE(file.has_value(), error);
    const fs::path project = directory.path() / "game";

    // No engine of its own: it builds against the editor's.
    editor::project_engine engine = editor::find_project_engine(*file);
    CHECK(engine.native);
    CHECK(engine.cmake_project == project.lexically_normal());
    CHECK(engine.engine_directory.empty());
    CHECK(engine.minimum == editor::engine_version{0, 1, 0});
    CHECK(editor::check_project_engine(engine, {0, 1, 0}).result == editor::engine_compatibility::uses_editor_engine);
    CHECK(editor::check_project_engine(engine, {0, 0, 9}).result == editor::engine_compatibility::older_than_minimum);

    // An engine beside the parent directory, then one of its own, which wins.
    make_engine(directory.path() / "alpha", "0.1.0");
    engine = editor::find_project_engine(*file);
    CHECK(engine.engine_directory == (directory.path() / "alpha").lexically_normal());
    CHECK(editor::check_project_engine(engine, {0, 1, 0}).result == editor::engine_compatibility::compatible);
    make_engine(project / "alpha", "0.2.0");
    engine = editor::find_project_engine(*file);
    CHECK(engine.engine_directory == (project / "alpha").lexically_normal());
    CHECK(engine.pinned == editor::engine_version{0, 2, 0});
    const editor::engine_check check = editor::check_project_engine(engine, {0, 1, 0});
    CHECK(check.result == editor::engine_compatibility::different_version);
    CHECK(check.message.find("0.2.0") != std::string::npos);
}

TEST_CASE("project files: a native project without a CMake project is told apart")
{
    const tests::temporary_directory directory;
    const nlohmann::json project{
        {"format", "alphaengine.project"}, {"version", 1}, {"name", "Loose"}, {"modules", {"gameplay"}}};
    const fs::path file = write(directory.path(), "loose/project.json", project.dump());
    const editor::project_engine engine = editor::find_project_engine(file);
    CHECK(engine.native);
    CHECK(editor::check_project_engine(engine, {0, 1, 0}).result == editor::engine_compatibility::no_cmake_project);
}

TEST_CASE("project files: the editor starts again on another project with its other options")
{
    const editor::process_command command = editor::relaunch_command(
        "/opt/editor/AlphaEditor",
        {"--width", "640", "--project", "old", "--project=older", "--fail-on-error", "--projects"},
        "/games/new/project.json");
    CHECK(command.program == fs::path{"/opt/editor/AlphaEditor"});
    const std::vector<std::string> expected{
        "--width", "640", "--fail-on-error", "--projects", "--project", "/games/new/project.json"};
    CHECK(command.arguments == expected);
}

TEST_CASE("project files: the skipped game modules are named, and nothing is said when none were")
{
    CHECK(editor::describe_skipped_modules({}).empty());
    const std::string message = editor::describe_skipped_modules({"hello_world", "gameplay"});
    CHECK(message.find("hello_world, gameplay") != std::string::npos);
}
