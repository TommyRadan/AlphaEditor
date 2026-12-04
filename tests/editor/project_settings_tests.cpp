// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <doctest/doctest.h>

#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include <app/project.hpp>
#include <core/settings_sources.hpp>
#include <editor/project_settings.hpp>
#include <tests/support/test_support.hpp>

namespace
{
    constexpr const char* k_project = R"({
    "format": "alphaengine.project",
    "version": 1,
    "name": "Game",
    "startup_scene": "scenes/main.scene.json",
    "modules": ["gameplay"],
    "settings": {"window": {"title": "Game", "width": 800}, "audio": {"volume": 0.5}},
    "comment": "kept"
})";
} // namespace

TEST_CASE("project settings: a project file reads into its fields and writes back with its other keys kept")
{
    const tests::temporary_directory directory;
    const std::filesystem::path file = directory.write_file("project.json", k_project);
    std::string error;
    std::optional<editor::project_document> document = editor::read_project_document(file, error);
    REQUIRE_MESSAGE(document.has_value(), error);
    CHECK(document->name == "Game");
    CHECK(document->content_root.empty());
    CHECK(document->startup_scene == "scenes/main.scene.json");
    CHECK(document->modules == std::vector<std::string>{"gameplay"});
    CHECK(document->module_libraries.empty());

    document->name = "Better Game";
    document->modules.clear();
    document->module_libraries = {"Gameplay"};
    document->content_root = "assets";
    REQUIRE(editor::write_project_document(file, *document, error));

    const nlohmann::ordered_json written = nlohmann::ordered_json::parse(tests::read_file(file));
    CHECK(written["name"] == "Better Game");
    CHECK_FALSE(written.contains("modules"));
    CHECK(written["module_libraries"] == nlohmann::ordered_json::array({"Gameplay"}));
    CHECK(written["comment"] == "kept");
    // The keys it had stay where they were.
    std::vector<std::string> keys;
    for (const auto& [key, value] : written.items())
    {
        keys.push_back(key);
    }
    CHECK(keys.front() == "format");
    CHECK(keys[2] == "name");

    // The engine reads what the window writes.
    const std::optional<app::project> project = app::read_project(file, error);
    REQUIRE_MESSAGE(project.has_value(), error);
    CHECK(project->name == "Better Game");
    CHECK(project->module_libraries == std::vector<std::string>{"Gameplay"});
}

TEST_CASE("project settings: what is not a project, or a project without a name, is refused")
{
    const tests::temporary_directory directory;
    std::string error;
    CHECK_FALSE(editor::read_project_document(directory.path() / "missing.json", error).has_value());
    CHECK_FALSE(
        editor::read_project_document(directory.write_file("other.json", R"({"format": "x"})"), error).has_value());
    std::optional<editor::project_document> document =
        editor::read_project_document(directory.write_file("project.json", k_project), error);
    REQUIRE(document.has_value());
    document->name.clear();
    CHECK_FALSE(editor::write_project_document(directory.path() / "project.json", *document, error));
    CHECK(error.find("name") != std::string::npos);
}

TEST_CASE("project settings: the default settings list flattened, and are set and removed by dotted key")
{
    nlohmann::ordered_json settings = nlohmann::ordered_json::parse(R"({"window": {"title": "Game", "width": 800}})");
    using entry = std::pair<std::string, nlohmann::ordered_json>;
    CHECK(editor::flatten_project_settings(settings) ==
          std::vector<entry>{{"window.title", "Game"}, {"window.width", 800}});

    CHECK(editor::set_project_setting(settings, "graphics.vsync", true));
    CHECK(editor::set_project_setting(settings, "window.width", 1280));
    CHECK(settings["graphics"]["vsync"] == true);
    CHECK(settings["window"]["width"] == 1280);
    CHECK_FALSE(editor::set_project_setting(settings, "window.width.deeper", 1));
    CHECK_FALSE(editor::set_project_setting(settings, "window..title", 1));
    CHECK_FALSE(editor::set_project_setting(settings, "", 1));

    CHECK(editor::remove_project_setting(settings, "graphics.vsync"));
    CHECK_FALSE(settings.contains("graphics"));
    CHECK_FALSE(editor::remove_project_setting(settings, "graphics.vsync"));
    CHECK(editor::remove_project_setting(settings, "window.title"));
    CHECK(settings["window"].size() == 1);
}

TEST_CASE("project settings: a typed value is a flag, a number, JSON or else text")
{
    CHECK(editor::parse_project_setting_value("true") == true);
    CHECK(editor::parse_project_setting_value("12") == 12);
    CHECK(editor::parse_project_setting_value("0.25") == 0.25);
    CHECK(editor::parse_project_setting_value("\"12\"") == "12");
    CHECK(editor::parse_project_setting_value("My Game") == "My Game");
    CHECK(editor::parse_project_setting_value("[1, 2]") == "[1, 2]");
    CHECK(editor::format_project_setting_value("My Game") == "My Game");
    CHECK(editor::format_project_setting_value(0.5) == "0.5");
    CHECK(editor::format_project_setting_value(true) == "true");
}

TEST_CASE("project settings: each setting lists what is in effect, its layer, and what the project sets")
{
    core::settings_sources sources;
    sources.add("window", "width", 1280);
    sources.add("window", "title", "AlphaEngine");
    sources.add("audio", "volume", 1.0);
    sources.record("window", "title", core::settings_layer::project, "Game");
    sources.record("window", "width", core::settings_layer::project, 800);
    sources.record("window", "width", core::settings_layer::command_line, 640);

    const nlohmann::ordered_json project = nlohmann::ordered_json::parse(
        R"({"window": {"title": "Better Game", "width": 800}, "input": {"bindings": 1}})");
    const std::vector<editor::settings_row> rows = editor::settings_rows(sources, project);
    REQUIRE(rows.size() == 4);

    // The project sets it, and the command line gave the value in effect.
    CHECK(rows[0].key == "window.width");
    CHECK(rows[0].registered);
    CHECK(rows[0].effective == 640);
    CHECK(rows[0].layer == core::settings_layer::command_line);
    CHECK(rows[0].layers.size() == 3);
    REQUIRE(rows[0].project.has_value());
    CHECK(*rows[0].project == 800);
    CHECK(rows[0].overridden);

    // The project sets it, and its edited value differs from what the engine read at start.
    CHECK(rows[1].key == "window.title");
    CHECK(rows[1].effective == "Game");
    CHECK(rows[1].layer == core::settings_layer::project);
    CHECK(*rows[1].project == "Better Game");
    CHECK_FALSE(rows[1].overridden);

    // Neither sets it.
    CHECK(rows[2].key == "audio.volume");
    CHECK(rows[2].layer == core::settings_layer::compiled_default);
    CHECK_FALSE(rows[2].project.has_value());

    // A key only the project names.
    CHECK(rows[3].key == "input.bindings");
    CHECK_FALSE(rows[3].registered);
    CHECK(*rows[3].project == 1);
}
