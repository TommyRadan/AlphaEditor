// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <doctest/doctest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include <core/os/os.hpp>
#include <editor/build_plan.hpp>
#include <tests/support/test_support.hpp>

namespace
{
    namespace fs = std::filesystem;

#ifdef _WIN32
    constexpr const char* k_player = "AlphaPlayer.exe";
#else
    constexpr const char* k_player = "AlphaPlayer";
#endif

    // Writes @p relative (with its directories) under @p root holding @p text.
    fs::path write(const fs::path& root, const fs::path& relative, const std::string& text)
    {
        fs::create_directories((root / relative).parent_path());
        std::ofstream file{root / relative, std::ios::binary};
        file << text;
        return root / relative;
    }

    // A game repository under @p root: a CMake project, its content and one project, scripted or with a module.
    fs::path make_game(const fs::path& root, const std::string& project, bool native)
    {
        write(root, "CMakeLists.txt", "cmake_minimum_required(VERSION 3.25)\nproject(Game CXX)\n");
        write(root, "content/scenes/main.scene.json", "{}");
        nlohmann::json file{{"format", "alphaengine.project"},
                            {"version", 1},
                            {"name", project},
                            {"content_root", "../../content"},
                            {"startup_scene", "scenes/main.scene.json"}};
        if (native)
        {
            file["modules"] = nlohmann::json::array({"gameplay"});
        }
        return write(root, "projects/" + project + "/project.json", file.dump());
    }

    editor::build_tools tools_with_player(const fs::path& root)
    {
        write(root, std::string{"player/"} + k_player, "player");
        write(root, "player/project.json", "{}");
        write(root, "player/content/placeholder.txt", "");
        write(root, "player/libsupport.txt", "support");
        editor::build_tools tools;
        tools.cmake = ALPHAEDITOR_TEST_CMAKE;
        tools.cook = root / "tools" / "alpha_cook";
        tools.player = root / "player";
        return tools;
    }

    std::vector<editor::build_step::kind> kinds(const editor::build_plan& plan)
    {
        std::vector<editor::build_step::kind> result;
        for (const editor::build_step& step : plan.steps)
        {
            result.push_back(step.type);
        }
        return result;
    }

    bool has_argument(const editor::build_step& step, const std::string& argument)
    {
        return std::find(step.command.arguments.begin(), step.command.arguments.end(), argument) !=
               step.command.arguments.end();
    }
} // namespace

TEST_CASE("build plan: a scripted game is cooked beside a copy of the prebuilt player, then zipped")
{
    const tests::temporary_directory directory;
    const fs::path project = make_game(directory.path() / "game", "lua_game", false);
    editor::build_request request;
    request.project = project;
    request.output = directory.path() / "out" / "LuaGame";
    request.archive = true;
    editor::build_tools tools = tools_with_player(directory.path());
    tools.engine_content = directory.path() / "engine_content";

    std::string error;
    const std::optional<editor::build_plan> plan = editor::plan_build(request, tools, error);
    REQUIRE_MESSAGE(plan.has_value(), error);
    CHECK(plan->kind == editor::game_kind::scripted);
    CHECK(plan->name == "lua_game");
    using kind = editor::build_step::kind;
    CHECK(kinds(*plan) == std::vector<kind>{kind::clear_directory, kind::run, kind::copy_player, kind::run});

    const editor::build_step& cook = plan->steps[1];
    CHECK(cook.command.program == tools.cook);
    CHECK(has_argument(cook, "--archive"));
    CHECK(has_argument(cook, "--engine-content"));
    CHECK(cook.command.arguments.back() == core::os::path_to_utf8(request.output.lexically_normal()));

    const editor::build_step& zip = plan->steps[3];
    CHECK(zip.command.working_directory == request.output.parent_path());
    CHECK(has_argument(zip, "LuaGame"));
    CHECK(plan->package == directory.path() / "out" / "LuaGame.zip");
}

