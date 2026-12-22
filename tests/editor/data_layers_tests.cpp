// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
#endif

#include <assets/world_layout.hpp>
#include <core/vfs/vfs.hpp>
#include <editor/command_stack.hpp>
#include <editor/data_layers.hpp>
#include <editor/hidden_nodes.hpp>
#include <editor/scene_commands.hpp>
#include <editor/scene_files.hpp>
#include <rendering_engine/render_world.hpp>
#include <runtime/components/prefab_instance_component.hpp>
#include <runtime/components/world_object_component.hpp>
#include <runtime/node.hpp>
#include <runtime/scene.hpp>
#include <runtime/scene_manager.hpp>
#include <runtime/scene_serializer.hpp>
#include <tests/support/test_support.hpp>

namespace
{
    using assets::data_layer_state;
    using layers_ptr = std::shared_ptr<editor::world_layers>;

    constexpr const char* k_world = "worlds/town.world.json";
    constexpr const char* k_objects = "scenes/town.scene.json";

    // A world edited as one, of three layers, with a key this build does not know in the world and in a layer.
    constexpr const char* k_town = R"({
    "version": 2,
    "format": "alphaengine.world",
    "author": "someone",
    "objects": "scenes/town.scene.json",
    "grids": [{"name": "props", "cell_size": 10}],
    "data_layers": [
        {"name": "night", "initial_state": "unloaded", "colour": "blue"},
        {"name": "bridge", "initial_state": "activated"},
        {"name": "notes", "editor_only": true}
    ],
    "cells": []
})";

    // One written cell by cell: a cell with a part of the night's objects and one of those of both layers.
    constexpr const char* k_cells = R"({
    "format": "alphaengine.world",
    "version": 2,
    "grids": [{"name": "props", "cell_size": 10}],
    "data_layers": [{"name": "night"}, {"name": "event"}, {"name": "unused"}],
    "cells": [
        {"name": "a", "scene": "cells/a.scene.json", "bounds": {"min": [0, 0, 0], "max": [10, 10, 10]},
         "parts": [{"layers": "night", "scene": "cells/a_night.scene.json"},
                   {"layers": "night+event", "scene": "cells/a_both.scene.json"}]},
        {"name": "b", "bounds": {"min": [10, 0, 0], "max": [20, 10, 10]},
         "parts": [{"layers": "night", "scene": "cells/b_night.scene.json"}]}
    ]
})";

    // A content root mounted as the VFS root, with the scenes the editor sees. Its files are written a second apart, so
    // each write moves the file's time however coarse the file system's clock is.
    struct town_fixture
    {
        explicit town_fixture(const char* world_text = k_town)
        {
            REQUIRE(core::default_vfs().mount_count() == 0);
            core::default_vfs().mount_directory(content.path());
            write(k_world, world_text);
            layers = std::make_shared<editor::world_layers>(k_world);
            CHECK(layers->refresh());
            REQUIRE(layers->problem().empty());
            scenes.init();
            town = &scenes.load("town", runtime::load_mode::single);
            town->set_source_path(k_objects);
        }

        ~town_fixture()
        {
            history.clear();
            scenes.quit();
            core::default_vfs().unmount_all();
        }

        town_fixture(const town_fixture&) = delete;
        town_fixture& operator=(const town_fixture&) = delete;

        void write(std::string_view name, std::string_view text)
        {
            const std::filesystem::path file = content.write_file(name, text);
            written += std::chrono::seconds{1};
            std::filesystem::last_write_time(file, written);
        }

        // An object of the world, of the layers @p listed, ten metres from the last.
        runtime::node& object(const char* name, const std::string& listed)
        {
            runtime::node& made = town->create_node(name);
            made.transform.set_position({5.0 + 10.0 * static_cast<double>(town->root.children().size()), 5.0, 0.0});
            made.add_component(
                runtime::world_object_component{.grid = "props", .always_loaded = false, .data_layers = listed});
            return made;
        }

        // Saves the objects scene, one file per object, as the editor has it.
        void save_objects()
        {
            REQUIRE(editor::convert_scene(scenes, *town, runtime::scene_layout::split).has_value());
        }

        // Saves it again in the form it has.
        void save_scene()
        {
            REQUIRE(editor::save_scene_as(*town, k_objects));
        }

        std::uint64_t id(std::string_view name) const
        {
            const editor::layer_entry* entry = layers->find(name);
            REQUIRE(entry != nullptr);
            return entry->id;
        }

        editor::layer_save_report save_layers()
        {
            return editor::save_world_layers(content.path(), {layers});
        }

        std::string world_text() const
        {
            return tests::read_file(content.path() / k_world);
        }

        assets::world_layout world_on_disk() const
        {
            std::string error;
            const std::optional<assets::world_layout> layout = assets::parse_world_layout(world_text(), &error);
            CAPTURE(error);
            REQUIRE(layout.has_value());
            return *layout;
        }

        tests::temporary_directory content;
        std::filesystem::file_time_type written{std::filesystem::file_time_type::clock::now() - std::chrono::hours{1}};
        rendering_engine::render_world world;
        runtime::scene_manager scenes{world};
        runtime::scene* town{nullptr};
        layers_ptr layers;
        editor::command_stack history;
    };

    std::string layers_of(runtime::node& object)
    {
        const auto* placed = object.get_component<runtime::world_object_component>();
        return placed != nullptr ? placed->data_layers : "(no component)";
    }

    std::vector<std::string> names_in(const editor::world_layers& layers)
    {
        std::vector<std::string> names;
        for (const editor::layer_entry& each : layers.layers())
        {
            names.push_back(each.layer.name);
        }
        return names;
    }

    std::vector<std::string> names_in(const assets::world_layout& layout)
    {
        std::vector<std::string> names;
        for (const assets::world_data_layer& each : layout.data_layers)
        {
            names.push_back(each.name);
        }
        return names;
    }

    using names = std::vector<std::string>;
} // namespace

TEST_CASE("data layers: an object's list of layers is read as the partition reads it, and edited by name")
{
    CHECK(editor::listed_layers("").empty());
    CHECK(editor::listed_layers(" night , ,bridge down,night") == names{"night", "bridge down"});
    CHECK(editor::lists_layer("night, bridge", "bridge"));
    CHECK_FALSE(editor::lists_layer("night, bridge", "brid"));
    CHECK(editor::with_layer("", "night") == "night");
    CHECK(editor::with_layer("night, bridge", "event") == "night,bridge,event");
    CHECK(editor::with_layer("night, bridge", "night") == "night,bridge");
    CHECK(editor::without_layer("night, bridge", "night") == "bridge");
    CHECK(editor::without_layer("night", "night").empty());
    CHECK(editor::with_layer_renamed("night, bridge", "night", "dusk") == "dusk,bridge");
    CHECK(editor::with_layer_renamed("bridge", "night", "dusk") == "bridge");
}

