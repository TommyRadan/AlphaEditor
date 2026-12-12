// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <doctest/doctest.h>

#include <array>
#include <optional>
#include <string>

#include <assets/world_layout.hpp>
#include <editor/world_map.hpp>
#include <runtime/world_streaming.hpp>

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
