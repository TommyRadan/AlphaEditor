// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <doctest/doctest.h>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <typeinfo>
#include <utility>
#include <variant>
#include <vector>

#include <assets/scatter.hpp>
#include <assets/terrain.hpp>
#include <core/math/math.hpp>
#include <core/vfs/vfs.hpp>
#include <editor/command_stack.hpp>
#include <editor/scatter_bake.hpp>
#include <editor/scene_commands.hpp>
#include <rendering_engine/render_world.hpp>
#include <runtime/components/scatter_component.hpp>
#include <runtime/components/terrain_component.hpp>
#include <runtime/node.hpp>
#include <runtime/scene.hpp>
#include <runtime/scene_manager.hpp>
#include <tests/support/test_support.hpp>

namespace
{
    // A flat 64 m terrain, 33 samples across, every sample at half its 8 m height.
    assets::heightmap flat()
    {
        assets::heightmap heights;
        heights.resolution = 33;
        heights.samples.assign(33u * 33u, 32768);
        return heights;
    }

    // A rule of one copy at the centre of each 8 m cell: 64 copies over the terrain.
    assets::scatter_rule rocks()
    {
        assets::scatter_rule rule;
        rule.spacing = 8.0f;
        rule.jitter = 0.0f;
        rule.random_yaw = false;
        return rule;
    }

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

    // A level holding a terrain and, under it, a node scattering rocks over it.
    struct scatter_fixture
    {
        scatter_fixture()
        {
            scenes.init();
            level = &scenes.load("level", runtime::load_mode::additive);
            runtime::node& ground = level->create_node("ground");
            runtime::terrain_component terrain;
            terrain.size = 64.0f;
            terrain.height_scale = 8.0f;
            terrain.set_heightmap(flat());
            ground.add_component(std::move(terrain));
            owner = &level->create_node("rocks", &ground);
            level->propagate_transforms();
            runtime::scatter_component made;
            made.rule = rocks();
            scatter = owner->add_component(std::move(made));
            scatter->extract(*owner);
        }

        ~scatter_fixture()
        {
            scenes.quit();
        }

        scatter_fixture(const scatter_fixture&) = delete;
        scatter_fixture& operator=(const scatter_fixture&) = delete;

        rendering_engine::render_world world;
        runtime::scene_manager scenes{world};
        runtime::scene* level{nullptr};
        runtime::node* owner{nullptr};
        runtime::scatter_component* scatter{nullptr};
    };
} // namespace

TEST_CASE("scatter bake: the file is named after the scene and the node, beside the scene's file")
{
    CHECK(editor::scatter_bake_path("scenes/forest.scene.json", "forest", "rocks") == "scenes/forest.rocks.scatter");
    CHECK(editor::scatter_bake_path("levels/a/b.scene.json", "Level One", "trees/big") ==
          "levels/a/Level_One.trees_big.scatter");
    CHECK(editor::scatter_bake_path("forest.scene.json", "forest", "rocks.v2") == "forest.rocks_v2.scatter");
    CHECK(editor::scatter_bake_path("scenes/x.scene.json", "", "") == "scenes/scene.scatter.scatter");
}

TEST_CASE("scatter bake: a bake writes the copies drawn and points the component at the file through the history")
{
    const tests::temporary_directory content;
    REQUIRE(core::default_vfs().mount_count() == 0);
    const mounted_directory mount{content.path()};
    scatter_fixture fixture;
    REQUIRE(fixture.scatter->instance_count() == 64);
    const std::vector<assets::scatter_placement> live = fixture.scatter->placements();
    CHECK(editor::describe_scatter_state(*fixture.scatter).rfind("live", 0) == 0);

    const std::string path = editor::scatter_bake_path("scenes/level.scene.json", "level", "rocks");
    editor::scatter_bake_result result = editor::bake_scatter(*fixture.owner, path);
    REQUIRE(result.edit != nullptr);
    CHECK(result.error.empty());
    CHECK(std::filesystem::is_regular_file(content.path() / "scenes" / "level.rocks.scatter"));
    // Written, but not drawn until the command is applied.
    CHECK_FALSE(fixture.scatter->baked());
    CHECK(result.edit->label() == "Bake rocks");

    editor::command_stack history;
    REQUIRE(history.execute(std::move(result.edit)));
    CHECK(fixture.scatter->baked());
    CHECK(fixture.scatter->baked_reference() == path);
    CHECK(fixture.scatter->placements() == live);
    CHECK(editor::describe_scatter_state(*fixture.scatter) == "baked: draws " + path);
    const std::optional<runtime::field_value> saved = editor::read_property(
        *fixture.owner, editor::property_target::of_component(typeid(runtime::scatter_component), "baked"));
    REQUIRE(saved.has_value());
    CHECK(std::get<std::string>(*saved) == path);

    REQUIRE(history.undo());
    CHECK_FALSE(fixture.scatter->baked());
    CHECK(fixture.scatter->baked_reference().empty());
    REQUIRE(history.redo());
    CHECK(fixture.scatter->baked_reference() == path);
}

TEST_CASE("scatter bake: clearing a bake evaluates the rule again, and undoing it draws the file again")
{
    const tests::temporary_directory content;
    REQUIRE(core::default_vfs().mount_count() == 0);
    const mounted_directory mount{content.path()};
    scatter_fixture fixture;
    CHECK(editor::make_clear_scatter_bake_command(*fixture.owner) == nullptr);

    editor::command_stack history;
    REQUIRE(history.execute(editor::bake_scatter(*fixture.owner, "level.rocks.scatter").edit));
    REQUIRE(fixture.scatter->baked());

    std::unique_ptr<editor::command> clear = editor::make_clear_scatter_bake_command(*fixture.owner);
    REQUIRE(clear != nullptr);
    CHECK(clear->label() == "Clear bake of rocks");
    REQUIRE(history.execute(std::move(clear)));
    CHECK_FALSE(fixture.scatter->baked());
    CHECK(fixture.scatter->baked_reference().empty());

    REQUIRE(history.undo());
    CHECK(fixture.scatter->baked());
    CHECK(fixture.scatter->baked_reference() == "level.rocks.scatter");
}

TEST_CASE("scatter bake: a node without a scatter component or a file that cannot be written bakes nothing")
{
    scatter_fixture fixture;
    runtime::node& bare = fixture.level->create_node("bare");
    const editor::scatter_bake_result none = editor::bake_scatter(bare, "bare.scatter");
    CHECK(none.edit == nullptr);
    CHECK_FALSE(none.error.empty());

    const tests::scoped_log_level quiet{core::logging::verbosity::fatal};
    const editor::scatter_bake_result unnamed = editor::bake_scatter(*fixture.owner, "");
    CHECK(unnamed.edit == nullptr);
    CHECK_FALSE(unnamed.error.empty());
    CHECK_FALSE(fixture.scatter->baked());
}
