// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <assets/asset_database.hpp>
#include <assets/color.hpp>
#include <assets/hlod_build.hpp>
#include <assets/image.hpp>
#include <assets/mesh_data.hpp>
#include <assets/mesh_generators.hpp>
#include <assets/scene_objects.hpp>
#include <assets/terrain.hpp>
#include <assets/world_layout.hpp>
#include <assets/world_partition.hpp>
#include <core/job_pool.hpp>
#include <core/vfs/vfs.hpp>
#include <editor/command_stack.hpp>
#include <editor/hidden_nodes.hpp>
#include <editor/hlod_preview.hpp>
#include <editor/scene_commands.hpp>
#include <editor/scene_files.hpp>
#include <rendering_engine/render_world.hpp>
#include <runtime/components/placeholder_component.hpp>
#include <runtime/components/world_object_component.hpp>
#include <runtime/node.hpp>
#include <runtime/scene.hpp>
#include <runtime/scene_manager.hpp>
#include <tests/support/test_support.hpp>

namespace
{
    using stage = editor::hlod_preview::stage;

    constexpr const char* k_world = "worlds/town.world.json";
    constexpr const char* k_objects = "scenes/town.scene.json";
    constexpr const char* k_town = R"({
    "format": "alphaengine.world", "version": 2, "objects": "scenes/town.scene.json",
    "grids": [{"name": "props", "cell_size": 10}],
    "data_layers": [{"name": "night", "initial_state": "activated"}], "cells": []})";

    std::string sphere_key(unsigned int stacks)
    {
        return assets::mesh_generators::cache_key(assets::mesh_generators::sphere{.stacks = stacks, .slices = 16});
    }

    // A component as a scene file holds it, parked on the node as a load without a renderer parks it: a mesh component
    // needs a device.
    void park(runtime::node& node, std::string entry)
    {
        runtime::placeholder_component parked;
        parked.entries.push_back({0, std::move(entry)});
        node.add_component(std::move(parked));
    }

    std::string mesh_entry(const std::string& reference)
    {
        return R"({"type":"mesh","fields":{"mesh":")" + reference +
               R"(","material":{"type":"standard","fields":{"base_color":[0.8,0.4,0.2,1]}}}})";
    }

    // A town of ten-metre cells: a house and a shed in the first with a lamp of the night's, a tower in the next.
    struct preview_fixture
    {
        explicit preview_fixture(const char* world_text = k_town)
        {
            REQUIRE(core::default_vfs().mount_count() == 0);
            core::default_vfs().mount_directory(content.path());
            content.write_file(k_world, world_text);
            std::string error;
            const std::optional<assets::world_layout> read = assets::parse_world_layout(world_text, &error);
            REQUIRE_MESSAGE(read.has_value(), error);
            layout = *read;
            files.root = content.path();
            scenes.init();
            town = &scenes.load("town", runtime::load_mode::single);
            town->set_source_path(k_objects);
            house = &object("house", 3.0, 5.0, 12);
            shed = &object("shed", 7.0, 5.0, 8);
            lamp = &object("lamp", 5.0, 2.0, 6, "night");
            tower = &object("tower", 15.0, 5.0, 10);
        }

        ~preview_fixture()
        {
            history.clear();
            scenes.quit();
            core::default_vfs().unmount_all();
        }

        preview_fixture(const preview_fixture&) = delete;
        preview_fixture& operator=(const preview_fixture&) = delete;

        runtime::node& object(const char* name, double x, double y, unsigned int stacks, const std::string& listed = {})
        {
            runtime::node& made = town->create_node(name);
            made.transform.set_position({x, y, 0.0});
            made.add_component(
                runtime::world_object_component{.grid = "props", .always_loaded = false, .data_layers = listed});
            if (stacks != 0)
            {
                park(made, mesh_entry(sphere_key(stacks)));
            }
            return made;
        }

        editor::hlod_source source(const std::string& cell = "props_0_0")
        {
            return editor::make_hlod_source(*town, hidden, layout, assets::world_cell{.name = cell}, files);
        }

        // Asks for the preview of @p cell, its job left for run_jobs.
        void ask(const std::string& cell = "props_0_0")
        {
            preview.build(k_world, *town, source(cell), history.state(), dispatcher());
        }

        editor::hlod_preview::dispatcher dispatcher()
        {
            return [this](std::function<void()> job) { jobs.push_back(std::move(job)); };
        }

        void run_jobs()
        {
            for (const std::function<void()>& job : std::exchange(jobs, {}))
            {
                job();
            }
        }

        // What the editor does at the end of a frame.
        void frame()
        {
            preview.update(town, &layout, history.state(), hidden);
            hidden.hide(preview.objects_to_hide());
        }

        // Asks for the first cell's HLOD and shows it.
        void show(const std::string& cell = "props_0_0")
        {
            ask(cell);
            run_jobs();
            frame();
            REQUIRE_MESSAGE(preview.state() == stage::shown, preview.message());
        }

        void edit(std::unique_ptr<editor::command> made)
        {
            hidden.lift();
            REQUIRE(made != nullptr);
            REQUIRE(history.execute(std::move(made)));
        }

        void move(runtime::node& node, double x, double y)
        {
            const editor::node_pose before = editor::pose_of(node);
            editor::node_pose after = before;
            after.position = {x, y, 0.0};
            edit(editor::make_pose_command(node, before, after));
        }

        tests::temporary_directory content;
        rendering_engine::render_world world;
        runtime::scene_manager scenes{world};
        assets::world_layout layout;
        editor::content_files files;
        editor::hidden_nodes hidden;
        editor::command_stack history;
        std::vector<std::function<void()>> jobs;
        editor::hlod_preview preview;
        runtime::scene* town{nullptr};
        runtime::node* house{nullptr};
        runtime::node* shed{nullptr};
        runtime::node* lamp{nullptr};
        runtime::node* tower{nullptr};
    };

    // The loaders of a cook over the content at @p root, for scenes of procedural meshes.
    struct cook_loaders
    {
        explicit cook_loaders(std::filesystem::path content) : root{std::move(content)} {}

        assets::hlod_loaders loaders()
        {
            return assets::hlod_loaders{
                .mesh = assets::content_mesh_loader(root),
                .texture = [](const std::string&, const std::string&) -> const assets::image* { return nullptr; },
                .file = [this](const std::string& path, const std::string&) -> const std::vector<std::byte>*
                {
                    const std::string text = tests::read_file(root / path);
                    std::vector<std::byte>& bytes = read[path];
                    bytes.resize(text.size());
                    std::transform(
                        text.begin(), text.end(), bytes.begin(), [](char c) { return static_cast<std::byte>(c); });
                    return bytes.empty() ? nullptr : &bytes;
                }};
        }

        std::filesystem::path root;
        std::map<std::string, std::vector<std::byte>> read;
    };

    // The HLOD a cook makes of @p cell once the objects are saved and the world partitioned with them.
    std::optional<assets::cell_hlod> cooked_hlod(preview_fixture& fixture, const std::string& cell)
    {
        fixture.hidden.lift();
        REQUIRE(editor::convert_scene(fixture.scenes, *fixture.town, runtime::scene_layout::split).has_value());
        std::string error;
        REQUIRE_MESSAGE(assets::partition_world_file(fixture.content.path(), k_world, {}, &error), error);
        const std::optional<std::string> scene =
            assets::read_scene_source(fixture.content.path() / "worlds/town.cells" / (cell + ".scene.json"), &error);
        REQUIRE_MESSAGE(scene.has_value(), error);
        cook_loaders cook{fixture.content.path()};
        std::optional<assets::cell_hlod> hlod =
            assets::build_textured_cell_hlod(*scene, cook.loaders(), {}, {}, &error);
        REQUIRE_MESSAGE(error.empty(), error);
        return hlod;
    }

    void check_same(const std::optional<assets::cell_hlod>& built, const std::optional<assets::cell_hlod>& cooked)
    {
        REQUIRE(built.has_value());
        REQUIRE(cooked.has_value());
        CHECK_FALSE(built->mesh.indices.empty());
        CHECK(built->mesh.vertex_bytes == cooked->mesh.vertex_bytes);
        CHECK(built->mesh.indices == cooked->mesh.indices);
        CHECK(built->source_triangles == cooked->source_triangles);
        CHECK(built->tile_triangles == cooked->tile_triangles);
        CHECK(built->base_color.x == cooked->base_color.x);
        CHECK(built->base_color.y == cooked->base_color.y);
        CHECK(built->base_color.z == cooked->base_color.z);
        REQUIRE(built->textures.has_value());
        REQUIRE(cooked->textures.has_value());
        const auto same_texels = [](const assets::image& a, const assets::image& b)
        {
            return a.get_width() == b.get_width() && a.get_height() == b.get_height() &&
                   std::memcmp(a.get_pixels(),
                               b.get_pixels(),
                               std::size_t{a.get_width()} * a.get_height() * sizeof(assets::color)) == 0;
        };
        CHECK(same_texels(built->textures->base_color, cooked->textures->base_color));
        CHECK(same_texels(built->textures->normal, cooked->textures->normal));
        CHECK(same_texels(built->textures->orm, cooked->textures->orm));
    }

    // A terrain of 20 m about the corner four cells share, its heights in a file.
    runtime::node& add_ground(preview_fixture& fixture)
    {
        assets::heightmap heights;
        heights.resolution = 17;
        for (std::uint32_t i = 0; i < 17U * 17U; ++i)
        {
            heights.samples.push_back(static_cast<std::uint16_t>((i * 7919U) % 20000U));
        }
        const std::vector<std::byte> bytes = assets::encode_heightmap(heights, "terrain/ground.r16");
        fixture.content.write_file("terrain/ground.r16",
                                   std::string_view{reinterpret_cast<const char*>(bytes.data()), bytes.size()});
        runtime::node& ground = fixture.object("ground", 10.0, 10.0, 0);
        park(ground, R"({"type":"terrain","fields":{"heightmap":"terrain/ground.r16","size":20,"height_scale":4}})");
        return ground;
    }
} // namespace

