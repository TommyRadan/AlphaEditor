// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <doctest/doctest.h>

#include <array>
#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <assets/world_layout.hpp>
#include <core/vfs/vfs.hpp>
#include <editor/world_map.hpp>
#include <runtime/world_streaming.hpp>

#include <tests/support/test_support.hpp>

namespace
{
    assets::world_cell cell(const std::string& name, const std::string& grid, double x0, double y0, double size)
    {
        assets::world_cell made;
        made.name = name;
        made.scene = name + ".scene.json";
        made.grid = grid;
        made.min = {x0, y0, 0.0};
        made.max = {x0 + size, y0 + size, 50.0};
        return made;
    }

    // A world of a coarse grid of buildings, 100 m cells, and a fine one of props, 10 m cells, over one corner.
    assets::world_layout two_grids()
    {
        assets::world_layout layout;
        layout.grids = {{.name = "buildings", .cell_size = 100.0f, .loading_range = 300.0f},
                        {.name = "props", .cell_size = 10.0f, .loading_range = 0.0f, .activation_range = 0.0f}};
        layout.cells = {cell("buildings_0_0", "buildings", 0.0, 0.0, 100.0),
                        cell("buildings_1_0", "buildings", 100.0, 0.0, 100.0),
                        cell("props_0_0", "props", 0.0, 0.0, 10.0),
                        cell("props_1_0", "props", 10.0, 0.0, 10.0)};
        return layout;
    }

    // A content root mounted as the VFS root, whose files are written a second apart, so each write moves the file's
    // time however coarse the file system's clock is.
    struct content_fixture
    {
        content_fixture()
        {
            REQUIRE(core::default_vfs().mount_count() == 0);
            core::default_vfs().mount_directory(content.path());
        }

        ~content_fixture()
        {
            core::default_vfs().unmount_all();
        }

        content_fixture(const content_fixture&) = delete;
        content_fixture& operator=(const content_fixture&) = delete;

        void write(std::string_view name, std::string_view text)
        {
            const std::filesystem::path file = content.write_file(name, text);
            written += std::chrono::seconds{1};
            std::filesystem::last_write_time(file, written);
        }

        tests::temporary_directory content;
        std::filesystem::file_time_type written{std::filesystem::file_time_type::clock::now() - std::chrono::hours{1}};
    };
} // namespace

TEST_CASE("world map: a world's cells lie on the ground plane with their grids, all unloaded")
{
    const editor::world_map map{two_grids()};
    REQUIRE(map.grids().size() == 2);
    CHECK(map.grids()[0].name == "buildings");
    CHECK(map.grids()[1].cell_size == doctest::Approx(10.0));
    REQUIRE(map.cells().size() == 4);
    CHECK(map.cells()[2].grid == 1);
    CHECK(map.cells()[1].min.x == doctest::Approx(100.0));
    CHECK(map.cells()[1].max.y == doctest::Approx(100.0));
    for (const editor::map_cell& each : map.cells())
    {
        CHECK(each.state == editor::map_cell_state::unloaded);
        CHECK_FALSE(each.hlod_shown);
    }
    CHECK(map.bounds_min().x == doctest::Approx(0.0));
    CHECK(map.bounds_max().x == doctest::Approx(200.0));
    CHECK(map.bounds_max().y == doctest::Approx(100.0));
    CHECK(editor::world_map{}.empty());
}

TEST_CASE("world map: a point picks the finest grid's cell under it, or the cell of the grid asked for")
{
    const editor::world_map map{two_grids()};
    // Over the props, the prop cell; beside them, the building's.
    CHECK(map.pick({15.0, 5.0}) == std::optional<std::size_t>{3});
    CHECK(map.pick({50.0, 50.0}) == std::optional<std::size_t>{0});
    CHECK(map.pick({150.0, 20.0}) == std::optional<std::size_t>{1});
    // Asked for the buildings, the building's cell under the props.
    CHECK(map.pick({15.0, 5.0}, 0) == std::optional<std::size_t>{0});
    CHECK_FALSE(map.pick({50.0, 50.0}, 1).has_value());
    CHECK_FALSE(map.pick({-5.0, 5.0}).has_value());
    CHECK_FALSE(map.pick({250.0, 5.0}).has_value());
}