TEST_CASE("build plan: a native game is configured, built and installed through the CMake project above it")
{
    const tests::temporary_directory directory;
    const fs::path game = directory.path() / "game";
    const fs::path project = make_game(game, "native_game", true);
    editor::build_request request;
    request.project = project;
    request.output = directory.path() / "out" / "NativeGame";
    request.configuration = "Release";
    request.zip = false;
    request.cmake_arguments = {"-G", "Ninja"};

    std::string error;
    const std::optional<editor::build_plan> plan =
        editor::plan_build(request, tools_with_player(directory.path()), error);
    REQUIRE_MESSAGE(plan.has_value(), error);
    CHECK(plan->kind == editor::game_kind::native);
    using kind = editor::build_step::kind;
    CHECK(kinds(*plan) ==
          std::vector<kind>{kind::run, kind::run, kind::clear_directory, kind::run, kind::select_project});
    CHECK(plan->package.empty());

    const editor::build_step& configure = plan->steps[0];
    CHECK(has_argument(configure, core::os::path_to_utf8(game.lexically_normal())));
    CHECK(has_argument(configure, "-DCMAKE_BUILD_TYPE=Release"));
    CHECK(has_argument(configure, "Ninja"));
    // The build directory lies beside the output folder, never inside it: the folder is cleared.
    CHECK(has_argument(configure,
                       core::os::path_to_utf8((directory.path() / "out" / "NativeGame-build").lexically_normal())));
    CHECK(has_argument(plan->steps[3], "--prefix"));
    CHECK(plan->steps[4].project_name == "native_game");
}

TEST_CASE("build plan: a native game with no engine of its own is configured against the editor's")
{
    const tests::temporary_directory directory;
    const fs::path game = directory.path() / "game";
    editor::build_request request;
    request.project = make_game(game, "native_game", true);
    request.output = directory.path() / "out" / "NativeGame";
    request.zip = false;
    editor::build_tools tools = tools_with_player(directory.path());
    tools.engine_source = directory.path() / "editor_engine";
    const std::string engine_argument = "-DALPHAENGINE_DIR=" + core::os::path_to_utf8(tools.engine_source);

    std::string error;
    std::optional<editor::build_plan> plan = editor::plan_build(request, tools, error);
    REQUIRE_MESSAGE(plan.has_value(), error);
    CHECK(has_argument(plan->steps[0], engine_argument));

    // One the request names wins.
    request.cmake_arguments = {"-DALPHAENGINE_DIR=/elsewhere"};
    plan = editor::plan_build(request, tools, error);
    REQUIRE_MESSAGE(plan.has_value(), error);
    CHECK_FALSE(has_argument(plan->steps[0], engine_argument));
    CHECK(has_argument(plan->steps[0], "-DALPHAENGINE_DIR=/elsewhere"));

    // So does one beside the game's CMake project, which its own build finds.
    request.cmake_arguments.clear();
    write(game, "alpha/CMakeLists.txt", "project(AlphaEngine VERSION 0.1.0)\n");
    plan = editor::plan_build(request, tools, error);
    REQUIRE_MESSAGE(plan.has_value(), error);
    CHECK_FALSE(has_argument(plan->steps[0], engine_argument));
}

TEST_CASE("build plan: the CMake project is the first directory upward whose CMakeLists.txt declares a project")
{
    const tests::temporary_directory directory;
    const fs::path root = directory.path() / "game";
    make_game(root, "native_game", true);
    write(root, "src/CMakeLists.txt", "add_library(gameplay STATIC)\n");
    CHECK(editor::find_cmake_project(root / "projects" / "native_game") == root.lexically_normal());
    CHECK(editor::find_cmake_project(root / "src") == root.lexically_normal());
    CHECK_FALSE(editor::find_cmake_project(directory.path()).has_value());
}