TEST_CASE("hlod preview: an HLOD is built, shown in place of its cell's objects, and turned off")
{
    preview_fixture fixture;
    CHECK(fixture.preview.state() == stage::off);
    CHECK(fixture.preview.objects_to_hide().empty());

    fixture.ask();
    CHECK(fixture.preview.state() == stage::building);
    CHECK(fixture.preview.world() == k_world);
    CHECK(fixture.preview.cell() == "props_0_0");
    CHECK(fixture.preview.scene() == k_objects);
    // The editor goes on meanwhile, with the cell as it is.
    fixture.frame();
    CHECK(fixture.preview.state() == stage::building);
    CHECK(fixture.house->is_active());
    CHECK_FALSE(fixture.preview.take_hlod().has_value());

    fixture.run_jobs();
    CHECK(fixture.preview.state() == stage::building);
    CHECK(fixture.preview.objects_to_hide().empty());
    fixture.frame();
    CHECK(fixture.preview.state() == stage::shown);
    // The lamp too, though the HLOD shows no object of a data layer: it streams with the cell.
    CHECK_FALSE(fixture.house->is_active());
    CHECK_FALSE(fixture.shed->is_active());
    CHECK_FALSE(fixture.lamp->is_active());
    CHECK(fixture.tower->is_active());
    CHECK(fixture.preview.summary().objects == 3);
    CHECK(fixture.preview.summary().shared.empty());

    const std::optional<assets::cell_hlod> hlod = fixture.preview.take_hlod();
    REQUIRE(hlod.has_value());
    CHECK(fixture.preview.summary().triangles == hlod->mesh.indices.size() / 3);
    CHECK(fixture.preview.summary().source_triangles == hlod->source_triangles);
    CHECK(fixture.preview.summary().triangles < fixture.preview.summary().source_triangles);
    CHECK_FALSE(fixture.preview.take_hlod().has_value());

    // It stays while nothing changes.
    fixture.frame();
    CHECK(fixture.preview.state() == stage::shown);
    CHECK_FALSE(fixture.house->is_active());

    fixture.preview.turn_off();
    fixture.frame();
    CHECK(fixture.preview.state() == stage::off);
    CHECK(fixture.preview.message().empty());
    CHECK(fixture.preview.cell().empty());
    CHECK(fixture.house->is_active());
    CHECK(fixture.lamp->is_active());
}