TEST_CASE("world map: a cell ranks by its grid, whatever its own box, and by its box among its grid's")
{
    // A long object widens the props' first cell past a building's, and one a little over the edge the second.
    assets::world_layout layout = two_grids();
    layout.cells[2].max = {150.0, 10.0, 50.0};
    layout.cells[3].max = {24.0, 10.0, 50.0};
    const editor::world_map map{layout};
    CHECK(map.finest_first() == std::vector<std::size_t>{3, 2, 0, 1});
    CHECK(map.pick({15.0, 5.0}) == std::optional<std::size_t>{3});
    CHECK(map.pick({50.0, 5.0}) == std::optional<std::size_t>{2});
    CHECK(map.pick({120.0, 5.0}) == std::optional<std::size_t>{2});
    CHECK(map.pick({120.0, 5.0}, 0) == std::optional<std::size_t>{1});
    CHECK(map.pick({120.0, 50.0}) == std::optional<std::size_t>{1});

    // Cells that follow no grid's size rank by their own boxes, equal ones in the world's order.
    assets::world_layout unsized = two_grids();
    unsized.grids[0].cell_size = 0.0f;
    unsized.grids[1].cell_size = 0.0f;
    CHECK(editor::world_map{unsized}.finest_first() == std::vector<std::size_t>{2, 3, 0, 1});
    CHECK(editor::world_map{unsized}.pick({10.0, 5.0}) == std::optional<std::size_t>{2});
}

TEST_CASE("world map: a world file is read once, and again when it changes on disk")
{
    content_fixture fixture;
    const std::string path = "worlds/town.world.json";
    fixture.write(path, assets::to_json(two_grids()));
    editor::world_file file;
    CHECK_FALSE(file.layout().has_value());
    CHECK(file.refresh(path));
    REQUIRE(file.layout().has_value());
    const editor::world_map before{*file.layout()};
    CHECK(before.same_cells(two_grids()));
    CHECK_FALSE(file.refresh(path));

    // The world partitioned again after an object moved: a cell more, and the props' cells in another order.
    assets::world_layout again = two_grids();
    again.cells.insert(again.cells.begin() + 2, cell("props_9_9", "props", 90.0, 90.0, 10.0));
    fixture.write(path, assets::to_json(again));
    CHECK(file.refresh(path));
    REQUIRE(file.layout().has_value());
    editor::world_map after{*file.layout()};
    CHECK_FALSE(before.same_cells(*file.layout()));
    CHECK_FALSE(file.refresh(path));
    // The map is the world the streamer now loads, so it takes its states; a cell is found by its name.
    CHECK(after.same_cells(again));
    std::vector<runtime::cell_status> statuses(again.cells.size());
    statuses[3].state = runtime::cell_state::activated;
    after.set_states(statuses);
    CHECK(before.find_cell("props_0_0") == std::optional<std::size_t>{2});
    REQUIRE(after.find_cell("props_0_0") == std::optional<std::size_t>{3});
    CHECK(after.cells()[3].state == editor::map_cell_state::activated);
    CHECK_FALSE(after.find_cell("props_5_5").has_value());

    // A file that is no world says why, until it is written again; so does one that is gone.
    fixture.write(path, "{}");
    CHECK(file.refresh(path));
    CHECK_FALSE(file.layout().has_value());
    CHECK(file.problem().find(path + " is not a world") == 0);
    CHECK_FALSE(file.refresh(path));
    fixture.write(path, assets::to_json(two_grids()));
    CHECK(file.refresh(path));
    CHECK(file.layout().has_value());
    CHECK(file.problem().empty());
    std::filesystem::remove(fixture.content.path() / path);
    CHECK(file.refresh(path));
    CHECK_FALSE(file.layout().has_value());
    CHECK(file.problem().find(path + " cannot be read") == 0);
    CHECK_FALSE(file.refresh(path));

    // Another world is read though the first has not changed.
    fixture.write("worlds/other.world.json", assets::to_json(again));
    CHECK(file.refresh("worlds/other.world.json"));
    REQUIRE(file.layout().has_value());
    CHECK(file.layout()->cells.size() == again.cells.size());
}

TEST_CASE("world map: the cells take the states the streamer gives them, and another world's are ignored")
{
    editor::world_map map{two_grids()};
    std::array<runtime::cell_status, 4> statuses{};
    statuses[0].state = runtime::cell_state::activated;
    statuses[1].state = runtime::cell_state::unloaded;
    statuses[1].hlod = runtime::cell_state::loaded;
    statuses[2].state = runtime::cell_state::parsing;
    statuses[3].state = runtime::cell_state::failed;
    map.set_states(statuses);
    CHECK(map.cells()[0].state == editor::map_cell_state::activated);
    CHECK(map.cells()[1].state == editor::map_cell_state::unloaded);
    CHECK(map.cells()[1].hlod_shown);
    CHECK(map.cells()[2].state == editor::map_cell_state::pending);
    CHECK(map.cells()[3].state == editor::map_cell_state::failed);
    CHECK(std::string{editor::to_string(map.cells()[2].state)} == "loading");

    // An activated cell swaps its HLOD out, even while the HLOD's scene is still loaded.
    statuses[0].hlod = runtime::cell_state::loaded;
    map.set_states(statuses);
    CHECK_FALSE(map.cells()[0].hlod_shown);

    // Statuses of another world, of another count, leave every cell unloaded.
    const std::array<runtime::cell_status, 1> other{};
    map.set_states(other);
    CHECK(map.cells()[0].state == editor::map_cell_state::unloaded);
    CHECK_FALSE(map.cells()[1].hlod_shown);

    CHECK(map.same_cells(two_grids()));
    assets::world_layout renamed = two_grids();
    renamed.cells[2].name = "props_9_9";
    CHECK_FALSE(map.same_cells(renamed));
    // Another world cut into the same squares names its cells the same, but its cells' scenes are its own.
    assets::world_layout other_world = two_grids();
    other_world.cells[0].scene = "other.cells/buildings_0_0.scene.json";
    CHECK_FALSE(map.same_cells(other_world));
    // The world partitioned again after an object moved widens a cell's box.
    assets::world_layout widened = two_grids();
    widened.cells[3].max.x += 4.0;
    CHECK_FALSE(map.same_cells(widened));
    // Its height does not reach the map.
    assets::world_layout taller = two_grids();
    taller.cells[1].max.z = 80.0;
    CHECK(map.same_cells(taller));
}