TEST_CASE("data layers: a world file's layers are listed with their states, and read again only when it changes")
{
    town_fixture fixture;
    const std::vector<editor::layer_entry>& listed = fixture.layers->layers();
    REQUIRE(listed.size() == 3);
    CHECK(listed[0].layer.name == "night");
    CHECK(listed[0].layer.initial_state == data_layer_state::unloaded);
    CHECK_FALSE(listed[0].layer.editor_only);
    CHECK(listed[1].layer.initial_state == data_layer_state::activated);
    CHECK(listed[2].layer.editor_only);
    CHECK_FALSE(listed[0].hidden);
    CHECK(fixture.layers->objects() == k_objects);
    CHECK_FALSE(fixture.layers->modified());
    CHECK(fixture.layers->notice().empty());
    CHECK_FALSE(fixture.layers->refresh());

    // A file that cannot be read says so, and what was read stays.
    fixture.write(k_world, "{}");
    CHECK(fixture.layers->refresh());
    CHECK(fixture.layers->problem().find("is not a world") != std::string::npos);
    CHECK(fixture.layers->layers().size() == 3);
    std::string error;
    REQUIRE(fixture.history.execute(
        editor::make_layer_state_command(fixture.layers, fixture.id("night"), data_layer_state::loaded)));
    CHECK_FALSE(fixture.layers->save(error));
    CHECK(error.find("is not a world") != std::string::npos);
    CHECK(fixture.world_text() == "{}");
    fixture.write(k_world, k_town);
    CHECK(fixture.layers->refresh());
    CHECK(fixture.layers->problem().empty());
}

TEST_CASE("data layers: a layer's name has to be fit for the world file and for the files of its cells")
{
    town_fixture fixture;
    const editor::world_layers& layers = *fixture.layers;
    CHECK(layers.name_problem("bridge down").empty());
    CHECK_FALSE(layers.name_problem("").empty());
    CHECK_FALSE(layers.name_problem(" night 2").empty());
    CHECK_FALSE(layers.name_problem("night 2 ").empty());
    for (const char* reserved : {"a/b", "a\\b", "a.b", "a:b", "a+b", "a,b", "a*b", "a?b", "a<b", "a|b", "a\"b", "a\tb"})
    {
        CAPTURE(reserved);
        CHECK_FALSE(layers.name_problem(reserved).empty());
    }
    CHECK(layers.name_problem("night").find("already") != std::string::npos);
    CHECK(layers.name_problem("Night").find("already") != std::string::npos);
    // The layer being renamed may keep its name, but not change only its case: its cells' old files are the new ones
    // where case does not tell files apart.
    CHECK(layers.name_problem("night", fixture.id("night")).empty());
    CHECK(layers.name_problem("Night", fixture.id("night")).find("case alone") != std::string::npos);
    REQUIRE(fixture.history.execute(
        editor::make_rename_layer_command(fixture.layers, fixture.id("night"), "dusk", nullptr)));
    CHECK(layers.name_problem("Night").find("case alone") != std::string::npos);
    CHECK(layers.name_problem("night").empty());
}

TEST_CASE("data layers: names apart by case alone are one name, letters beyond ASCII included")
{
    town_fixture fixture;
    const editor::world_layers& layers = *fixture.layers;
    // "etage" with an acute accent on its first letter, small and capital, then with a grave one.
    const std::string small = "\xC3\xA9tage";
    const std::string capital = "\xC3\x89tage";
    const std::string grave = "\xC3\xA8tage";
    REQUIRE(fixture.history.execute(editor::make_add_layer_command(fixture.layers, {.name = small})));
    CHECK(layers.name_problem(capital).find("already") != std::string::npos);
    CHECK(layers.name_problem(grave).empty());
    // Greek and Cyrillic fold as well, and scripts without case are told apart.
    REQUIRE(fixture.history.execute(editor::make_add_layer_command(fixture.layers, {.name = "\xCE\xBD\xCF\x8D"})));
    CHECK_FALSE(layers.name_problem("\xCE\x9D\xCE\x8E").empty());
    REQUIRE(fixture.history.execute(editor::make_add_layer_command(fixture.layers, {.name = "\xE5\xA4\x9C"})));
    CHECK(layers.name_problem("\xE6\xA9\x8B").empty());

    // A rename to it would write the cells' files over the ones it then deletes.
    CHECK(fixture.save_layers().problems.empty());
    CHECK(layers.name_problem(capital, fixture.id(small)).find("case alone") != std::string::npos);
}

TEST_CASE("data layers: an undo that would change a name's case alone in the file is not saved")
{
    town_fixture fixture;
    fixture.object("lamp", "night");
    fixture.save_objects();
    const auto rename_and_save = [&fixture](const char* from, const char* to)
    {
        REQUIRE(fixture.history.execute(
            editor::make_rename_layer_command(fixture.layers, fixture.id(from), to, fixture.town)));
        fixture.save_scene();
        REQUIRE(fixture.save_layers().problems.empty());
    };
    rename_and_save("night", "dusk");
    rename_and_save("dusk", "Night");
    REQUIRE(fixture.history.undo());
    REQUIRE(fixture.history.undo());
    REQUIRE(fixture.layers->find("night") != nullptr);
    // Found before the objects are saved, and again by the save itself.
    CHECK(editor::scene_save_problem(*fixture.layers, *fixture.town, true).find("case alone") != std::string::npos);
    const std::string before = fixture.world_text();
    const editor::layer_save_report report = fixture.save_layers();
    REQUIRE(report.problems.size() == 1);
    CHECK(report.problems[0].find("case alone") != std::string::npos);
    CHECK(fixture.world_text() == before);
    CHECK(fixture.layers->modified());
}

TEST_CASE("data layers: a rename follows into the objects, as one edit that undoes")
{
    town_fixture fixture;
    runtime::node& lamp = fixture.object("lamp", "night");
    runtime::node& both = fixture.object("both", "bridge, night");
    runtime::node& plank = fixture.object("plank", "bridge");
    const std::uint64_t night = fixture.id("night");
    REQUIRE(fixture.history.execute(editor::make_rename_layer_command(fixture.layers, night, "dusk", fixture.town)));
    CHECK(fixture.history.undo_label() == "Rename data layer night (2 objects)");
    CHECK(names_in(*fixture.layers) == names{"dusk", "bridge", "notes"});
    CHECK(fixture.id("dusk") == night);
    CHECK(layers_of(lamp) == "dusk");
    CHECK(layers_of(both) == "bridge,dusk");
    CHECK(layers_of(plank) == "bridge");
    CHECK(fixture.layers->modified());
    // The world file waits for a save.
    CHECK(fixture.world_text() == k_town);

    REQUIRE(fixture.history.undo());
    CHECK(names_in(*fixture.layers) == names{"night", "bridge", "notes"});
    CHECK(layers_of(lamp) == "night");
    CHECK(layers_of(both) == "bridge, night");
    CHECK_FALSE(fixture.layers->modified());
    REQUIRE(fixture.history.redo());
    CHECK(layers_of(lamp) == "dusk");

    // A name another layer has is refused, with nothing half done.
    CHECK_FALSE(
        fixture.history.execute(editor::make_rename_layer_command(fixture.layers, night, "bridge", fixture.town)));
    CHECK(layers_of(lamp) == "dusk");
    CHECK(editor::make_rename_layer_command(fixture.layers, 0, "none", fixture.town) == nullptr);
}