TEST_CASE("hlod preview: the HLOD is the one a cook builds of the cell once saved")
{
    preview_fixture fixture;
    const std::atomic<bool> cancelled{false};
    // A part of a house stands in the cell with it, a disabled one draws nothing.
    runtime::node& chimney = fixture.town->create_node("chimney", fixture.house);
    chimney.transform.set_position({0.5, 0.0, 2.0});
    park(chimney, mesh_entry(sphere_key(7)));
    fixture.object("ruin", 4.0, 8.0, 9).set_active(false);
    fixture.scenes.apply_deferred();

    const editor::hlod_result built = editor::build_hlod(fixture.source(), cancelled);
    CHECK_MESSAGE(built.problem.empty(), built.problem);
    CHECK(built.members.size() == 4);
    check_same(built.hlod, cooked_hlod(fixture, "props_0_0"));
}

TEST_CASE("hlod preview: a terrain is cut at the cell's edges as the cook cuts it, and is hidden whole")
{
    preview_fixture fixture;
    add_ground(fixture);
    const std::atomic<bool> cancelled{false};
    const editor::hlod_result built = editor::build_hlod(fixture.source(), cancelled);
    CHECK_MESSAGE(built.problem.empty(), built.problem);
    REQUIRE(built.hlod.has_value());
    CHECK(built.hlod->tile_triangles > 0);
    CHECK(built.members == std::vector<std::size_t>{0, 1, 2, 4});
    CHECK(built.shared == std::vector<std::size_t>{4});
    CHECK(built.files.contains(fixture.content.path() / "terrain/ground.r16"));
    check_same(built.hlod, cooked_hlod(fixture, "props_0_0"));

    fixture.show();
    CHECK(fixture.preview.summary().shared == std::vector<std::string>{"ground"});
}

