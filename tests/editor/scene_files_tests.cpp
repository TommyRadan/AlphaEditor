// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include <assets/asset_database.hpp>
#include <assets/scene_objects.hpp>
#include <assets/world_layout.hpp>
#include <core/math/vec3.hpp>
#include <core/os/os.hpp>
#include <editor/command_stack.hpp>
#include <editor/scene_commands.hpp>
#include <editor/scene_files.hpp>
#include <rendering_engine/render_world.hpp>
#include <runtime/node.hpp>
#include <runtime/reflection.hpp>
#include <runtime/scene.hpp>
#include <runtime/scene_manager.hpp>
#include <runtime/scene_serializer.hpp>
#include <tests/support/test_support.hpp>

namespace
{
    struct scene_file_part
    {
        float weight{1.0f};
        std::string tag;
    };

    // The scenes the editor sees: the persistent one, a project scene and the editor's own.
    struct editing_fixture
    {
        editing_fixture()
        {
            scenes.init();
            level = &scenes.load("level", runtime::load_mode::single);
            editor_scene = &scenes.load("editor", runtime::load_mode::additive);
            trash = &editor_scene->create_node("trash");
            trash->set_active(false);
        }

        ~editing_fixture()
        {
            scenes.quit();
        }

        editing_fixture(const editing_fixture&) = delete;
        editing_fixture& operator=(const editing_fixture&) = delete;

        rendering_engine::render_world world;
        runtime::scene_manager scenes{world};
        runtime::scene* level{nullptr};
        runtime::scene* editor_scene{nullptr};
        runtime::node* trash{nullptr};
    };

    runtime::node* first_named(runtime::scene& scene, const char* name)
    {
        return scene.find(core::string_id{name});
    }

    // The object files of the split scene file @p scene, by name, with their text.
    std::map<std::string, std::string> object_files(const std::filesystem::path& scene)
    {
        std::map<std::string, std::string> files;
        std::error_code error;
        for (const std::filesystem::directory_entry& entry :
             std::filesystem::directory_iterator{assets::scene_objects_directory(scene), error})
        {
            files[core::os::path_to_utf8(entry.path().filename())] = tests::read_file(entry.path());
        }
        return files;
    }

    // The names of the object files in @p files whose text names the node @p name.
    std::vector<std::string> files_naming(const std::map<std::string, std::string>& files, const std::string& name)
    {
        std::vector<std::string> found;
        for (const auto& [file, text] : files)
        {
            if (text.find("\"name\": \"" + name + "\"") != std::string::npos)
            {
                found.push_back(file);
            }
        }
        return found;
    }

    // Sets the scene file @p scene and its object files back an hour, so a
    // check can tell the files a later save writes by their times.
    std::filesystem::file_time_type age_scene_files(const std::filesystem::path& scene)
    {
        const std::filesystem::file_time_type aged = std::filesystem::last_write_time(scene) - std::chrono::hours{1};
        std::filesystem::last_write_time(scene, aged);
        for (const std::filesystem::directory_entry& entry :
             std::filesystem::directory_iterator{assets::scene_objects_directory(scene)})
        {
            std::filesystem::last_write_time(entry.path(), aged);
        }
        return aged;
    }

    // A level of three objects, the crate with a child, saved to @p path as one file per object.
    runtime::scene& save_split_level(editing_fixture& fixture, const std::filesystem::path& path)
    {
        runtime::node& crate = fixture.level->create_node("crate");
        crate.add_component(scene_file_part{.weight = 4.0f, .tag = "wood"});
        fixture.level->create_node("lid", &crate);
        fixture.level->create_node("barrel");
        fixture.level->create_node("lamp");
        REQUIRE(editor::save_scene_as(*fixture.level, path));
        REQUIRE(editor::convert_scene(fixture.scenes, *fixture.level, runtime::scene_layout::split) ==
                std::optional<std::filesystem::path>{path});
        // Opened again, as the editor opens a split scene.
        runtime::scene* opened = editor::open_scene(fixture.scenes, path, fixture.editor_scene);
        REQUIRE(opened != nullptr);
        return *opened;
    }
} // namespace

REFLECT_TYPES()
{
    registry.register_component<scene_file_part>("test_scene_file_part")
        .field("weight", &scene_file_part::weight)
        .field("tag", &scene_file_part::tag);
}