TEST_CASE("data layers: removing a layer takes its objects out of it, and undoing puts both back")
{
    town_fixture fixture;
    runtime::node& lamp = fixture.object("lamp", "night");
    runtime::node& both = fixture.object("both", "bridge,night");
    fixture.layers->set_hidden(fixture.id("night"), true);
    REQUIRE(
        fixture.history.execute(editor::make_remove_layer_command(fixture.layers, fixture.id("night"), fixture.town)));
    CHECK(fixture.history.undo_label() == "Remove data layer night (2 objects)");
    CHECK(names_in(*fixture.layers) == names{"bridge", "notes"});
    CHECK(layers_of(lamp).empty());
    CHECK(layers_of(both) == "bridge");
    CHECK(editor::objects_to_hide(*fixture.town, *fixture.layers).empty());

    // It comes back where it was, as it was, hidden and all.
    REQUIRE(fixture.history.undo());
    CHECK(names_in(*fixture.layers) == names{"night", "bridge", "notes"});
    CHECK(layers_of(lamp) == "night");
    CHECK(layers_of(both) == "bridge,night");
    CHECK(fixture.layers->find("night")->hidden);
    CHECK_FALSE(fixture.layers->modified());

    // An object that is gone stops the whole edit, so none of the others is left behind.
    REQUIRE(fixture.history.redo());
    fixture.town->destroy_node(both);
    fixture.scenes.apply_deferred();
    CHECK_FALSE(fixture.history.undo());
    CHECK(names_in(*fixture.layers) == names{"bridge", "notes"});
    CHECK(layers_of(lamp).empty());
}

TEST_CASE("data layers: an added layer goes last, and its state and purpose are edits of their own")
{
    town_fixture fixture;
    REQUIRE(fixture.history.execute(editor::make_add_layer_command(
        fixture.layers, {.name = "event", .initial_state = data_layer_state::activated, .editor_only = false})));
    CHECK(names_in(*fixture.layers) == names{"night", "bridge", "notes", "event"});
    const std::uint64_t event = fixture.id("event");
    REQUIRE(fixture.history.execute(editor::make_layer_state_command(fixture.layers, event, data_layer_state::loaded)));
    REQUIRE(fixture.history.execute(editor::make_layer_editor_only_command(fixture.layers, event, true)));
    CHECK(fixture.layers->find(event)->layer.initial_state == data_layer_state::loaded);
    CHECK(fixture.layers->find(event)->layer.editor_only);
    REQUIRE(fixture.history.undo());
    CHECK_FALSE(fixture.layers->find(event)->layer.editor_only);
    CHECK(fixture.layers->find(event)->layer.initial_state == data_layer_state::loaded);
    REQUIRE(fixture.history.undo());
    REQUIRE(fixture.history.undo());
    CHECK(fixture.layers->find(event) == nullptr);
    CHECK_FALSE(fixture.layers->modified());
    // The layer of an edit undone past and made again is the same one, so what follows finds it.
    REQUIRE(fixture.history.redo());
    REQUIRE(fixture.history.redo());
    CHECK(fixture.layers->find(event)->layer.initial_state == data_layer_state::loaded);
    CHECK_FALSE(fixture.history.execute(editor::make_add_layer_command(fixture.layers, {.name = "event"})));
}

TEST_CASE("data layers: an object goes into a layer and comes out, with the component that says so")
{
    town_fixture fixture;
    runtime::node& crate = fixture.town->create_node("crate");
    runtime::node& lid = fixture.town->create_node("lid", &crate);
    CHECK(editor::object_of(lid) == &crate);
    CHECK(editor::object_of(crate) == &crate);
    CHECK(editor::object_of(fixture.town->root) == nullptr);

    REQUIRE(fixture.history.execute(editor::make_layer_membership_command(crate, "night", true)));
    CHECK(fixture.history.undo_label() == "Put crate in night");
    CHECK(layers_of(crate) == "night");
    REQUIRE(fixture.history.execute(editor::make_layer_membership_command(crate, "bridge", true)));
    CHECK(layers_of(crate) == "night,bridge");
    REQUIRE(fixture.history.execute(editor::make_layer_membership_command(crate, "night", false)));
    CHECK(fixture.history.undo_label() == "Take crate out of night");
    CHECK(layers_of(crate) == "bridge");
    REQUIRE(fixture.history.undo());
    REQUIRE(fixture.history.undo());
    REQUIRE(fixture.history.undo());
    CHECK(layers_of(crate) == "(no component)");
    REQUIRE(fixture.history.redo());
    CHECK(layers_of(crate) == "night");

    // What the partition would refuse, or never see, is told before it is done.
    CHECK(editor::membership_problem(crate).empty());
    crate.get_component<runtime::world_object_component>()->always_loaded = true;
    CHECK(editor::membership_problem(crate).find("always loaded") != std::string::npos);
    runtime::node& instance = fixture.town->create_node("instance");
    instance.add_component(runtime::prefab_instance_component{});
    CHECK(editor::membership_problem(instance).find("prefab") != std::string::npos);
}