TEST_CASE("hlod preview: it is dropped when an object of the cell changes")
{
    preview_fixture fixture;
    runtime::node& trash = fixture.scenes.load("editor", runtime::load_mode::additive).create_node("trash");
    const auto dropped = [&fixture]
    {
        fixture.frame();
        const bool shown = fixture.house->is_active();
        return fixture.preview.state() == stage::off && !fixture.preview.message().empty() && shown;
    };

    SUBCASE("moved within it")
    {
        fixture.show();
        fixture.move(*fixture.house, 4.0, 5.0);
        CHECK(dropped());
    }
    SUBCASE("moved out of it")
    {
        fixture.show();
        fixture.move(*fixture.shed, 25.0, 5.0);
        CHECK(dropped());
    }
    SUBCASE("one of a data layer, which the HLOD does not show")
    {
        fixture.show();
        fixture.move(*fixture.lamp, 6.0, 2.0);
        CHECK(dropped());
    }
    SUBCASE("a node under it")
    {
        runtime::node& chimney = fixture.town->create_node("chimney", fixture.house);
        fixture.scenes.apply_deferred();
        fixture.show();
        fixture.edit(editor::make_active_command(chimney, false));
        CHECK(dropped());
    }
    SUBCASE("deleted")
    {
        fixture.show();
        fixture.edit(editor::make_delete_command(*fixture.shed, trash));
        fixture.scenes.apply_deferred();
        CHECK(dropped());
    }
    SUBCASE("the last of them deleted")
    {
        fixture.show();
        fixture.edit(editor::make_delete_command(*fixture.lamp, trash));
        fixture.scenes.apply_deferred();
        CHECK(dropped());
    }
    SUBCASE("put after another, which the cook merges first then")
    {
        fixture.show();
        fixture.edit(editor::make_move_command(*fixture.house, fixture.town->root, 2));
        CHECK(dropped());
    }
    SUBCASE("another just like it in its place")
    {
        fixture.show();
        fixture.edit(editor::make_pose_command(
            *fixture.tower, editor::pose_of(*fixture.tower), editor::pose_of(*fixture.tower)));
        fixture.town->destroy_node(*fixture.lamp);
        fixture.scenes.apply_deferred();
        fixture.lamp = &fixture.object("lamp", 5.0, 2.0, 6, "night");
        fixture.town->root.insert(*fixture.lamp, 2);
        CHECK(dropped());
    }
    SUBCASE("a terrain of other cells, which may reach into it now")
    {
        runtime::node& ground = add_ground(fixture);
        const editor::node_pose there = editor::pose_of(ground);
        editor::node_pose away = there;
        away.position.x += 60.0;
        editor::set_pose(ground, away);
        fixture.show();
        CHECK(fixture.preview.summary().objects == 3);
        fixture.edit(editor::make_pose_command(ground, away, there));
        CHECK(dropped());
    }
    SUBCASE("one moved into it")
    {
        fixture.show();
        fixture.move(*fixture.tower, 5.0, 8.0);
        CHECK(dropped());
    }
    SUBCASE("a new one")
    {
        fixture.show();
        fixture.edit(editor::make_create_command(fixture.town->create_node("crate"), trash));
        fixture.scenes.apply_deferred();
        CHECK(dropped());
    }
    SUBCASE("undone")
    {
        fixture.move(*fixture.house, 4.0, 5.0);
        fixture.show();
        fixture.hidden.lift();
        REQUIRE(fixture.history.undo());
        CHECK(dropped());
    }
}