TEST_CASE("world map: a source reaches as far as its grid's range, else its own radius")
{
    const editor::world_map map{two_grids()};
    const editor::map_source source{
        .name = "player", .position = {0.0, 0.0}, .radius = 40.0, .activation_radius = 20.0};
    CHECK(map.loading_reach(source, 0) == doctest::Approx(300.0));
    CHECK(map.activation_reach(source, 0) == doctest::Approx(20.0));
    CHECK(map.loading_reach(source, 1) == doctest::Approx(40.0));
    CHECK(map.activation_reach(source, 1) == doctest::Approx(20.0));
    const editor::map_source everything{.radius = 40.0, .activation_radius = -1.0};
    CHECK(map.activation_reach(everything, 1) == doctest::Approx(40.0));
}

TEST_CASE("world map: the camera is a source with the world's reach, where the world streams around it")
{
    const editor::world_map map{two_grids()};
    assets::world_layout layout = two_grids();
    CHECK_FALSE(editor::camera_source(layout.streaming, {5.0, 6.0}).has_value());

    layout.streaming.camera_radius = 128.0f;
    layout.streaming.camera_activation_radius = 64.0f;
    const std::optional<editor::map_source> camera = editor::camera_source(layout.streaming, {5.0, 6.0});
    REQUIRE(camera.has_value());
    CHECK(camera->position.x == doctest::Approx(5.0));
    CHECK(camera->position.y == doctest::Approx(6.0));
    // The buildings' own range goes before the camera's radius, as it does for a node's.
    CHECK(map.loading_reach(*camera, 0) == doctest::Approx(300.0));
    CHECK(map.loading_reach(*camera, 1) == doctest::Approx(128.0));
    CHECK(map.activation_reach(*camera, 1) == doctest::Approx(64.0));

    // With no activation radius, all it loads is activated.
    layout.streaming.camera_activation_radius = -1.0f;
    const std::optional<editor::map_source> whole = editor::camera_source(layout.streaming, {5.0, 6.0});
    REQUIRE(whole.has_value());
    CHECK(map.activation_reach(*whole, 1) == doctest::Approx(128.0));
}

TEST_CASE("world map: the view maps the map to the canvas and back, zooms about the pointer and fits the world")
{
    editor::map_view view{.centre = {100.0, 50.0}, .scale = 2.0};
    const editor::map_point canvas = view.to_canvas({110.0, 60.0}, 400.0, 300.0);
    // North is up on the canvas.
    CHECK(canvas.x == doctest::Approx(220.0));
    CHECK(canvas.y == doctest::Approx(130.0));
    const editor::map_point back = view.to_map(canvas, 400.0, 300.0);
    CHECK(back.x == doctest::Approx(110.0));
    CHECK(back.y == doctest::Approx(60.0));

    view.zoom_about({220.0, 130.0}, 4.0, 400.0, 300.0);
    CHECK(view.scale == doctest::Approx(8.0));
    const editor::map_point anchored = view.to_map({220.0, 130.0}, 400.0, 300.0);
    CHECK(anchored.x == doctest::Approx(110.0));
    CHECK(anchored.y == doctest::Approx(60.0));
    view.zoom_about({0.0, 0.0}, 1e9, 400.0, 300.0);
    CHECK(view.scale == doctest::Approx(editor::map_view::max_scale));

    const editor::world_map map{two_grids()};
    const editor::map_view fitted = editor::fit_view(map, 400.0, 300.0, 10.0);
    for (const editor::map_point corner : {map.bounds_min(), map.bounds_max()})
    {
        const editor::map_point at = fitted.to_canvas(corner, 400.0, 300.0);
        CHECK(at.x >= 9.999);
        CHECK(at.x <= 390.001);
        CHECK(at.y >= 9.999);
        CHECK(at.y <= 290.001);
    }
    CHECK(fitted.scale == doctest::Approx(380.0 / 200.0));
}