TEST_CASE("data layers: the objects naming a layer are counted in the open scene and in its files")
{
    town_fixture fixture;
    fixture.object("lamp", "night");
    fixture.object("both", "bridge, night");
    fixture.object("lost", "fog");
    runtime::node& parent = fixture.town->create_node("parent");
    runtime::node& child = fixture.town->create_node("child", &parent);
    // Only an object's own node says where it streams.
    child.add_component(runtime::world_object_component{.grid = {}, .always_loaded = false, .data_layers = "night"});
    const std::map<std::string, std::size_t> expected{{"bridge", 1}, {"fog", 1}, {"night", 2}};
    CHECK(editor::count_layer_objects(*fixture.town) == expected);

    const std::filesystem::path scene = fixture.content.path() / k_objects;
    CHECK(editor::count_layer_objects_in_file(scene).empty());
    REQUIRE(editor::save_scene_as(*fixture.town, k_objects));
    CHECK(editor::count_layer_objects_in_file(scene) == expected);
    fixture.save_objects();
    CHECK(editor::count_layer_objects_in_file(scene) == expected);

    // The world finds its objects scene under the path it names, or the absolute one the Assets panel opens.
    CHECK(editor::open_objects_scene(fixture.scenes, nullptr, fixture.content.path(), k_objects) == fixture.town);
    fixture.town->set_source_path(scene);
    CHECK(editor::open_objects_scene(fixture.scenes, nullptr, fixture.content.path(), k_objects) == fixture.town);
    CHECK(editor::open_objects_scene(fixture.scenes, nullptr, fixture.content.path(), "scenes/other.scene.json") ==
          nullptr);
    CHECK(editor::open_objects_scene(fixture.scenes, nullptr, fixture.content.path(), "") == nullptr);

    // Those of a layer the world has not can be taken out of it.
    REQUIRE(fixture.history.execute(editor::make_clear_layer_command(*fixture.town, "fog")));
    CHECK(fixture.history.undo_label() == "Clear data layer fog (1 object)");
    CHECK_FALSE(editor::count_layer_objects(*fixture.town).contains("fog"));
    REQUIRE(fixture.history.undo());
    CHECK(editor::count_layer_objects(*fixture.town) == expected);
}

TEST_CASE("data layers: with the objects scene closed, a layer its files name is neither renamed nor removed")
{
    town_fixture fixture;
    fixture.object("lamp", "night");
    fixture.object("both", "bridge, night");
    fixture.save_objects();
    const std::filesystem::path root = fixture.content.path();
    const std::string problem = editor::closed_scene_problem(*fixture.layers, fixture.id("night"), nullptr, root);
    CHECK(problem.find("2 objects of scenes/town.scene.json are in the data layer 'night'") != std::string::npos);
    CHECK(editor::closed_scene_problem(*fixture.layers, fixture.id("bridge"), nullptr, root).find("1 object of") !=
          std::string::npos);
    CHECK(editor::closed_scene_problem(*fixture.layers, fixture.id("notes"), nullptr, root).empty());
    // Open, the scene's objects follow the edit.
    CHECK(editor::closed_scene_problem(*fixture.layers, fixture.id("night"), fixture.town, root).empty());
}

TEST_CASE("data layers: hiding a layer hides its objects, edits nothing and does not reach a save")
{
    town_fixture fixture;
    runtime::node& lamp = fixture.object("lamp", "night");
    runtime::node& both = fixture.object("both", "bridge,night");
    runtime::node& plank = fixture.object("plank", "bridge");
    runtime::node& crate = fixture.object("crate", "");
    fixture.save_objects();
    const auto files = [&fixture]
    {
        std::map<std::string, std::string> texts;
        for (const std::filesystem::directory_entry& entry :
             std::filesystem::recursive_directory_iterator{fixture.content.path()})
        {
            if (entry.is_regular_file())
            {
                texts[entry.path().string()] = tests::read_file(entry.path());
            }
        }
        return texts;
    };
    const std::map<std::string, std::string> before = files();
    REQUIRE(before.size() == 6);

    CHECK(editor::objects_to_hide(*fixture.town, *fixture.layers).empty());
    fixture.layers->set_hidden(fixture.id("night"), true);
    CHECK(fixture.layers->any_hidden());
    CHECK_FALSE(fixture.layers->modified());
    CHECK_FALSE(fixture.history.is_dirty());
    // An object of two layers is in only while both are.
    editor::hidden_nodes hidden;
    hidden.hide(editor::objects_to_hide(*fixture.town, *fixture.layers));
    CHECK_FALSE(lamp.is_active());
    CHECK_FALSE(both.is_active());
    CHECK(plank.is_active());
    CHECK(crate.is_active());

    // A save, as the editor makes one, writes the files as they were.
    hidden.lift();
    CHECK(editor::save_project_scenes(fixture.scenes, nullptr).failed == 0);
    CHECK(fixture.save_layers().problems.empty());
    CHECK(files() == before);

    // The hiding follows the layer through a rename, and ends with it.
    hidden.hide(editor::objects_to_hide(*fixture.town, *fixture.layers));
    hidden.lift();
    REQUIRE(fixture.history.execute(
        editor::make_rename_layer_command(fixture.layers, fixture.id("night"), "dusk", fixture.town)));
    CHECK(editor::objects_to_hide(*fixture.town, *fixture.layers) == std::vector<runtime::node*>{&lamp, &both});
    fixture.layers->set_hidden(fixture.id("dusk"), false);
    CHECK(editor::objects_to_hide(*fixture.town, *fixture.layers).empty());
}

TEST_CASE("data layers: a save writes the layers alone, and keeps what it does not know")
{
    town_fixture fixture;
    fixture.object("lamp", "night");
    fixture.save_objects();
    REQUIRE(fixture.history.execute(
        editor::make_layer_state_command(fixture.layers, fixture.id("night"), data_layer_state::loaded)));
    REQUIRE(
        fixture.history.execute(editor::make_layer_editor_only_command(fixture.layers, fixture.id("notes"), false)));
    REQUIRE(fixture.history.execute(editor::make_add_layer_command(
        fixture.layers, {.name = "event", .initial_state = data_layer_state::unloaded, .editor_only = true})));
    const editor::layer_save_report report = fixture.save_layers();
    CHECK(report.problems.empty());
    // No layer of the file changed its name, so its cells stand.
    CHECK(report.partitioned.empty());
    CHECK_FALSE(std::filesystem::exists(fixture.content.path() / "worlds/town.cells"));
    CHECK_FALSE(fixture.layers->modified());

    const assets::world_layout saved = fixture.world_on_disk();
    REQUIRE(names_in(saved) == names{"night", "bridge", "notes", "event"});
    CHECK(saved.data_layers[0].initial_state == data_layer_state::loaded);
    CHECK_FALSE(saved.data_layers[2].editor_only);
    CHECK(saved.data_layers[3].initial_state == data_layer_state::unloaded);
    CHECK(saved.data_layers[3].editor_only);
    const std::string text = fixture.world_text();
    CHECK(text.find("\"author\": \"someone\"") != std::string::npos);
    CHECK(text.find("\"colour\": \"blue\"") != std::string::npos);
    CHECK(text.find("\"version\"") < text.find("\"format\""));

    // The save is not news to the layers, and an undo past it is an edit to save again.
    fixture.layers->refresh();
    CHECK(fixture.layers->notice().empty());
    REQUIRE(fixture.history.undo());
    CHECK(fixture.layers->modified());
    CHECK(fixture.save_layers().problems.empty());
    CHECK(names_in(fixture.world_on_disk()) == names{"night", "bridge", "notes"});
}