TEST_CASE("hlod preview: it stays when only what other cells hold changes")
{
    preview_fixture fixture;
    fixture.show();
    fixture.move(*fixture.tower, 17.0, 5.0);
    fixture.frame();
    CHECK(fixture.preview.state() == stage::shown);
    CHECK_FALSE(fixture.house->is_active());
    // A save gives the objects their names on disk, and changes none of them.
    fixture.hidden.lift();
    REQUIRE(editor::convert_scene(fixture.scenes, *fixture.town, runtime::scene_layout::split).has_value());
    fixture.move(*fixture.tower, 15.0, 5.0);
    fixture.frame();
    CHECK(fixture.preview.state() == stage::shown);
}

TEST_CASE("hlod preview: a result whose cell changed while it was building is dropped")
{
    preview_fixture fixture;
    fixture.ask();
    fixture.move(*fixture.house, 4.0, 5.0);
    fixture.frame();
    // Which cell an object is in is known once the job has sorted them.
    CHECK(fixture.preview.state() == stage::building);
    fixture.run_jobs();
    fixture.frame();
    CHECK(fixture.preview.state() == stage::off);
    CHECK_FALSE(fixture.preview.message().empty());
    CHECK_FALSE(fixture.preview.take_hlod().has_value());
    CHECK(fixture.house->is_active());

    // One of another cell, or one put back, leaves it.
    fixture.ask();
    fixture.move(*fixture.tower, 17.0, 5.0);
    fixture.move(*fixture.house, 5.0, 5.0);
    fixture.hidden.lift();
    REQUIRE(fixture.history.undo());
    fixture.run_jobs();
    fixture.frame();
    CHECK(fixture.preview.state() == stage::shown);
}

TEST_CASE("hlod preview: hidden objects build and compare as they are, not as hidden")
{
    preview_fixture fixture;
    fixture.hidden.hide({fixture.house, fixture.lamp});
    fixture.show();
    CHECK(fixture.preview.summary().objects == 3);
    CHECK(fixture.preview.summary().source_triangles > 2 * 12 * 16);

    // With them hidden, an edit elsewhere finds the cell as it was.
    fixture.move(*fixture.tower, 17.0, 5.0);
    fixture.hidden.hide({fixture.house, fixture.shed, fixture.lamp});
    fixture.frame();
    CHECK(fixture.preview.state() == stage::shown);

    // And a save writes them as they are.
    fixture.hidden.lift();
    REQUIRE(editor::convert_scene(fixture.scenes, *fixture.town, runtime::scene_layout::split).has_value());
    for (const assets::scene_object_source& saved : assets::read_scene_object_files(fixture.content.path() / k_objects))
    {
        CHECK(saved.text.find("\"active\": false") == std::string::npos);
        CHECK(saved.text.find("\"active\":false") == std::string::npos);
    }
}