TEST_CASE("scene files: the project scenes are every loaded scene but the persistent one and the editor's")
{
    editing_fixture fixture;
    runtime::scene& extra = fixture.scenes.load("extra", runtime::load_mode::additive);
    const std::vector<runtime::scene*> scenes = editor::project_scenes(fixture.scenes, fixture.editor_scene);
    CHECK(scenes == std::vector<runtime::scene*>{fixture.level, &extra});
}

TEST_CASE("scene files: a scene saved and opened again reads back the same document")
{
    tests::temporary_directory directory;
    const std::filesystem::path path = directory.path() / "level.scene.json";
    editing_fixture fixture;
    runtime::node& crate = fixture.level->create_node("crate");
    crate.transform.set_position(core::math::vec3{1.0f, 2.0f, 3.0f});
    crate.add_component(scene_file_part{.weight = 4.0f, .tag = "wood"});
    runtime::node& lid = fixture.level->create_node("lid", &crate);
    lid.set_active(false);

    REQUIRE(editor::save_scene_as(*fixture.level, path));
    CHECK(fixture.level->source_path() == path);
    const std::string saved = runtime::save_scene(*fixture.level).to_string();
    CHECK(tests::read_file(path) == saved);

    runtime::scene* opened = editor::open_scene(fixture.scenes, path, fixture.editor_scene);
    REQUIRE(opened != nullptr);
    CHECK(&fixture.scenes.active_scene() == opened);
    CHECK(runtime::save_scene(*opened).to_string() == saved);
    // The editor's scene stays through the open; the scene it replaced does not.
    CHECK(fixture.scenes.find("editor") == fixture.editor_scene);
    CHECK(editor::project_scenes(fixture.scenes, fixture.editor_scene) == std::vector<runtime::scene*>{opened});
    runtime::node* reopened = first_named(*opened, "crate");
    REQUIRE(reopened != nullptr);
    REQUIRE(reopened->get_component<scene_file_part>() != nullptr);
    CHECK(reopened->get_component<scene_file_part>()->tag == "wood");
}

TEST_CASE("scene files: a move undone and redone, saved and reloaded, persists")
{
    tests::temporary_directory directory;
    const std::filesystem::path path = directory.path() / "level.scene.json";
    editing_fixture fixture;
    runtime::node& crate = fixture.level->create_node("crate");
    REQUIRE(editor::save_scene_as(*fixture.level, path));

    editor::command_stack history;
    const editor::node_pose before = editor::pose_of(crate);
    editor::node_pose after = before;
    after.position = core::math::dvec3{5.0, 0.0, 0.0};
    editor::set_pose(crate, after);
    history.record(editor::make_pose_command(crate, before, after));
    history.mark_saved();
    history.undo();
    history.redo();
    CHECK_FALSE(history.is_dirty());

    const editor::save_report report = editor::save_project_scenes(fixture.scenes, fixture.editor_scene);
    CHECK(report.failed == 0);
    CHECK(report.saved == std::vector<std::filesystem::path>{path});

    runtime::scene* reloaded = editor::open_scene(fixture.scenes, path, fixture.editor_scene);
    REQUIRE(reloaded != nullptr);
    runtime::node* moved = first_named(*reloaded, "crate");
    REQUIRE(moved != nullptr);
    CHECK(moved->transform.get_position() == after.position);
}

TEST_CASE("scene files: a new scene replaces the project scenes and saves under scenes/ by its name")
{
    editing_fixture fixture;
    fixture.level->create_node("crate");
    runtime::scene& created = editor::new_scene(fixture.scenes, "untitled", fixture.editor_scene);
    CHECK(&fixture.scenes.active_scene() == &created);
    CHECK(created.root.children().empty());
    CHECK(editor::project_scenes(fixture.scenes, fixture.editor_scene) == std::vector<runtime::scene*>{&created});
    CHECK(runtime::default_scene_path(created, "untitled") == std::filesystem::path{"scenes/untitled.scene.json"});
}

TEST_CASE("scene files: a file that cannot be read opens nothing and unloads nothing")
{
    tests::temporary_directory directory;
    editing_fixture fixture;
    const tests::scoped_log_level quiet{core::logging::verbosity::fatal};
    CHECK(editor::open_scene(fixture.scenes, directory.path() / "missing.scene.json", fixture.editor_scene) == nullptr);
    CHECK(fixture.scenes.find("level") == fixture.level);
}