TEST_CASE("data layers: a world of version 1 takes layers as one of version 2, and loses the list with the last one")
{
    town_fixture fixture{R"({"format": "alphaengine.world", "version": 1, "cell_size": 20, "cells": [
        {"name": "a", "scene": "a.scene.json", "bounds": {"min": [0, 0, 0], "max": [20, 20, 5]}}]})"};
    CHECK(fixture.layers->layers().empty());
    REQUIRE(fixture.history.execute(editor::make_add_layer_command(fixture.layers, {.name = "night"})));
    CHECK(fixture.save_layers().problems.empty());
    const assets::world_layout saved = fixture.world_on_disk();
    CHECK(names_in(saved) == names{"night"});
    CHECK(saved.cell_size == doctest::Approx(20.0f));
    CHECK(saved.cells.size() == 1);
    REQUIRE(fixture.history.undo());
    CHECK(fixture.save_layers().problems.empty());
    CHECK(fixture.world_text().find("data_layers") == std::string::npos);
    CHECK(fixture.world_on_disk().cells.size() == 1);
}

TEST_CASE("data layers: a rename or a removal partitions the world again as it is saved")
{
    town_fixture fixture;
    fixture.object("lamp", "night");
    fixture.object("plank", "bridge");
    fixture.save_objects();
    REQUIRE(fixture.history.execute(
        editor::make_rename_layer_command(fixture.layers, fixture.id("night"), "dusk", fixture.town)));
    REQUIRE(
        fixture.history.execute(editor::make_remove_layer_command(fixture.layers, fixture.id("bridge"), fixture.town)));
    REQUIRE(editor::save_scene_as(*fixture.town, k_objects));
    editor::layer_save_report report = fixture.save_layers();
    CHECK(report.problems.empty());
    CHECK(report.partitioned == names{k_world});
    assets::world_layout saved = fixture.world_on_disk();
    CHECK(names_in(saved) == names{"dusk", "notes"});
    REQUIRE(saved.cells.size() == 2);
    REQUIRE(saved.cells[0].parts.size() == 1);
    CHECK(saved.cells[0].parts[0].layers == "dusk");
    CHECK(saved.cells[1].parts.empty());
    CHECK_FALSE(saved.cells[1].scene.empty());

    // Undone past the save, both are edits to save again, and the world is as it was.
    REQUIRE(fixture.history.undo());
    REQUIRE(fixture.history.undo());
    CHECK(fixture.layers->modified());
    REQUIRE(editor::save_scene_as(*fixture.town, k_objects));
    CHECK(fixture.save_layers().problems.empty());
    saved = fixture.world_on_disk();
    CHECK(names_in(saved) == names{"night", "bridge", "notes"});
    REQUIRE(saved.cells.size() == 2);
    REQUIRE(saved.cells[1].parts.size() == 1);
    CHECK(saved.cells[1].parts[0].layers == "bridge");
}

TEST_CASE("data layers: a layer objects on disk still name is not taken from the world")
{
    town_fixture fixture;
    fixture.object("lamp", "night");
    fixture.save_objects();
    // Removed with the objects scene closed, as nothing named it then; someone put an object in it since.
    REQUIRE(fixture.history.execute(editor::make_remove_layer_command(fixture.layers, fixture.id("night"), nullptr)));
    const std::string before = fixture.world_text();
    const editor::layer_save_report report = fixture.save_layers();
    REQUIRE(report.problems.size() == 1);
    CHECK(report.problems[0].find("night") != std::string::npos);
    CHECK(report.partitioned == names{k_world});
    CHECK(fixture.world_text() == before);
    // The edit is still there to save or undo.
    CHECK(fixture.layers->modified());
    fixture.layers->refresh();
    CHECK(names_in(*fixture.layers) == names{"bridge", "notes"});
    REQUIRE(fixture.history.undo());
    CHECK_FALSE(fixture.layers->modified());
}

TEST_CASE("data layers: a world whose partition failed and whose file could not be put back is partitioned later")
{
    town_fixture fixture;
    fixture.object("lamp", "night");
    fixture.save_objects();
    REQUIRE(fixture.history.execute(
        editor::make_rename_layer_command(fixture.layers, fixture.id("night"), "dusk", fixture.town)));
    fixture.save_scene();
    // The disk goes with the partition: a directory in the world file's place keeps the file from being put back.
    std::string written;
    const editor::partition_world_fn failing =
        [&written](const std::filesystem::path& root, const std::string& world, std::string& error)
    {
        written = tests::read_file(root / world);
        std::filesystem::remove(root / world);
        std::filesystem::create_directory(root / world);
        error = "the disk is gone";
        return false;
    };
    const editor::layer_save_report report =
        editor::save_world_layers(fixture.content.path(), {fixture.layers}, failing);
    REQUIRE(report.problems.size() == 1);
    CHECK(report.problems[0].find("the disk is gone") != std::string::npos);
    CHECK(report.problems[0].find("could not be put back") != std::string::npos);
    CHECK(fixture.layers->modified());

    // The file holds the new names by then, so nothing but the partition is left to do, and it is done.
    std::filesystem::remove(fixture.content.path() / k_world);
    fixture.write(k_world, written);
    CHECK(names_in(fixture.world_on_disk()) == names{"dusk", "bridge", "notes"});
    fixture.layers->refresh();
    CHECK(fixture.layers->modified());
    const editor::layer_save_report again = fixture.save_layers();
    CHECK(again.problems.empty());
    CHECK(again.partitioned == names{k_world});
    CHECK_FALSE(fixture.layers->modified());
    const assets::world_layout saved = fixture.world_on_disk();
    REQUIRE(saved.cells.size() == 1);
    REQUIRE(saved.cells[0].parts.size() == 1);
    CHECK(saved.cells[0].parts[0].layers == "dusk");
}

TEST_CASE("data layers: a world that cannot be partitioned gets its file back, and the problem says what is where")
{
    town_fixture fixture;
    fixture.object("lamp", "night");
    fixture.save_objects();
    REQUIRE(fixture.history.execute(
        editor::make_rename_layer_command(fixture.layers, fixture.id("night"), "dusk", fixture.town)));
    fixture.save_scene();
    const std::string before = fixture.world_text();
    const editor::layer_save_report report =
        editor::save_world_layers(fixture.content.path(),
                                  {fixture.layers},
                                  [](const std::filesystem::path&, const std::string&, std::string& error)
                                  {
                                      error = "the disk is full";
                                      return false;
                                  });
    REQUIRE(report.problems.size() == 1);
    CHECK(report.problems[0].find("the disk is full") != std::string::npos);
    CHECK(report.problems[0].find("objects saved since they were edited name them as they are called now") !=
          std::string::npos);
    CHECK(fixture.world_text() == before);
    CHECK(fixture.layers->modified());

    // Both ways out it names: saving again, and undoing the edit and saving.
    CHECK(fixture.save_layers().problems.empty());
    CHECK(names_in(fixture.world_on_disk()) == names{"dusk", "bridge", "notes"});
    REQUIRE(fixture.history.undo());
    fixture.save_scene();
    CHECK(fixture.save_layers().problems.empty());
    CHECK(names_in(fixture.world_on_disk()) == names{"night", "bridge", "notes"});
    CHECK_FALSE(fixture.layers->modified());
}