TEST_CASE("hlod preview: a job left behind is told to stop, and ends without the preview or the scene")
{
    preview_fixture fixture;
    SUBCASE("turned off")
    {
        fixture.ask();
        fixture.preview.turn_off();
        fixture.run_jobs();
        fixture.frame();
        CHECK(fixture.preview.state() == stage::off);
        CHECK(fixture.preview.message().empty());
        CHECK(fixture.house->is_active());
    }
    SUBCASE("the scene closed")
    {
        fixture.ask();
        fixture.scenes.load("other", runtime::load_mode::single);
        fixture.preview.update(nullptr, &fixture.layout, 0, fixture.hidden);
        CHECK(fixture.preview.state() == stage::off);
        CHECK_FALSE(fixture.preview.message().empty());
        fixture.run_jobs();
    }
    SUBCASE("the scene closed and another opened from its file")
    {
        fixture.ask();
        runtime::scene& again = fixture.scenes.load("town again", runtime::load_mode::additive);
        fixture.preview.update(&again, &fixture.layout, fixture.history.state(), fixture.hidden);
        CHECK(fixture.preview.state() == stage::off);
        CHECK_FALSE(fixture.preview.message().empty());
        fixture.run_jobs();
    }
    SUBCASE("the preview gone")
    {
        {
            editor::hlod_preview preview;
            preview.build(k_world, *fixture.town, fixture.source(), 0, fixture.dispatcher());
        }
        fixture.run_jobs();
    }
    SUBCASE("another cell asked for")
    {
        fixture.ask();
        fixture.ask("props_1_0");
        fixture.run_jobs();
        fixture.frame();
        CHECK(fixture.preview.state() == stage::shown);
        CHECK(fixture.preview.cell() == "props_1_0");
        CHECK(fixture.house->is_active());
        CHECK_FALSE(fixture.tower->is_active());
    }
    SUBCASE("told so before it started")
    {
        const std::atomic<bool> cancelled{true};
        const editor::hlod_result result = editor::build_hlod(fixture.source(), cancelled);
        CHECK_FALSE(result.hlod.has_value());
    }
}

