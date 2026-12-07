// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <doctest/doctest.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <assets/image.hpp>
#include <assets/terrain.hpp>
#include <assets/terrain_edit.hpp>
#include <core/math/math.hpp>
#include <core/math/ray.hpp>
#include <core/vfs/vfs.hpp>
#include <editor/command_stack.hpp>
#include <editor/terrain_editing.hpp>
#include <rendering_engine/render_world.hpp>
#include <runtime/components/terrain_component.hpp>
#include <runtime/node.hpp>
#include <runtime/scene.hpp>
#include <runtime/scene_manager.hpp>
#include <tests/support/test_support.hpp>

namespace
{
    namespace math = core::math;

    // 65 × 65 samples over 64 m, a sample a metre: flat at a quarter of the height, with a ridge 30 m high along
    // the column 48 (x = +16 m).
    assets::heightmap ridged()
    {
        assets::heightmap heights;
        heights.resolution = 65;
        heights.samples.assign(65u * 65u, 16384);
        for (uint32_t row = 0; row < 65; ++row)
        {
            heights.samples[row * 65u + 48u] = 65535;
        }
        return heights;
    }

    // A level holding a terrain 64 m across and 40 m high on a node at (100, 50, -10), and the editor's own scene.
    struct terrain_fixture
    {
        terrain_fixture()
        {
            scenes.init();
            level = &scenes.load("level", runtime::load_mode::additive);
            editor_scene = &scenes.load("editor", runtime::load_mode::additive);
            owner = &level->create_node("ground");
            owner->transform.set_position(math::vec3{100.0f, 50.0f, -10.0f});
            level->propagate_transforms();
            runtime::terrain_component made;
            made.size = 64.0f;
            made.height_scale = 40.0f;
            made.set_heightmap(ridged());
            terrain = owner->add_component(std::move(made));
        }

        ~terrain_fixture()
        {
            scenes.quit();
        }

        terrain_fixture(const terrain_fixture&) = delete;
        terrain_fixture& operator=(const terrain_fixture&) = delete;

        // The ground's height above the terrain's node at (x, y) from the node.
        float ground(float x, float y) const
        {
            return terrain->height_at(*owner, 100.0f + x, 50.0f + y).value_or(-1.0e9f) + 10.0f;
        }

        rendering_engine::render_world world;
        runtime::scene_manager scenes{world};
        runtime::scene* level{nullptr};
        runtime::scene* editor_scene{nullptr};
        runtime::node* owner{nullptr};
        runtime::terrain_component* terrain{nullptr};
    };

    // The ground of the fixture stands at a quarter of its 40 m, 10 m above the node.
    constexpr float k_flat = 10.0f;

    // @p directory mounted as the VFS's root for the object's lifetime.
    struct mounted_directory
    {
        explicit mounted_directory(const std::filesystem::path& directory)
        {
            core::default_vfs().mount_directory(directory);
        }

        ~mounted_directory()
        {
            core::default_vfs().unmount_all();
        }

        mounted_directory(const mounted_directory&) = delete;
        mounted_directory& operator=(const mounted_directory&) = delete;
    };
} // namespace