TEST_CASE("build plan: what cannot be built is refused, with the reason")
{
    const tests::temporary_directory directory;
    const fs::path game = directory.path() / "game";
    const fs::path project = make_game(game, "lua_game", false);
    editor::build_tools tools = tools_with_player(directory.path());
    editor::build_request request;
    request.project = project;
    request.output = directory.path() / "out";
    std::string error;

    SUBCASE("a project that cannot be read")
    {
        request.project = directory.path() / "missing";
        CHECK_FALSE(editor::plan_build(request, tools, error).has_value());
    }
    SUBCASE("an output folder that holds the project")
    {
        request.output = game;
        CHECK_FALSE(editor::plan_build(request, tools, error).has_value());
    }
    SUBCASE("a scripted game with content shader variants, which the prebuilt player does not carry")
    {
        write(game, "projects/lua_game/variants.json", "{}");
        CHECK_FALSE(editor::plan_build(request, tools, error).has_value());
        CHECK(error.find("variants.json") != std::string::npos);
    }
    SUBCASE("a scripted game with no prebuilt player")
    {
        tools.player = directory.path() / "no_player";
        CHECK_FALSE(editor::plan_build(request, tools, error).has_value());
        CHECK(error.find("ALPHAEDITOR_BUILD_PLAYER") != std::string::npos);
    }
    SUBCASE("a native game with no CMake project")
    {
        const fs::path loose = directory.path() / "loose";
        nlohmann::json file{{"format", "alphaengine.project"},
                            {"version", 1},
                            {"name", "loose"},
                            {"modules", nlohmann::json::array({"gameplay"})}};
        request.project = write(loose, "project.json", file.dump());
        fs::create_directories(loose / "content");
        CHECK_FALSE(editor::plan_build(request, tools, error).has_value());
        CHECK(error.find("CMake") != std::string::npos);
    }
    CHECK_FALSE(error.empty());
}

TEST_CASE("build plan: the player is copied without its placeholder project, and a packaged project selected")
{
    const tests::temporary_directory directory;
    const editor::build_tools tools = tools_with_player(directory.path());
    const fs::path output = directory.path() / "out";
    write(output, "project.json", R"({"name":"cooked","content_root":"content"})");

    std::string error;
    REQUIRE_MESSAGE(editor::copy_player(tools.player, output, error), error);
    CHECK(fs::exists(output / k_player));
    CHECK(fs::exists(output / "libsupport.txt"));
    CHECK_FALSE(fs::exists(output / "content" / "placeholder.txt"));
    CHECK(tests::read_file(output / "project.json").find("cooked") != std::string::npos);

    write(output, "projects/second/project.json", R"({"name":"second","content_root":"../../content"})");
    REQUIRE_MESSAGE(editor::select_project(output, "second", error), error);
    const nlohmann::json selected = nlohmann::json::parse(tests::read_file(output / "project.json"));
    CHECK(selected["name"] == "second");
    CHECK(selected["content_root"] == "content");
    // A project the package does not carry is the one it runs already.
    CHECK(editor::select_project(output, "absent", error));
}

TEST_CASE("build plan: the runner carries out the steps in order, logs the tools' output and stops at a failure")
{
    const tests::temporary_directory directory;
    const editor::build_tools tools = tools_with_player(directory.path());
    const fs::path output = directory.path() / "out";

    editor::build_plan plan;
    plan.name = "game";
    editor::build_step clear;
    clear.type = editor::build_step::kind::clear_directory;
    clear.title = "clear";
    clear.path = output;
    editor::build_step echo;
    echo.title = "echo";
    echo.command = editor::process_command{ALPHAEDITOR_TEST_CMAKE, {"-E", "echo", "from the tool"}, {}};
    editor::build_step player;
    player.type = editor::build_step::kind::copy_player;
    player.title = "player";
    player.source = tools.player;
    player.path = output;
    plan.steps = {clear, echo, player};

    editor::build_runner runner{plan};
    CHECK(runner.run_to_end());
    CHECK(runner.current_step() == 3);
    CHECK(fs::exists(output / k_player));
    std::vector<std::string> log;
    runner.take_log(log);
    CHECK(std::find(log.begin(), log.end(), "from the tool") != log.end());
    CHECK(std::find(log.begin(), log.end(), "== echo") != log.end());

    editor::build_step failing;
    failing.title = "failing";
    failing.command = editor::process_command{ALPHAEDITOR_TEST_CMAKE, {"-E", "false"}, {}};
    plan.steps = {failing, echo};
    editor::build_runner broken{plan};
    CHECK_FALSE(broken.run_to_end());
    CHECK(broken.finished());
    CHECK(broken.current_step() == 0);
    log.clear();
    broken.take_log(log);
    CHECK(std::find(log.begin(), log.end(), "== echo") == log.end());
}