#if !defined(_WIN32)
TEST_CASE("data layers: a cells directory the partition cannot list ends it as a failure, not as an exception")
{
    // Root reads every directory.
    if (geteuid() == 0)
    {
        return;
    }
    town_fixture fixture;
    fixture.object("lamp", "night");
    fixture.save_objects();
    std::string error;
    REQUIRE(editor::partition_world(fixture.content.path(), k_world, error));
    fixture.layers->refresh();
    const std::filesystem::path locked = fixture.content.path() / "worlds/town.cells/locked";
    std::filesystem::create_directory(locked);
    std::filesystem::permissions(locked, std::filesystem::perms::none);
    REQUIRE(fixture.history.execute(
        editor::make_rename_layer_command(fixture.layers, fixture.id("night"), "dusk", fixture.town)));
    fixture.save_scene();
    const std::string before = fixture.world_text();
    const editor::layer_save_report report = fixture.save_layers();
    std::filesystem::permissions(locked, std::filesystem::perms::owner_all);
    CHECK(report.problems.size() == 1);
    CHECK(fixture.world_text() == before);
    CHECK(fixture.layers->modified());
}
#endif

TEST_CASE("data layers: the world file is replaced whole, so a write cut short leaves the one there was")
{
    town_fixture fixture;
    // A second name of the file there was: a write into it would show there, one that replaces it does not.
    const std::filesystem::path file = fixture.content.path() / k_world;
    const std::filesystem::path second = fixture.content.path() / "second_name.json";
    std::filesystem::create_hard_link(file, second);
    REQUIRE(fixture.history.execute(
        editor::make_layer_state_command(fixture.layers, fixture.id("night"), data_layer_state::loaded)));
    CHECK(fixture.save_layers().problems.empty());
    CHECK(fixture.world_on_disk().data_layers[0].initial_state == data_layer_state::loaded);
    CHECK(tests::read_file(second) == k_town);
    // Nothing is left beside it.
    CHECK(std::distance(std::filesystem::directory_iterator{file.parent_path()}, {}) == 1);

    // Putting it back does the same.
    std::filesystem::remove(second);
    const std::string saved = fixture.world_text();
    std::filesystem::create_hard_link(file, second);
    std::string error;
    REQUIRE(fixture.layers->restore(error));
    CHECK(fixture.world_text() == k_town);
    CHECK(tests::read_file(second) == saved);

    // A file marked read-only is left alone, though replacing it would not ask. Windows marks it once no one may write.
    constexpr std::filesystem::perms writing = std::filesystem::perms::owner_write |
                                               std::filesystem::perms::group_write |
                                               std::filesystem::perms::others_write;
    std::filesystem::permissions(file, writing, std::filesystem::perm_options::remove);
    const editor::layer_save_report report = fixture.save_layers();
    std::filesystem::permissions(file, std::filesystem::perms::owner_write, std::filesystem::perm_options::add);
    REQUIRE(report.problems.size() == 1);
    CHECK(report.problems[0].find("read-only") != std::string::npos);
    CHECK(fixture.world_text() == k_town);
    CHECK(fixture.layers->modified());
    CHECK(fixture.save_layers().problems.empty());
}

TEST_CASE("data layers: a world file that is a link stays one, and the file it leads to is written")
{
    town_fixture fixture;
    const std::filesystem::path file = fixture.content.path() / k_world;
    const std::filesystem::path real = fixture.content.path() / "real.json";
    std::filesystem::rename(file, real);
    std::error_code refused;
    std::filesystem::create_symlink(real, file, refused);
    if (refused)
    {
        // Windows gives links to those it trusts with them.
        return;
    }
    REQUIRE(fixture.history.execute(
        editor::make_layer_state_command(fixture.layers, fixture.id("night"), data_layer_state::loaded)));
    CHECK(fixture.save_layers().problems.empty());
    CHECK(std::filesystem::is_symlink(file));
    CHECK(tests::read_file(real) == fixture.world_text());
    CHECK(tests::read_file(real) != k_town);
}

TEST_CASE("data layers: objects that keep the world from being partitioned are found before anything is saved")
{
    town_fixture fixture;
    fixture.object("lamp", "night");
    runtime::node& odd = fixture.object("odd", "");
    odd.get_component<runtime::world_object_component>()->grid = "gone";
    // With no layer's name changed a save partitions nothing for the layers, so there is nothing to find.
    CHECK(editor::scene_save_problem(*fixture.layers, *fixture.town, true).empty());
    REQUIRE(fixture.history.execute(
        editor::make_layer_state_command(fixture.layers, fixture.id("night"), data_layer_state::loaded)));
    CHECK(editor::scene_save_problem(*fixture.layers, *fixture.town, true).empty());

    REQUIRE(fixture.history.execute(
        editor::make_rename_layer_command(fixture.layers, fixture.id("night"), "dusk", fixture.town)));
    const std::string problem = editor::scene_save_problem(*fixture.layers, *fixture.town, true);
    CHECK(problem.find("'odd'") != std::string::npos);
    CHECK(problem.find("gone") != std::string::npos);
    CHECK(problem.find(k_objects) != std::string::npos);
    CHECK(problem.find(k_world) != std::string::npos);
    CHECK(fixture.world_text() == k_town);
    CHECK_FALSE(std::filesystem::exists(fixture.content.path() / k_objects));

    odd.get_component<runtime::world_object_component>()->grid = "props";
    CHECK(editor::scene_save_problem(*fixture.layers, *fixture.town, true).empty());
    // A scene of one file is one no world can be partitioned from.
    CHECK(editor::scene_save_problem(*fixture.layers, *fixture.town, false).find("one file per object") !=
          std::string::npos);
    fixture.save_objects();
    CHECK(fixture.save_layers().problems.empty());

    // An object put in a layer the world has not is one as well.
    fixture.object("stray", "fog");
    REQUIRE(fixture.history.execute(
        editor::make_rename_layer_command(fixture.layers, fixture.id("dusk"), "night", fixture.town)));
    CHECK(editor::scene_save_problem(*fixture.layers, *fixture.town, true).find("fog") != std::string::npos);
}