TEST_CASE("scene files: a split scene saved after one object changed rewrites only that object's file")
{
    tests::temporary_directory directory;
    const std::filesystem::path path = directory.path() / "level.scene.json";
    editing_fixture fixture;
    runtime::scene& level = save_split_level(fixture, path);
    CHECK(level.source_split());
    const std::map<std::string, std::string> before = object_files(path);
    REQUIRE(before.size() == 3);
    const std::vector<std::string> crate_file = files_naming(before, "crate");
    REQUIRE(crate_file.size() == 1);
    const std::filesystem::file_time_type aged = age_scene_files(path);

    // Moved through the history, as the gizmo or the Inspector moves it.
    runtime::node* crate = first_named(level, "crate");
    REQUIRE(crate != nullptr);
    editor::command_stack history;
    const editor::node_pose from = editor::pose_of(*crate);
    editor::node_pose to = from;
    to.position = core::math::dvec3{100000.25, 0.0, 0.0};
    editor::set_pose(*crate, to);
    history.record(editor::make_pose_command(*crate, from, to));

    const editor::save_report report = editor::save_project_scenes(fixture.scenes, fixture.editor_scene);
    CHECK(report.failed == 0);
    CHECK(report.saved == std::vector<std::filesystem::path>{path});
    const std::map<std::string, std::string> after = object_files(path);
    REQUIRE(after.size() == before.size());
    for (const auto& [file, text] : after)
    {
        CAPTURE(file);
        const bool edited = file == crate_file.front();
        CHECK((text != before.at(file)) == edited);
        CHECK((std::filesystem::last_write_time(assets::scene_objects_directory(path) / file) != aged) == edited);
    }
    CHECK(std::filesystem::last_write_time(path) == aged);

    runtime::scene* reloaded = editor::open_scene(fixture.scenes, path, fixture.editor_scene);
    REQUIRE(reloaded != nullptr);
    runtime::node* moved = first_named(*reloaded, "crate");
    REQUIRE(moved != nullptr);
    CHECK(moved->transform.get_position() == to.position);
    CHECK(moved->children().size() == 1);
}

TEST_CASE("scene files: a deleted object's file goes on save, and undoing the delete brings the same file back")
{
    tests::temporary_directory directory;
    const std::filesystem::path path = directory.path() / "level.scene.json";
    editing_fixture fixture;
    runtime::scene& level = save_split_level(fixture, path);
    const std::map<std::string, std::string> before = object_files(path);
    const std::vector<std::string> barrel_file = files_naming(before, "barrel");
    REQUIRE(barrel_file.size() == 1);

    runtime::node* barrel = first_named(level, "barrel");
    REQUIRE(barrel != nullptr);
    editor::command_stack history;
    REQUIRE(history.execute(editor::make_delete_command(*barrel, *fixture.trash)));
    CHECK(editor::save_project_scenes(fixture.scenes, fixture.editor_scene).failed == 0);
    std::map<std::string, std::string> deleted = before;
    deleted.erase(barrel_file.front());
    CHECK(object_files(path) == deleted);

    // The node comes back as it was, so it saves to the file it had.
    REQUIRE(history.undo());
    CHECK(editor::save_project_scenes(fixture.scenes, fixture.editor_scene).failed == 0);
    CHECK(object_files(path) == before);
}

TEST_CASE("scene files: a scene split into object files and joined again reads back the same")
{
    tests::temporary_directory directory;
    const std::filesystem::path path = directory.path() / "level.scene.json";
    editing_fixture fixture;
    runtime::scene& split = save_split_level(fixture, path);
    CHECK(assets::is_split_scene(tests::read_file(path)));
    const std::map<std::string, std::string> objects = object_files(path);
    CHECK(objects.size() == 3);
    const std::string document = runtime::save_scene(split).to_string();

    // Joined: one file holding every node, the object files and their directory gone.
    REQUIRE(editor::convert_scene(fixture.scenes, split, runtime::scene_layout::whole) ==
            std::optional<std::filesystem::path>{path});
    CHECK_FALSE(split.source_split());
    CHECK(split.source_path() == path);
    CHECK(tests::read_file(path) == document);
    CHECK_FALSE(std::filesystem::exists(assets::scene_objects_directory(path)));
    runtime::scene* joined = editor::open_scene(fixture.scenes, path, fixture.editor_scene);
    REQUIRE(joined != nullptr);
    CHECK_FALSE(joined->source_split());
    CHECK(runtime::save_scene(*joined).to_string() == document);
    runtime::node* crate = first_named(*joined, "crate");
    REQUIRE(crate != nullptr);
    REQUIRE(crate->get_component<scene_file_part>() != nullptr);
    CHECK(crate->get_component<scene_file_part>()->tag == "wood");

    // Split again: each object is written to the file it had.
    REQUIRE(editor::convert_scene(fixture.scenes, *joined, runtime::scene_layout::split) ==
            std::optional<std::filesystem::path>{path});
    CHECK(joined->source_split());
    CHECK(object_files(path) == objects);
    runtime::scene* resplit = editor::open_scene(fixture.scenes, path, fixture.editor_scene);
    REQUIRE(resplit != nullptr);
    CHECK(runtime::save_scene(*resplit).to_string() == document);
}

