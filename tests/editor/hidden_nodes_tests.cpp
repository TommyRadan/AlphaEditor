// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <doctest/doctest.h>

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include <editor/command_stack.hpp>
#include <editor/hidden_nodes.hpp>
#include <editor/scene_commands.hpp>
#include <editor/scene_files.hpp>
#include <rendering_engine/render_world.hpp>
#include <runtime/node.hpp>
#include <runtime/node_handle.hpp>
#include <runtime/scene.hpp>
#include <runtime/scene_manager.hpp>
#include <tests/support/test_support.hpp>

namespace
{
    // A scene of three objects: a crate, a lamp and one its author disabled.
    struct hiding_fixture
    {
        hiding_fixture()
        {
            scenes.init();
            level = &scenes.load("level", runtime::load_mode::single);
            crate = &level->create_node("crate");
            lamp = &level->create_node("lamp");
            disabled = &level->create_node("disabled");
            disabled->set_active(false);
        }

        ~hiding_fixture()
        {
            scenes.quit();
        }

        hiding_fixture(const hiding_fixture&) = delete;
        hiding_fixture& operator=(const hiding_fixture&) = delete;

        rendering_engine::render_world world;
        runtime::scene_manager scenes{world};
        runtime::scene* level{nullptr};
        runtime::node* crate{nullptr};
        runtime::node* lamp{nullptr};
        runtime::node* disabled{nullptr};
    };
} // namespace

TEST_CASE("hidden nodes: the nodes asked for are disabled, and get their flag back once they are not")
{
    hiding_fixture fixture;
    editor::hidden_nodes hidden;
    hidden.hide({fixture.crate, fixture.lamp});
    CHECK_FALSE(fixture.crate->is_active());
    CHECK_FALSE(fixture.lamp->is_active());
    CHECK(hidden.hides(*fixture.crate));
    CHECK(hidden.own_active(*fixture.crate));
    CHECK(hidden.size() == 2);

    // Asked for again, the lamp alone: the crate is shown.
    hidden.hide({fixture.lamp});
    CHECK(fixture.crate->is_active());
    CHECK_FALSE(hidden.hides(*fixture.crate));
    CHECK_FALSE(fixture.lamp->is_active());

    hidden.lift();
    CHECK(fixture.lamp->is_active());
    CHECK(hidden.empty());
}

TEST_CASE("hidden nodes: a node disabled by itself stays so, hidden or shown")
{
    hiding_fixture fixture;
    editor::hidden_nodes hidden;
    hidden.hide({fixture.disabled, fixture.lamp});
    CHECK_FALSE(hidden.hides(*fixture.disabled));
    CHECK_FALSE(hidden.own_active(*fixture.disabled));
    hidden.lift();
    CHECK_FALSE(fixture.disabled->is_active());

    // Disabled while hidden, as a command does with the hiding lifted: showing it later does not enable it.
    editor::command_stack history;
    hidden.hide({fixture.lamp});
    hidden.lift();
    REQUIRE(history.execute(editor::make_active_command(*fixture.lamp, false)));
    hidden.hide({fixture.lamp});
    hidden.hide({});
    CHECK_FALSE(fixture.lamp->is_active());

    // And undone the same way, it is enabled again under the hiding.
    hidden.hide({fixture.lamp});
    hidden.lift();
    REQUIRE(history.undo());
    hidden.hide({fixture.lamp});
    CHECK_FALSE(fixture.lamp->is_active());
    CHECK(hidden.own_active(*fixture.lamp));
    hidden.hide({});
    CHECK(fixture.lamp->is_active());
}

TEST_CASE("hidden nodes: one node is shown for what has to read its flag, and hidden again when next asked for")
{
    hiding_fixture fixture;
    editor::hidden_nodes hidden;
    hidden.hide({fixture.crate, fixture.lamp});
    hidden.lift(*fixture.lamp);
    CHECK(fixture.lamp->is_active());
    CHECK_FALSE(hidden.hides(*fixture.lamp));
    CHECK_FALSE(fixture.crate->is_active());
    // One that is not hidden is left alone.
    hidden.lift(*fixture.disabled);
    CHECK_FALSE(fixture.disabled->is_active());

    hidden.hide({fixture.crate, fixture.lamp});
    CHECK_FALSE(fixture.lamp->is_active());
    hidden.lift();
    CHECK(fixture.lamp->is_active());
    CHECK(fixture.crate->is_active());
}

TEST_CASE("hidden nodes: a node hidden for two reasons is shown once neither asks for it")
{
    hiding_fixture fixture;
    editor::hidden_nodes hidden;
    // The lamp for its data layer and for its cell's HLOD, the crate for the HLOD alone.
    const std::vector<runtime::node*> layer{fixture.lamp};
    const std::vector<runtime::node*> both{fixture.lamp, fixture.crate, fixture.lamp};
    hidden.hide(both);
    CHECK(hidden.size() == 2);

    SUBCASE("the HLOD turned off first")
    {
        hidden.hide(layer);
        CHECK(fixture.crate->is_active());
    }
    SUBCASE("the layer shown first")
    {
        hidden.hide({fixture.crate, fixture.lamp});
        CHECK_FALSE(fixture.crate->is_active());
    }
    CHECK_FALSE(fixture.lamp->is_active());
    CHECK(hidden.own_active(*fixture.lamp));
    hidden.hide({});
    CHECK(fixture.lamp->is_active());
    CHECK(fixture.crate->is_active());
}

TEST_CASE("hidden nodes: a node destroyed while hidden is forgotten, and one made in its place is not hidden")
{
    hiding_fixture fixture;
    editor::hidden_nodes hidden;
    hidden.hide({fixture.lamp});
    const runtime::node_handle lamp = fixture.lamp->handle();
    fixture.level->destroy_node(*fixture.lamp);
    fixture.scenes.apply_deferred();
    REQUIRE_FALSE(lamp.is_valid());
    runtime::node& another = fixture.level->create_node("another");
    REQUIRE(another.handle().slot == lamp.slot);
    another.set_active(false);
    CHECK_FALSE(hidden.hides(another));
    hidden.lift();
    CHECK_FALSE(another.is_active());
    CHECK(hidden.empty());
}

TEST_CASE("hidden nodes: a scene saved with the hiding lifted is the scene as it was")
{
    tests::temporary_directory directory;
    hiding_fixture fixture;
    const std::filesystem::path shown = directory.path() / "shown.scene.json";
    const std::filesystem::path saved = directory.path() / "saved.scene.json";
    REQUIRE(editor::save_scene_as(*fixture.level, shown));

    editor::hidden_nodes hidden;
    hidden.hide({fixture.crate, fixture.lamp, fixture.disabled});
    hidden.lift();
    REQUIRE(editor::save_scene_as(*fixture.level, saved));
    hidden.hide({fixture.crate, fixture.lamp, fixture.disabled});
    CHECK_FALSE(fixture.crate->is_active());
    CHECK_FALSE(tests::read_file(shown).empty());
    CHECK(tests::read_file(saved) == tests::read_file(shown));
}