TEST_CASE("data layers: a layer given the same name here and on disk is one, with what each side changed of it")
{
    town_fixture fixture;
    fixture.layers->set_hidden(fixture.id("night"), true);
    REQUIRE(fixture.history.execute(
        editor::make_rename_layer_command(fixture.layers, fixture.id("night"), "dusk", nullptr)));
    REQUIRE(fixture.history.execute(editor::make_layer_editor_only_command(fixture.layers, fixture.id("dusk"), true)));
    std::string theirs = k_town;
    const std::string was = R"({"name": "night", "initial_state": "unloaded", "colour": "blue"})";
    theirs.replace(theirs.find(was), was.size(), R"({"name": "dusk", "initial_state": "activated", "colour": "red"})");
    fixture.write(k_world, theirs);
    CHECK(fixture.layers->refresh());
    CHECK(fixture.layers->notice().find("renamed 'night' to 'dusk'") != std::string::npos);
    REQUIRE(names_in(*fixture.layers) == names{"dusk", "bridge", "notes"});
    CHECK(fixture.layers->find("dusk")->layer.initial_state == data_layer_state::activated);
    CHECK(fixture.layers->find("dusk")->layer.editor_only);
    CHECK(fixture.layers->find("dusk")->hidden);
    CHECK_FALSE(fixture.layers->partition_due());
    CHECK(fixture.save_layers().problems.empty());
    CHECK(fixture.world_text().find("\"colour\": \"red\"") != std::string::npos);
    CHECK(fixture.world_on_disk().data_layers[0].initial_state == data_layer_state::activated);
    CHECK(fixture.world_on_disk().data_layers[0].editor_only);
}

TEST_CASE("data layers: a layer given the same name here and on disk keeps the state given here to both")
{
    town_fixture fixture;
    REQUIRE(fixture.history.execute(
        editor::make_rename_layer_command(fixture.layers, fixture.id("night"), "dusk", nullptr)));
    REQUIRE(fixture.history.execute(
        editor::make_layer_state_command(fixture.layers, fixture.id("dusk"), data_layer_state::loaded)));
    std::string theirs = k_town;
    const std::string was = R"({"name": "night", "initial_state": "unloaded")";
    theirs.replace(theirs.find(was), was.size(), R"({"name": "dusk", "initial_state": "activated")");
    fixture.write(k_world, theirs);
    CHECK(fixture.layers->refresh());
    CHECK(fixture.layers->find("dusk")->layer.initial_state == data_layer_state::loaded);
    CHECK(fixture.layers->modified());
}

TEST_CASE("data layers: the layers in another order on disk are said to be, and follow it")
{
    town_fixture fixture;
    std::string theirs = k_town;
    const std::string bridge = R"({"name": "bridge", "initial_state": "activated"},)";
    theirs.erase(theirs.find(bridge), bridge.size());
    theirs.insert(theirs.find(R"({"name": "night")"), bridge);
    fixture.write(k_world, theirs);
    CHECK(fixture.layers->refresh());
    CHECK(names_in(*fixture.layers) == names{"bridge", "night", "notes"});
    CHECK(fixture.layers->notice().find("(reordered)") != std::string::npos);
    CHECK_FALSE(fixture.layers->modified());
}

TEST_CASE("data layers: an edit of a layer that went on disk undoes and redoes, and so do those before it")
{
    town_fixture fixture;
    runtime::node& lamp = fixture.object("lamp", "");
    REQUIRE(fixture.history.execute(editor::make_active_command(lamp, false)));
    REQUIRE(fixture.history.execute(editor::make_add_layer_command(fixture.layers, {.name = "event"})));
    REQUIRE(fixture.history.execute(
        editor::make_layer_state_command(fixture.layers, fixture.id("event"), data_layer_state::loaded)));
    REQUIRE(fixture.history.execute(
        editor::make_rename_layer_command(fixture.layers, fixture.id("event"), "feast", fixture.town)));
    REQUIRE(fixture.save_layers().problems.empty());
    fixture.write(k_world, k_town);
    CHECK(fixture.layers->refresh());
    REQUIRE(fixture.layers->find("feast") == nullptr);

    // The rename, the state and the adding have nothing left to undo.
    REQUIRE(fixture.history.undo());
    REQUIRE(fixture.history.undo());
    REQUIRE(fixture.history.undo());
    CHECK(names_in(*fixture.layers) == names{"night", "bridge", "notes"});
    CHECK_FALSE(lamp.is_active());
    REQUIRE(fixture.history.undo());
    CHECK(lamp.is_active());

    // Made again, they make the layer again.
    REQUIRE(fixture.history.redo());
    REQUIRE(fixture.history.redo());
    REQUIRE(fixture.history.redo());
    REQUIRE(fixture.history.redo());
    REQUIRE(fixture.layers->find("feast") != nullptr);
}

TEST_CASE("data layers: an undo finds the layer someone gave the file under the name it puts back")
{
    town_fixture fixture;
    runtime::node& lamp = fixture.object("lamp", "night");
    const std::uint64_t night = fixture.id("night");
    const std::uint64_t notes = fixture.id("notes");
    fixture.save_objects();
    REQUIRE(fixture.history.execute(editor::make_layer_state_command(fixture.layers, night, data_layer_state::loaded)));
    REQUIRE(fixture.history.execute(editor::make_rename_layer_command(fixture.layers, night, "dusk", fixture.town)));
    REQUIRE(fixture.history.execute(editor::make_remove_layer_command(fixture.layers, notes, fixture.town)));
    fixture.save_scene();
    REQUIRE(fixture.save_layers().problems.empty());

    // Someone adds a night and notes of their own beside the dusk.
    std::string theirs = fixture.world_text();
    theirs.insert(theirs.find('{', theirs.find("\"data_layers\"")),
                  R"({"name": "night", "initial_state": "unloaded"}, {"name": "notes"}, )");
    fixture.write(k_world, theirs);
    CHECK(fixture.layers->refresh());
    REQUIRE(names_in(*fixture.layers) == names{"night", "notes", "dusk", "bridge"});

    // The notes are there already, and the dusk's objects go back to a night that is.
    REQUIRE(fixture.history.undo());
    CHECK(fixture.id("notes") == notes);
    CHECK_FALSE(fixture.layers->find("notes")->layer.editor_only);
    REQUIRE(fixture.history.undo());
    CHECK(names_in(*fixture.layers) == names{"night", "notes", "bridge"});
    CHECK(fixture.id("night") == night);
    CHECK(layers_of(lamp) == "night");
    REQUIRE(fixture.history.undo());
    CHECK_FALSE(fixture.history.can_undo());
    fixture.save_scene();
    CHECK(fixture.save_layers().problems.empty());
    CHECK(names_in(fixture.world_on_disk()) == names{"night", "notes", "bridge"});
}