TEST_CASE("scene files: a split copy of the samples' showcase scene saves only the object edited")
{
    tests::temporary_directory directory;
    const std::filesystem::path path = directory.path() / "showcase.scene.json";
    std::filesystem::copy_file(
        std::filesystem::path{ALPHAEDITOR_TEST_SAMPLES_DIR} / "content" / "scenes" / "showcase.scene.json", path);
    editing_fixture fixture;
    // No script host runs here: the scenes' Lua behaviours keep their scripts unloaded, and say so.
    const tests::scoped_log_level quiet{core::logging::verbosity::fatal};
    runtime::scene* whole = editor::open_scene(fixture.scenes, path, fixture.editor_scene);
    REQUIRE(whole != nullptr);
    REQUIRE(editor::convert_scene(fixture.scenes, *whole, runtime::scene_layout::split) ==
            std::optional<std::filesystem::path>{path});
    runtime::scene* level = editor::open_scene(fixture.scenes, path, fixture.editor_scene);
    REQUIRE(level != nullptr);
    const std::map<std::string, std::string> before = object_files(path);
    CHECK(before.size() == level->root.children().size());
    const std::vector<std::string> edited_file = files_naming(before, "shadow_demo");
    REQUIRE(edited_file.size() == 1);
    const std::vector<std::string> camera_file = files_naming(before, "camera");
    REQUIRE(camera_file.size() == 1);
    CHECK(before.at(camera_file.front()).find("scripts/demo/fly_camera.lua") != std::string::npos);

    runtime::node* shadow_demo = first_named(*level, "shadow_demo");
    REQUIRE(shadow_demo != nullptr);
    editor::command_stack history;
    const editor::node_pose from = editor::pose_of(*shadow_demo);
    editor::node_pose to = from;
    to.position.y += 2.0;
    editor::set_pose(*shadow_demo, to);
    history.record(editor::make_pose_command(*shadow_demo, from, to));
    CHECK(editor::save_project_scenes(fixture.scenes, fixture.editor_scene).failed == 0);

    const std::map<std::string, std::string> after = object_files(path);
    REQUIRE(after.size() == before.size());
    for (const auto& [file, text] : after)
    {
        CAPTURE(file);
        CHECK((text != before.at(file)) == (file == edited_file.front()));
    }
}

TEST_CASE("scene files: a scene's object files are those a save writes, without being written")
{
    editing_fixture fixture;
    runtime::node& crate = fixture.level->create_node("crate");
    crate.transform.set_position(core::math::vec3{1.0f, 2.0f, 3.0f});
    fixture.level->create_node("lid", &crate);
    fixture.level->create_node("lamp");
    const std::vector<editor::object_file> unsaved = editor::object_files_of(*fixture.level);
    REQUIRE(unsaved.size() == fixture.level->root.children().size());
    CHECK(unsaved[0].file.name != unsaved[1].file.name);

    const tests::temporary_directory directory;
    fixture.level->set_source_path(directory.path() / "level.scene.json");
    REQUIRE(editor::convert_scene(fixture.scenes, *fixture.level, runtime::scene_layout::split).has_value());
    const std::vector<editor::object_file> files = editor::object_files_of(*fixture.level);
    REQUIRE(files.size() == unsaved.size());
    for (const editor::object_file& each : files)
    {
        CAPTURE(each.file.name);
        const std::filesystem::path written = directory.path() / "level.objects" / each.file.name;
        REQUIRE(std::filesystem::exists(written));
        const nlohmann::json made = nlohmann::json::parse(each.file.text);
        const nlohmann::json saved = nlohmann::json::parse(tests::read_file(written));
        CHECK(made.at("guid") == saved.at("guid"));
        CHECK(made.at("format") == saved.at("format"));
        CHECK(made.at("version") == saved.at("version"));
        CHECK(made.at("nodes") == saved.at("nodes"));
        CHECK(each.object->object_id().to_string() == made.at("guid").get<std::string>());
    }
}