TEST_CASE("hlod preview: a job pool builds it while the scene is edited")
{
    preview_fixture fixture;
    core::job_pool pool;
    const editor::hlod_preview::dispatcher dispatch = [&pool](std::function<void()> job)
    { pool.dispatch(std::move(job)); };
    fixture.preview.build(k_world, *fixture.town, fixture.source(), fixture.history.state(), dispatch);
    const auto patience = std::chrono::steady_clock::now() + std::chrono::seconds{60};
    double x = 15.0;
    while (fixture.preview.state() == stage::building && std::chrono::steady_clock::now() < patience)
    {
        x = x == 15.0 ? 16.0 : 15.0;
        fixture.move(*fixture.tower, x, 5.0);
        fixture.frame();
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
    CHECK_MESSAGE(fixture.preview.state() == stage::shown, fixture.preview.message());

    // The pool ends with a job still asked for by a preview that is gone.
    editor::hlod_preview{}.build(k_world, *fixture.town, fixture.source(), 0, dispatch);
}

TEST_CASE("hlod preview: a cell with nothing to build an HLOD of says so")
{
    preview_fixture fixture;
    const auto refused = [&fixture](const std::string& cell)
    {
        fixture.ask(cell);
        fixture.run_jobs();
        fixture.frame();
        CHECK(fixture.preview.state() == stage::off);
        return fixture.preview.message();
    };
    fixture.object("light", 35.0, 5.0, 0);
    CHECK(refused("props_3_0").find("nothing an HLOD is made of") != std::string::npos);
    fixture.object("lantern", 45.0, 5.0, 6, "night");
    CHECK(refused("props_4_0").find("data layers alone") != std::string::npos);
    CHECK(refused("props_9_9").find("No object is in the cell") != std::string::npos);
    fixture.lamp->get_component<runtime::world_object_component>()->grid = "gone";
    CHECK(refused("props_0_0").find("'gone'") != std::string::npos);
    // An object no job can read, as a save would not write it, ends the job with the reason.
    editor::hlod_source broken = fixture.source();
    broken.objects.front().text = "{";
    fixture.preview.build(k_world, *fixture.town, std::move(broken), fixture.history.state(), fixture.dispatcher());
    REQUIRE_NOTHROW(fixture.run_jobs());
    fixture.frame();
    CHECK(fixture.preview.state() == stage::off);
    CHECK_FALSE(fixture.preview.message().empty());
    // The next one asked for does not carry the reason on.
    fixture.lamp->get_component<runtime::world_object_component>()->grid = "props";
    fixture.show();
    CHECK(fixture.preview.message().empty());
}

TEST_CASE("hlod preview: it is dropped when the world's grids or a file it was built from change")
{
    preview_fixture fixture;
    add_ground(fixture);
    fixture.show();
    SUBCASE("the grids")
    {
        fixture.layout.grids[0].cell_size = 20.0;
        fixture.frame();
        CHECK(fixture.preview.state() == stage::off);
        CHECK_FALSE(fixture.preview.message().empty());
    }
    SUBCASE("a data layer, which moves no object")
    {
        fixture.layout.data_layers.push_back(assets::world_data_layer{.name = "event"});
        fixture.frame();
        CHECK(fixture.preview.state() == stage::shown);
    }
    SUBCASE("a file")
    {
        const std::filesystem::path file = fixture.content.path() / "terrain/ground.r16";
        std::filesystem::last_write_time(file, std::filesystem::last_write_time(file) + std::chrono::seconds{5});
        // Looked at with the next edit, or in a second.
        fixture.move(*fixture.tower, 17.0, 5.0);
        fixture.frame();
        CHECK(fixture.preview.state() == stage::off);
        CHECK_FALSE(fixture.preview.message().empty());
    }
}

TEST_CASE("hlod preview: a world written cell by cell previews the cell whose scene is open")
{
    preview_fixture fixture{R"({"format": "alphaengine.world", "version": 2,
        "cells": [{"name": "a", "scene": "scenes/town.scene.json",
                   "bounds": {"min": [0, 0, 0], "max": [20, 10, 10]}}]})"};
    REQUIRE(fixture.layout.objects.empty());
    editor::hlod_source source =
        editor::make_hlod_source(*fixture.town, fixture.hidden, fixture.layout, fixture.layout.cells[0], fixture.files);
    CHECK(source.scene == k_objects);
    fixture.preview.build(k_world, *fixture.town, std::move(source), fixture.history.state(), fixture.dispatcher());
    fixture.run_jobs();
    fixture.frame();
    REQUIRE_MESSAGE(fixture.preview.state() == stage::shown, fixture.preview.message());
    CHECK(fixture.preview.summary().objects == 4);
    // Each object in the scene is the cell's, wherever it stands.
    fixture.move(*fixture.tower, 95.0, 5.0);
    fixture.frame();
    CHECK(fixture.preview.state() == stage::off);
}

TEST_CASE("hlod preview: the content's files are found by the GUID a scene names them by, where they are now")
{
    const tests::temporary_directory content;
    content.write_file("models/crate.gltf", "{}");
    content.write_file("elsewhere/tree.gltf", "{}");
    assets::asset_database database{content.path()};
    database.scan();
    const std::vector<assets::asset_record> records = database.records();
    const auto crate =
        std::find_if(records.begin(),
                     records.end(),
                     [](const assets::asset_record& record) { return record.path == "models/crate.gltf"; });
    REQUIRE(crate != records.end());

    const editor::content_files files = editor::content_files_of(database);
    CHECK(files.root == content.path());
    CHECK(files.current_path("models/old_name.gltf", crate->guid.to_string()) == "models/crate.gltf");
    CHECK(files.current_path("models/crate.gltf", "") == "models/crate.gltf");
    CHECK(files.current_path("models/gone.gltf", "abcdef00000000000000000000000001") == "models/gone.gltf");
    CHECK(files.file_of("models/crate.gltf") == content.path() / "models/crate.gltf");
}