TEST_CASE("terrain editing: a ray finds the terrain's surface where it meets it, and misses a hole")
{
    terrain_fixture fixture;
    // Straight down onto the flat ground.
    const std::optional<math::vec3> down =
        editor::pick_terrain(*fixture.terrain,
                             *fixture.owner,
                             math::ray{math::vec3{100.0f - 5.0f, 50.0f + 3.0f, 500.0f}, math::vec3{0.0f, 0.0f, -1.0f}},
                             1000.0f);
    REQUIRE(down.has_value());
    CHECK(down->x == doctest::Approx(95.0f));
    CHECK(down->y == doctest::Approx(53.0f));
    CHECK(down->z == doctest::Approx(-10.0f + k_flat).epsilon(0.001));

    // Slanting along +X a few metres above the ground, it stops at the ridge's flank rather than going through.
    const math::vec3 along = math::normalize(math::vec3{1.0f, 0.0f, -0.05f});
    const std::optional<math::vec3> ridge = editor::pick_terrain(
        *fixture.terrain, *fixture.owner, math::ray{math::vec3{100.0f - 20.0f, 50.0f, 5.0f}, along}, 1000.0f);
    REQUIRE(ridge.has_value());
    CHECK(ridge->x > 100.0f + 14.9f);
    CHECK(ridge->x < 100.0f + 16.0f);
    CHECK(ridge->z + 10.0f == doctest::Approx(fixture.ground(ridge->x - 100.0f, 0.0f)).epsilon(0.01));

    // Too short, pointing away, or off the terrain: nothing.
    CHECK_FALSE(editor::pick_terrain(*fixture.terrain,
                                     *fixture.owner,
                                     math::ray{math::vec3{100.0f, 50.0f, 500.0f}, math::vec3{0.0f, 0.0f, -1.0f}},
                                     100.0f)
                    .has_value());
    CHECK_FALSE(editor::pick_terrain(*fixture.terrain,
                                     *fixture.owner,
                                     math::ray{math::vec3{100.0f, 50.0f, 500.0f}, math::vec3{0.0f, 0.0f, 1.0f}},
                                     1000.0f)
                    .has_value());
    CHECK_FALSE(editor::pick_terrain(*fixture.terrain,
                                     *fixture.owner,
                                     math::ray{math::vec3{300.0f, 50.0f, 500.0f}, math::vec3{0.0f, 0.0f, -1.0f}},
                                     1000.0f)
                    .has_value());

    // Down a hole there is nothing to pick.
    assets::image splat{64, 64, assets::color{255, 0, 0, 0}};
    splat.set_pixel(27, 28, assets::color{0, 0, 0, 0});
    fixture.terrain->set_splat_map(std::move(splat));
    CHECK_FALSE(
        editor::pick_terrain(*fixture.terrain,
                             *fixture.owner,
                             math::ray{math::vec3{100.0f - 4.5f, 50.0f + 3.5f, 500.0f}, math::vec3{0.0f, 0.0f, -1.0f}},
                             1000.0f)
            .has_value());
}

TEST_CASE("terrain editing: a stroke lays its dabs a spacing apart and undoes and redoes as one command")
{
    terrain_fixture fixture;
    editor::command_stack history;
    editor::terrain_tool_settings settings;
    settings.brush.mode = assets::terrain_brush_mode::raise;
    settings.brush.radius = 4.0f;
    settings.brush.falloff = 0.0f;
    settings.brush.strength = 1.0f;
    settings.spacing = 0.5f;

    editor::terrain_stroke stroke{*fixture.terrain};
    CHECK_FALSE(stroke.changed());
    const auto surface = [&](float x, float y) { return math::vec3{100.0f + x, 50.0f + y, -10.0f + k_flat}; };
    CHECK(stroke.dab(*fixture.terrain, *fixture.owner, surface(-10.0f, 0.0f), settings));
    // Closer than the spacing (half the radius) to the last dab: no dab.
    CHECK_FALSE(stroke.dab(*fixture.terrain, *fixture.owner, surface(-9.0f, 0.0f), settings));
    CHECK(stroke.dab(*fixture.terrain, *fixture.owner, surface(-8.0f, 0.0f), settings));
    CHECK(stroke.changed());
    // Where both dabs reached the ground rose twice, where one did once.
    CHECK(fixture.ground(-9.0f, 0.0f) == doctest::Approx(k_flat + 2.0f).epsilon(0.001));
    CHECK(fixture.ground(-13.0f, 0.0f) == doctest::Approx(k_flat + 1.0f).epsilon(0.001));
    CHECK(fixture.ground(0.0f, 0.0f) == doctest::Approx(k_flat).epsilon(0.001));
    CHECK(stroke.texels().empty());

    std::unique_ptr<editor::command> edit = stroke.finish(*fixture.owner, *fixture.terrain, "Raise ground");
    REQUIRE(edit != nullptr);
    CHECK(edit->label() == "Raise ground");
    history.record(std::move(edit));
    REQUIRE(history.undo());
    CHECK(fixture.ground(-9.0f, 0.0f) == doctest::Approx(k_flat).epsilon(0.001));
    CHECK(fixture.terrain->heightmap().samples == ridged().samples);
    REQUIRE(history.redo());
    CHECK(fixture.ground(-9.0f, 0.0f) == doctest::Approx(k_flat + 2.0f).epsilon(0.001));

    // A stroke that changed nothing makes no command.
    editor::terrain_stroke idle{*fixture.terrain};
    CHECK(idle.finish(*fixture.owner, *fixture.terrain, "Nothing") == nullptr);
}