TEST_CASE("data layers: what someone else changed in the file is taken in under the edits made here")
{
    town_fixture fixture;
    fixture.layers->set_hidden(fixture.id("bridge"), true);
    REQUIRE(fixture.history.execute(
        editor::make_rename_layer_command(fixture.layers, fixture.id("night"), "dusk", nullptr)));
    REQUIRE(fixture.history.execute(
        editor::make_layer_state_command(fixture.layers, fixture.id("dusk"), data_layer_state::loaded)));
    REQUIRE(fixture.history.execute(editor::make_add_layer_command(fixture.layers, {.name = "event"})));
    REQUIRE(fixture.history.execute(editor::make_remove_layer_command(fixture.layers, fixture.id("notes"), nullptr)));

    // They made the night activated and for editing alone, the bridge unloaded, notes a layer to ship, and added fog
    // and an event of their own.
    std::string theirs = k_town;
    theirs.replace(theirs.find("    \"data_layers\""),
                   theirs.find("    \"cells\"") - theirs.find("    \"data_layers\""),
                   R"(    "data_layers": [
        {"name": "fog", "initial_state": "loaded"},
        {"name": "bridge", "initial_state": "unloaded"},
        {"name": "event", "initial_state": "unloaded"},
        {"name": "night", "initial_state": "activated", "editor_only": true},
        {"name": "notes"}
    ],
)");
    fixture.write(k_world, theirs);
    CHECK(fixture.layers->refresh());
    CHECK(fixture.layers->notice().find("changed on disk") != std::string::npos);
    CHECK(fixture.layers->notice().find("added 'fog'") != std::string::npos);
    CHECK(fixture.layers->notice().find("is kept") != std::string::npos);
    CHECK(names_in(*fixture.layers) == names{"fog", "bridge", "event", "dusk"});
    CHECK(fixture.layers->find("bridge")->layer.initial_state == data_layer_state::unloaded);
    CHECK(fixture.layers->find("bridge")->hidden);
    CHECK(fixture.layers->find("event")->layer.initial_state == data_layer_state::activated);
    CHECK(fixture.layers->find("dusk")->layer.initial_state == data_layer_state::loaded);
    CHECK(fixture.layers->find("dusk")->layer.editor_only);

    // The edits still undo, onto what the file holds now.
    REQUIRE(fixture.history.undo());
    CHECK(fixture.layers->find("notes") != nullptr);
    REQUIRE(fixture.history.redo());
    std::string error;
    REQUIRE(fixture.layers->save(error));
    CHECK(fixture.layers->partition_due());
    CHECK(fixture.layers->notice().empty());
    CHECK(names_in(fixture.world_on_disk()) == names{"fog", "bridge", "event", "dusk"});
}

TEST_CASE("data layers: a change on disk just before a save is not written over")
{
    town_fixture fixture;
    REQUIRE(fixture.history.execute(
        editor::make_layer_state_command(fixture.layers, fixture.id("night"), data_layer_state::loaded)));
    std::string theirs = k_town;
    theirs.replace(theirs.find("\"someone\""), 9, "\"another\"");
    theirs.replace(theirs.find("{\"name\": \"notes\""), 0, "{\"name\": \"fog\"}, ");
    fixture.write(k_world, theirs);
    std::string error;
    REQUIRE(fixture.layers->save(error));
    CHECK(names_in(fixture.world_on_disk()) == names{"night", "bridge", "fog", "notes"});
    CHECK(fixture.world_on_disk().data_layers[0].initial_state == data_layer_state::loaded);
    CHECK(fixture.world_text().find("another") != std::string::npos);
}

TEST_CASE("data layers: a layer removed on disk goes, unless it was changed here")
{
    town_fixture fixture;
    runtime::node& lamp = fixture.object("lamp", "night");
    REQUIRE(fixture.history.execute(
        editor::make_layer_state_command(fixture.layers, fixture.id("night"), data_layer_state::loaded)));
    std::string theirs = k_town;
    theirs.replace(theirs.find("    \"data_layers\""),
                   theirs.find("    \"cells\"") - theirs.find("    \"data_layers\""),
                   "    \"data_layers\": [{\"name\": \"bridge\"}],\n");
    fixture.write(k_world, theirs);
    CHECK(fixture.layers->refresh());
    CHECK(names_in(*fixture.layers) == names{"bridge", "night"});
    CHECK(fixture.layers->notice().find("removed 'notes'") != std::string::npos);
    CHECK(layers_of(lamp) == "night");
    std::string error;
    REQUIRE(fixture.layers->save(error));
    CHECK(names_in(fixture.world_on_disk()) == names{"bridge", "night"});
}

TEST_CASE("data layers: a world written cell by cell keeps its parts under a layer's new name")
{
    town_fixture fixture{k_cells};
    CHECK(fixture.layers->objects().empty());
    CHECK(fixture.layers->removal_problem(fixture.id("unused")).empty());
    CHECK(fixture.layers->removal_problem(fixture.id("night")).find("2 cells have") != std::string::npos);
    CHECK(fixture.layers->removal_problem(fixture.id("event")).find("1 cell has") != std::string::npos);

    REQUIRE(fixture.history.execute(
        editor::make_rename_layer_command(fixture.layers, fixture.id("night"), "dusk", nullptr)));
    REQUIRE(fixture.history.execute(editor::make_remove_layer_command(fixture.layers, fixture.id("unused"), nullptr)));
    const editor::layer_save_report report = fixture.save_layers();
    CHECK(report.problems.empty());
    CHECK(report.partitioned.empty());
    const assets::world_layout saved = fixture.world_on_disk();
    CHECK(names_in(saved) == names{"dusk", "event"});
    REQUIRE(saved.cells.size() == 2);
    REQUIRE(saved.cells[0].parts.size() == 2);
    CHECK(saved.cells[0].parts[0].layers == "dusk");
    CHECK(saved.cells[0].parts[0].scene == "cells/a_night.scene.json");
    CHECK(saved.cells[0].parts[1].layers == "dusk+event");
    CHECK(saved.cells[1].parts[0].layers == "dusk");
    fixture.layers->refresh();
    CHECK(fixture.layers->removal_problem(fixture.id("dusk")).find("2 cells have") != std::string::npos);

    // Removed all the same, its parts keep the file from being written.
    REQUIRE(fixture.history.execute(editor::make_remove_layer_command(fixture.layers, fixture.id("event"), nullptr)));
    const std::string before = fixture.world_text();
    CHECK(fixture.save_layers().problems.size() == 1);
    CHECK(fixture.world_text() == before);
}