TEST_CASE("scene files: a scene held back is not saved with the others")
{
    editing_fixture fixture;
    const tests::temporary_directory directory;
    fixture.level->set_source_path(directory.path() / "level.scene.json");
    runtime::scene& other = fixture.scenes.load("other", runtime::load_mode::additive);
    other.set_source_path(directory.path() / "other.scene.json");
    const editor::save_report report =
        editor::save_project_scenes(fixture.scenes, fixture.editor_scene, {fixture.level});
    CHECK(report.failed == 0);
    CHECK(report.saved == std::vector<std::filesystem::path>{directory.path() / "other.scene.json"});
    CHECK_FALSE(std::filesystem::exists(directory.path() / "level.scene.json"));
}

TEST_CASE("scene files: a file is named as the content has it, from the root on, and has no name outside it")
{
    const tests::temporary_directory content;
    const std::filesystem::path& root = content.path();
    CHECK(editor::content_name_of(root, root / "scenes" / "town.scene.json") == "scenes/town.scene.json");
    CHECK(editor::content_name_of(root, root / "worlds" / ".." / "scenes" / "town.scene.json") ==
          "scenes/town.scene.json");
    CHECK(editor::content_name_of(root, "scenes/./town.scene.json") == "scenes/town.scene.json");
    CHECK(editor::content_name_of(root, root.parent_path() / "town.scene.json").empty());
}

TEST_CASE("scene files: saving a world's objects scene partitions the world again, and no other")
{
    tests::temporary_directory content;
    const std::string objects_scene = R"({"format": "alphaengine.scene", "version": 4, "layout": "split"})";
    content.write_file("world/objects.scene.json", objects_scene);
    content.write_file("world/objects.objects/abcdef00000000000000000000000001.object.json",
                       R"({"format": "alphaengine.scene.object", "version": 4,
        "guid": "abcdef00000000000000000000000001", "order": 1, "nodes": [
        {"id": 1, "name": "crate", "parent": null, "active": true,
         "transform": {"position": [15, 5, 0], "rotation": [1, 0, 0, 0], "scale": [1, 1, 1]}}]})");
    content.write_file("world/main.world.json", R"({"format": "alphaengine.world", "version": 2,
        "objects": "world/objects.scene.json", "grids": [{"name": "props", "cell_size": 10}], "cells": []})");
    content.write_file("other/other.scene.json", objects_scene);
    assets::asset_database database{content.path()};
    database.scan();

    // Saving another scene leaves the world as it is, as does a file of that name outside the content.
    CHECK(editor::partition_worlds_of(database, {"other/other.scene.json"}).empty());
    CHECK(editor::partition_worlds_of(database, {content.path().parent_path() / "world/objects.scene.json"}).empty());
    CHECK_FALSE(std::filesystem::exists(content.path() / "world/main.cells"));

    // Nor is a world partitioned again whose partition is done already.
    CHECK(editor::partition_worlds_of(database, {"world/objects.scene.json"}, {"world/main.world.json"}).empty());

    // Saving its objects partitions it.
    const std::vector<std::string> partitioned = editor::partition_worlds_of(database, {"world/objects.scene.json"});
    CHECK(partitioned == std::vector<std::string>{"world/main.world.json"});
    const std::optional<assets::world_layout> layout =
        assets::parse_world_layout(tests::read_file(content.path() / "world/main.world.json"));
    REQUIRE(layout.has_value());
    REQUIRE(layout->cells.size() == 1);
    CHECK(layout->cells[0].name == "props_1_0");
    CHECK(std::filesystem::exists(content.path() / "world/main.cells/props_1_0.scene.json"));

    // As does saving it by its absolute path, as a scene opened from the Assets panel saves.
    std::filesystem::remove_all(content.path() / "world/main.cells");
    CHECK(editor::partition_worlds_of(database, {content.path() / "world" / "objects.scene.json"}) ==
          std::vector<std::string>{"world/main.world.json"});
    CHECK(std::filesystem::exists(content.path() / "world/main.cells/props_1_0.scene.json"));

    // A second world over the same objects that cannot be partitioned with them says why, and keeps no other from it.
    content.write_file("world/first.world.json", R"({"format": "alphaengine.world", "version": 2,
        "objects": "world/objects.scene.json", "grids": [{"name": "no.name", "cell_size": 10}], "cells": []})");
    database.scan();
    std::vector<std::string> problems;
    CHECK(editor::partition_worlds_of(database, {"world/objects.scene.json"}, {}, &problems) ==
          std::vector<std::string>{"world/main.world.json"});
    REQUIRE(problems.size() == 1);
    CHECK(problems[0].find("world/first.world.json") != std::string::npos);
    CHECK(problems[0].find("no.name") != std::string::npos);
}