TEST_CASE("terrain editing: a flatten stroke levels at its first dab's height, and a paint stroke undoes to no "
          "splat map's weights")
{
    terrain_fixture fixture;
    editor::terrain_tool_settings settings;
    settings.brush.mode = assets::terrain_brush_mode::flatten;
    settings.brush.radius = 3.0f;
    settings.brush.falloff = 0.0f;
    settings.brush.strength = 1.0f;
    editor::terrain_stroke flatten{*fixture.terrain};
    // The first dab on the flat ground, the next on the ridge's top: both level at the flat ground's height.
    flatten.dab(*fixture.terrain, *fixture.owner, math::vec3{100.0f + 10.0f, 50.0f, -10.0f + k_flat}, settings);
    flatten.dab(*fixture.terrain, *fixture.owner, math::vec3{100.0f + 16.0f, 50.0f, -10.0f + 40.0f}, settings);
    CHECK(fixture.ground(16.0f, 0.0f) == doctest::Approx(k_flat).epsilon(0.001));
    CHECK(fixture.ground(16.0f, 20.0f) == doctest::Approx(40.0f).epsilon(0.001));

    // Painting a terrain with no splat map: the engine makes one, and the undo writes back the even weights a
    // terrain draws without one.
    REQUIRE(fixture.terrain->splat_map().get_pixels() == nullptr);
    editor::command_stack history;
    settings.brush.mode = assets::terrain_brush_mode::paint;
    settings.brush.layer = 2;
    editor::terrain_stroke paint{*fixture.terrain};
    REQUIRE(paint.dab(*fixture.terrain, *fixture.owner, math::vec3{100.0f - 20.5f, 50.0f + 20.5f, 0.0f}, settings));
    REQUIRE(fixture.terrain->splat_map().get_pixels() != nullptr);
    CHECK(fixture.terrain->splat_map().get_pixel(11, 11).b == 255);
    history.record(paint.finish(*fixture.owner, *fixture.terrain, "Paint ground"));
    REQUIRE(history.undo());
    const assets::color undone = fixture.terrain->splat_map().get_pixel(11, 11);
    CHECK(undone.r == assets::terrain_even_weights.r);
    CHECK(undone.b == assets::terrain_even_weights.b);
    REQUIRE(history.redo());
    CHECK(fixture.terrain->splat_map().get_pixel(11, 11).b == 255);

    // A command whose terrain is gone fails, and the history drops it.
    fixture.owner->remove_component<runtime::terrain_component>();
    CHECK_FALSE(history.undo());
    CHECK_FALSE(history.can_undo());
}

TEST_CASE("terrain editing: saving writes the edited maps of the project's terrains back to their files")
{
    const tests::temporary_directory content;
    terrain_fixture fixture;
    REQUIRE(core::default_vfs().mount_count() == 0);
    const mounted_directory mount{content.path()};
    const std::vector<std::byte> bytes = assets::encode_heightmap(ridged(), "ground.r16");
    REQUIRE(core::default_vfs().write_file("terrain/ground.r16", bytes.data(), bytes.size()));
    REQUIRE(fixture.terrain->set_heightmap("terrain/ground.r16", nullptr));

    // Nothing edited, nothing written.
    editor::terrain_save_report report = editor::save_terrains(fixture.scenes, fixture.editor_scene);
    CHECK(report.saved == 0);
    CHECK(report.errors.empty());

    editor::terrain_tool_settings settings;
    settings.brush.mode = assets::terrain_brush_mode::lower;
    settings.brush.strength = 5.0f;
    editor::terrain_stroke stroke{*fixture.terrain};
    REQUIRE(stroke.dab(*fixture.terrain, *fixture.owner, math::vec3{100.0f, 50.0f, 0.0f}, settings));
    report = editor::save_terrains(fixture.scenes, fixture.editor_scene);
    CHECK(report.saved == 1);
    CHECK(report.errors.empty());
    CHECK_FALSE(fixture.terrain->modified());
    std::vector<std::byte> written;
    REQUIRE(core::default_vfs().read_file("terrain/ground.r16", written));
    std::string error;
    const std::optional<assets::heightmap> saved = assets::decode_heightmap(written, "ground.r16", error);
    REQUIRE(saved.has_value());
    CHECK(saved->samples == fixture.terrain->heightmap().samples);

    // A splat map the brush made has no file: the report says so, with the node's name.
    settings.brush.mode = assets::terrain_brush_mode::paint;
    REQUIRE(stroke.dab(*fixture.terrain, *fixture.owner, math::vec3{100.0f - 20.0f, 50.0f, 0.0f}, settings));
    report = editor::save_terrains(fixture.scenes, fixture.editor_scene);
    CHECK(report.saved == 0);
    REQUIRE(report.errors.size() == 1);
    CHECK(report.errors[0].rfind("ground: ", 0) == 0);
}
