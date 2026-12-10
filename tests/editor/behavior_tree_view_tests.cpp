// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <doctest/doctest.h>

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <assets/behavior_tree.hpp>
#include <core/math/dvec3.hpp>
#include <core/math/vec3.hpp>
#include <core/vfs/vfs.hpp>
#include <editor/behavior_tree_view.hpp>
#include <rendering_engine/render_world.hpp>
#include <runtime/ai/behavior_tree.hpp>
#include <runtime/ai/blackboard.hpp>
#include <runtime/components/behavior_tree_component.hpp>
#include <runtime/node.hpp>
#include <runtime/scene.hpp>
#include <runtime/scene_manager.hpp>
#include <tests/support/test_support.hpp>

namespace
{
    namespace ai = runtime::ai;

    // The guard sample's tree (AlphaSamples' content/ai/guard.btree.json) with the engine's built-in leaves
    // alone, so it ticks with no navigation or scripting: a wait walks in place of each move_to, and a set
    // picks the waypoint in place of the Lua task.
    constexpr const char* k_guard_tree = R"({
        "format": "alphaengine.behavior_tree",
        "version": 1,
        "blackboard": {"alert": false},
        "root": {"type": "selector", "name": "guard", "children": [
            {"type": "reactive_sequence", "name": "chase", "children": [
                {"type": "condition", "name": "sees", "condition": "is_set", "args": {"key": "target"}},
                {"type": "task", "name": "alarm", "task": "set", "args": {"key": "mode", "value": "chase"}},
                {"type": "wait", "name": "follow", "seconds": 10.0}
            ]},
            {"type": "sequence", "name": "search", "children": [
                {"type": "condition", "name": "lost", "condition": "is_set", "args": {"key": "last_seen"}},
                {"type": "task", "name": "searching", "task": "set", "args": {"key": "mode", "value": "search"}},
                {"type": "wait", "name": "go_to_last_seen", "seconds": 1.0},
                {"type": "wait", "name": "look_around", "seconds": 1.0},
                {"type": "task", "name": "give_up", "task": "clear", "args": {"key": "last_seen"}}
            ]},
            {"type": "sequence", "name": "investigate", "children": [
                {"type": "condition", "name": "heard", "condition": "is_set", "args": {"key": "heard"}},
                {"type": "task", "name": "investigating", "task": "set",
                 "args": {"key": "mode", "value": "investigate"}},
                {"type": "wait", "name": "go_to_noise", "seconds": 1.0},
                {"type": "wait", "name": "listen", "seconds": 1.0},
                {"type": "task", "name": "forget_noise", "task": "clear", "args": {"key": "heard"}}
            ]},
            {"type": "sequence", "name": "patrol", "children": [
                {"type": "task", "name": "patrolling", "task": "set", "args": {"key": "mode", "value": "patrol"}},
                {"type": "task", "name": "next_waypoint", "task": "set",
                 "args": {"key": "waypoint", "value": [-11, -7, 0]}},
                {"type": "wait", "name": "walk", "seconds": 2.0},
                {"type": "wait", "name": "pause", "seconds": 0.5}
            ]}
        ]}
    })";

    // The guard sample's tree file as AlphaSamples ships it (content/ai/guard.btree.json).
    constexpr const char* k_guard_sample_file = R"({
    "format": "alphaengine.behavior_tree",
    "version": 1,
    "root": {
        "type": "selector",
        "name": "guard",
        "children": [
            {
                "type": "reactive_sequence",
                "name": "chase",
                "children": [
                    {"type": "condition", "name": "sees", "condition": "is_set", "args": {"key": "target"}},
                    {"type": "task", "name": "alarm", "task": "set", "args": {"key": "mode", "value": "chase"}},
                    {"type": "task", "name": "follow", "task": "move_to", "args": {"key": "target"}}
                ]
            },
            {
                "type": "sequence",
                "name": "search",
                "children": [
                    {"type": "condition", "name": "lost", "condition": "is_set", "args": {"key": "last_seen"}},
                    {"type": "task", "name": "searching", "task": "set", "args": {"key": "mode", "value": "search"}},
                    {"type": "task", "name": "go_to_last_seen", "task": "move_to", "args": {"key": "last_seen"}},
                    {"type": "wait", "name": "look_around", "seconds": 1.0},
                    {"type": "task", "name": "give_up", "task": "clear", "args": {"key": "last_seen"}}
                ]
            },
            {
                "type": "sequence",
                "name": "investigate",
                "children": [
                    {"type": "condition", "name": "heard", "condition": "is_set", "args": {"key": "heard"}},
                    {"type": "task", "name": "investigating", "task": "set", "args": {"key": "mode", "value": "investigate"}},
                    {"type": "task", "name": "go_to_noise", "task": "move_to", "args": {"key": "heard"}},
                    {"type": "wait", "name": "listen", "seconds": 1.0},
                    {"type": "task", "name": "forget_noise", "task": "clear", "args": {"key": "heard"}}
                ]
            },
            {
                "type": "sequence",
                "name": "patrol",
                "children": [
                    {"type": "task", "name": "patrolling", "task": "set", "args": {"key": "mode", "value": "patrol"}},
                    {"type": "task", "name": "next_waypoint", "script": "scripts/guard/next_waypoint.lua"},
                    {"type": "task", "name": "walk", "task": "move_to", "args": {"key": "waypoint"}},
                    {"type": "wait", "name": "pause", "seconds": 0.5}
                ]
            }
        ]
    }
})";

    assets::behavior_tree parse(const std::string& text)
    {
        std::string error;
        std::optional<assets::behavior_tree> tree = assets::parse_behavior_tree(text, "test", &error);
        REQUIRE_MESSAGE(tree.has_value(), error);
        return std::move(*tree);
    }

    // The labels of @p view's rows, in the order the panel lists them.
    std::vector<std::string> labels(const editor::behavior_tree_view& view)
    {
        std::vector<std::string> all;
        for (const editor::behavior_tree_row& row : view.rows)
        {
            all.push_back(editor::label_of(row));
        }
        return all;
    }

    // The row labelled @p label; fails the test when there is none.
    const editor::behavior_tree_row& row(const editor::behavior_tree_view& view, const std::string& label)
    {
        const auto found = std::find_if(view.rows.begin(),
                                        view.rows.end(),
                                        [&](const editor::behavior_tree_row& each) { return each.name == label; });
        REQUIRE_MESSAGE(found != view.rows.end(), label);
        return *found;
    }

    // The blackboard row of @p key, or null.
    const editor::blackboard_row* entry(const editor::behavior_tree_view& view, const std::string& key)
    {
        const auto found = std::find_if(view.blackboard.begin(),
                                        view.blackboard.end(),
                                        [&](const editor::blackboard_row& each) { return each.key == key; });
        return found != view.blackboard.end() ? &*found : nullptr;
    }

    bool contains(const std::vector<std::string>& lines, const std::string& line)
    {
        return std::find(lines.begin(), lines.end(), line) != lines.end();
    }

    // A guard ticked by hand on a node of a scene no engine made, as the engine's behavior_trees system ticks it.
    struct guard_fixture
    {
        guard_fixture()
        {
            scenes.init();
            guard = &scenes.persistent_scene().create_node(core::string_id{"guard"});
            intruder = &scenes.persistent_scene().create_node(core::string_id{"intruder"});
            instance =
                std::make_unique<ai::tree_instance>(std::make_shared<const assets::behavior_tree>(parse(k_guard_tree)));
        }

        ~guard_fixture()
        {
            instance.reset();
            scenes.quit();
        }

        guard_fixture(const guard_fixture&) = delete;
        guard_fixture& operator=(const guard_fixture&) = delete;

        // Ticks the tree once, @p delta seconds on, and returns the panel's view of it after the tick.
        editor::behavior_tree_view tick(float delta = 0.25f)
        {
            instance->tick(*guard, nullptr, delta);
            return editor::make_view(*instance);
        }

        // Ticks until the blackboard's mode reads @p mode, at most @p limit ticks; the view then.
        editor::behavior_tree_view tick_until_mode(const std::string& mode, int limit = 64)
        {
            editor::behavior_tree_view view = editor::make_view(*instance);
            for (int i = 0; i < limit && instance->board().get_string("mode") != mode; ++i)
            {
                view = tick();
            }
            REQUIRE(instance->board().get_string("mode") == mode);
            return view;
        }

        rendering_engine::render_world world;
        runtime::scene_manager scenes{world};
        runtime::node* guard{nullptr};
        runtime::node* intruder{nullptr};
        std::unique_ptr<ai::tree_instance> instance;
    };
} // namespace

TEST_CASE("behaviour tree view: the rows list a tree asset's nodes depth first with their types and names")
{
    const editor::behavior_tree_view view = editor::make_view(parse(k_guard_tree));

    REQUIRE(view.rows.size() == 22);
    CHECK(labels(view) ==
          std::vector<std::string>{"guard",   "chase",        "sees",      "alarm",           "follow",
                                   "search",  "lost",         "searching", "go_to_last_seen", "look_around",
                                   "give_up", "investigate",  "heard",     "investigating",   "go_to_noise",
                                   "listen",  "forget_noise", "patrol",    "patrolling",      "next_waypoint",
                                   "walk",    "pause"});
    const editor::behavior_tree_row& root = view.rows[0];
    CHECK(root.type == "selector");
    CHECK(root.depth == 0);
    CHECK(root.children == std::vector<std::size_t>{1, 5, 11, 17});
    CHECK(row(view, "chase").type == "reactive_sequence");
    CHECK(row(view, "chase").depth == 1);
    CHECK(row(view, "sees").type == "condition");
    CHECK(row(view, "sees").depth == 2);
    CHECK(row(view, "sees").detail == "is_set (key = \"target\")");
    CHECK(row(view, "alarm").detail == "set (key = \"mode\", value = \"chase\")");
    CHECK(row(view, "next_waypoint").detail == "set (key = \"waypoint\", value = (-11, -7, 0))");
    CHECK(row(view, "follow").type == "wait");
    CHECK(row(view, "follow").detail == "10 s");
    CHECK(row(view, "pause").detail == "0.5 s");
    CHECK(row(view, "patrol").children.size() == 4);
    for (std::size_t index = 0; index < view.rows.size(); ++index)
    {
        CHECK(view.row_of_node[view.rows[index].node] == index);
    }

    // Without an instance nothing runs, and the blackboard is what the tree starts from.
    CHECK_FALSE(view.live);
    CHECK(view.active_path.empty());
    CHECK(std::all_of(view.rows.begin(),
                      view.rows.end(),
                      [](const editor::behavior_tree_row& each)
                      { return each.status == ai::status::idle && !each.running && !each.on_active_path; }));
    REQUIRE(view.blackboard.size() == 1);
    CHECK(view.blackboard[0].key == "alert");
    CHECK(view.blackboard[0].kind == editor::blackboard_kind::boolean);
    CHECK(view.blackboard[0].text == "false");
}

TEST_CASE("behaviour tree view: the details name each node type's settings")
{
    const editor::behavior_tree_view view = editor::make_view(parse(R"({
        "format": "alphaengine.behavior_tree", "version": 1,
        "root": {"type": "parallel", "name": "both", "success": "one", "children": [
            {"type": "repeat", "name": "thrice", "count": 3, "child": {"type": "inverter", "child":
                {"type": "task", "name": "scripted", "script": "scripts/ai/patrol.lua"}}},
            {"type": "repeat", "name": "always", "child": {"type": "cooldown", "seconds": 2,
                "child": {"type": "timeout", "seconds": 0.25, "child": {"type": "wait", "seconds": 1}}}}
        ]}
    })"));

    CHECK(row(view, "both").detail == "succeeds once one child has");
    CHECK(row(view, "thrice").detail == "3 times");
    CHECK(row(view, "always").detail == "for ever");
    CHECK(row(view, "scripted").detail == "script scripts/ai/patrol.lua");
    REQUIRE(view.rows.size() == 8);
    // A node without a name is labelled by its type.
    CHECK(editor::label_of(view.rows[2]) == "inverter");
    CHECK(view.rows[2].detail.empty());
    CHECK(view.rows[3].depth == 3);
    CHECK(view.rows[5].type == "cooldown");
    CHECK(view.rows[5].detail == "2 s");
    CHECK(view.rows[6].detail == "0.25 s");
}

TEST_CASE("behaviour tree view: a utility selector's children show what scores them and the scores they get")
{
    const auto tree = std::make_shared<const assets::behavior_tree>(parse(R"({
        "format": "alphaengine.behavior_tree", "version": 1, "blackboard": {"hunger": 0.8, "tired": 0.3},
        "root": {"type": "utility_selector", "name": "day", "hysteresis": 0.1, "cooldown": 2, "children": [
            {"type": "wait", "name": "eat", "seconds": 5, "utility": {"weight": 2, "considerations": [
                {"name": "hunger", "input": "blackboard", "key": "hunger"},
                {"input": "distance", "key": "table", "range": [0, 20], "invert": true}]}},
            {"type": "wait", "name": "sleep", "seconds": 5, "utility": {"considerations": [
                {"input": "blackboard", "key": "tired"}]}},
            {"type": "wait", "name": "idle", "seconds": 5}
        ]}
    })"));
    editor::behavior_tree_view view = editor::make_view(*tree);
    CHECK(row(view, "day").detail == "hysteresis 0.1, cooldown 2 s");
    CHECK(row(view, "day").utility.empty());
    CHECK(row(view, "eat").detail == "5 s");
    CHECK(row(view, "eat").utility == "weight 2: hunger, distance table");
    CHECK(row(view, "sleep").utility == "weight 1: blackboard tired");
    CHECK(row(view, "idle").utility == "weight 1");
    CHECK(row(view, "eat").score < 0.0f);

    rendering_engine::render_world world;
    runtime::scene_manager scenes{world};
    scenes.init();
    runtime::node& villager = scenes.persistent_scene().create_node(core::string_id{"villager"});
    runtime::node& table = scenes.persistent_scene().create_node(core::string_id{"table"});
    table.set_world_position(core::math::dvec3{0.0, 10.0, 0.0});
    {
        ai::tree_instance instance{tree};
        instance.board().set("table", table.handle());
        instance.tick(villager, nullptr, 0.25f);
        view = editor::make_view(instance);
        // Two considerations, 0.8 and 0.5, each raised by (1 - a) * a / 2, times the weight.
        CHECK(row(view, "eat").score == doctest::Approx((0.8f + 0.2f * 0.4f) * (0.5f + 0.5f * 0.25f) * 2.0f));
        CHECK(row(view, "sleep").score == doctest::Approx(0.3f));
        CHECK(row(view, "idle").score == doctest::Approx(1.0f));
        CHECK(row(view, "day").score < 0.0f);
        CHECK(editor::describe_active_path(view) == "day > eat");
    }
    scenes.quit();
}

TEST_CASE("behaviour tree view: a malformed tree built in code still makes a view of what is reached")
{
    assets::behavior_tree tree;
    tree.nodes.resize(4);
    tree.nodes[0].type = assets::behavior_node_type::sequence;
    tree.nodes[0].children = {1, 9, 1};
    tree.nodes[1].type = assets::behavior_node_type::selector;
    tree.nodes[1].children = {0, 3};
    tree.nodes[3].type = assets::behavior_node_type::wait;

    const editor::behavior_tree_view view = editor::make_view(tree);

    REQUIRE(view.rows.size() == 3);
    CHECK(view.rows[0].children == std::vector<std::size_t>{1});
    CHECK(view.rows[1].children == std::vector<std::size_t>{2});
    CHECK(view.rows[2].node == 3);
    CHECK(view.row_of_node[2] == editor::behavior_tree_view::no_row);
    CHECK(editor::make_view(assets::behavior_tree{}).rows.empty());
}

TEST_CASE("behaviour tree view: the guard sample's tree file shows its structure without an instance")
{
    tests::temporary_directory content;
    content.write_file("ai/guard.btree.json", k_guard_sample_file);
    content.write_file("ai/broken.btree.json", R"({"format": "alphaengine.behavior_tree", "version": 1})");
    REQUIRE(core::default_vfs().mount_count() == 0);
    core::default_vfs().mount_directory(content.path());
    std::string error;
    const std::optional<assets::behavior_tree> tree = editor::read_behavior_tree("ai/guard.btree.json", error);
    std::string missing_error;
    const std::optional<assets::behavior_tree> missing =
        editor::read_behavior_tree("ai/none.btree.json", missing_error);
    std::string broken_error;
    const std::optional<assets::behavior_tree> broken =
        editor::read_behavior_tree("ai/broken.btree.json", broken_error);
    core::default_vfs().unmount_all();

    REQUIRE_MESSAGE(tree.has_value(), error);
    CHECK_FALSE(missing.has_value());
    CHECK(missing_error.find("'ai/none.btree.json' could not be read") == 0);
    CHECK_FALSE(broken.has_value());
    CHECK(broken_error.find("'ai/broken.btree.json' is not a behaviour tree") == 0);
    const editor::behavior_tree_view view = editor::make_view(*tree);
    REQUIRE(view.rows.size() == 22);
    CHECK(view.rows[0].type == "selector");
    CHECK(view.rows[0].name == "guard");
    std::vector<std::string> branches;
    for (const std::size_t child : view.rows[0].children)
    {
        branches.push_back(editor::label_of(view.rows[child]));
    }
    CHECK(branches == std::vector<std::string>{"chase", "search", "investigate", "patrol"});
    CHECK(row(view, "follow").detail == "move_to (key = \"target\")");
    CHECK(row(view, "next_waypoint").detail == "script scripts/guard/next_waypoint.lua");
    CHECK(row(view, "look_around").detail == "1 s");
    CHECK_FALSE(view.live);
    CHECK(view.blackboard.empty());
}

TEST_CASE("behaviour tree view: the live state follows an instance through patrol, investigate, chase and search")
{
    guard_fixture fixture;

    // Before the first tick, every node is idle and nothing runs.
    editor::behavior_tree_view view = editor::make_view(*fixture.instance);
    CHECK(view.live);
    CHECK(view.ticks == 0);
    CHECK(view.active_path.empty());
    CHECK(row(view, "guard").status == ai::status::idle);

    // Patrol: nothing seen or heard, so every branch above it fails and it walks.
    editor::behavior_tree_view before = view;
    view = fixture.tick();
    CHECK(view.ticks == 1);
    CHECK(view.root_status == ai::status::running);
    CHECK(editor::describe_active_path(view) == "guard > patrol > walk");
    CHECK(row(view, "walk").on_active_path);
    CHECK(row(view, "walk").running);
    CHECK(row(view, "chase").status == ai::status::failure);
    CHECK(row(view, "chase").reached);
    CHECK_FALSE(row(view, "chase").on_active_path);
    CHECK(row(view, "patrolling").status == ai::status::success);
    CHECK(row(view, "pause").status == ai::status::idle);
    CHECK_FALSE(row(view, "pause").reached);
    REQUIRE(entry(view, "mode") != nullptr);
    CHECK(entry(view, "mode")->text == "\"patrol\"");
    std::vector<std::string> changes = editor::describe_changes(before, view);
    CHECK(contains(changes, "active path: guard > patrol > walk"));
    CHECK(contains(changes, "mode = \"patrol\""));
    CHECK(contains(changes, "waypoint = (-11, -7, 0)"));

    // Investigate: a noise is heard (perception writes "heard"; here the panel's edit does), and the selector
    // stops the walk for the higher branch on the next tick.
    REQUIRE(editor::write_blackboard(fixture.instance->board(), "heard", core::math::vec3{-6.0f, -5.0f, 0.0f}));
    before = editor::make_view(*fixture.instance);
    view = fixture.tick();
    CHECK(editor::describe_active_path(view) == "guard > investigate > go_to_noise");
    CHECK(entry(view, "mode")->text == "\"investigate\"");
    CHECK_FALSE(row(view, "walk").running);
    CHECK_FALSE(row(view, "walk").reached);
    CHECK_FALSE(row(view, "walk").on_active_path);
    CHECK(row(view, "walk").last_tick == 1);
    CHECK_FALSE(row(view, "patrol").reached);
    changes = editor::describe_changes(before, view);
    CHECK(contains(changes, "active path: guard > investigate > go_to_noise"));
    CHECK(contains(changes, "mode = \"investigate\""));

    // The noise investigated and forgotten, the guard patrols again.
    before = view;
    view = fixture.tick_until_mode("patrol");
    CHECK(entry(view, "heard") == nullptr);
    CHECK(contains(editor::describe_changes(before, view), "heard erased"));

    // Chase: the intruder is seen.
    REQUIRE(editor::write_blackboard(fixture.instance->board(), "target", fixture.intruder->handle()));
    before = editor::make_view(*fixture.instance);
    view = fixture.tick();
    CHECK(editor::describe_active_path(view) == "guard > chase > follow");
    CHECK(entry(view, "mode")->text == "\"chase\"");
    CHECK(entry(view, "target")->kind == editor::blackboard_kind::node);
    CHECK(row(view, "follow").running);
    CHECK(row(view, "sees").status == ai::status::success);
    CHECK(row(view, "sees").reached);

    // Search: the intruder slips away, so the chase's condition stops holding and the guard goes where it last
    // saw it.
    fixture.instance->board().erase("target");
    REQUIRE(editor::write_blackboard(fixture.instance->board(), "last_seen", core::math::vec3{4.0f, 2.0f, 0.0f}));
    before = view;
    view = fixture.tick();
    CHECK(editor::describe_active_path(view) == "guard > search > go_to_last_seen");
    CHECK(entry(view, "mode")->text == "\"search\"");
    CHECK(row(view, "sees").status == ai::status::failure);
    CHECK(row(view, "chase").status == ai::status::failure);
    CHECK_FALSE(row(view, "follow").running);
    changes = editor::describe_changes(before, view);
    CHECK(contains(changes, "active path: guard > search > go_to_last_seen"));
    CHECK(contains(changes, "mode = \"search\""));
    CHECK(contains(changes, "target erased"));
    CHECK(contains(changes, "last_seen = (4, 2, 0)"));

    // A number's or a vector's change is left out of the log; the path standing still is not reported.
    before = view;
    REQUIRE(editor::write_blackboard(fixture.instance->board(), "last_seen", core::math::vec3{5.0f, 2.0f, 0.0f}));
    view = editor::make_view(*fixture.instance);
    CHECK(editor::describe_changes(before, view).empty());

    // The search done, the guard patrols again.
    view = fixture.tick_until_mode("patrol");
    CHECK(entry(view, "last_seen") == nullptr);
    CHECK(editor::describe_active_path(view).rfind("guard > patrol", 0) == 0);
}

TEST_CASE("behaviour tree view: the panel's blackboard edits are written back to the instance")
{
    guard_fixture fixture;
    ai::blackboard& board = fixture.instance->board();
    fixture.tick();
    const std::uint64_t version = board.version();

    // An edit that changes nothing, or names no key, leaves the blackboard alone.
    CHECK_FALSE(editor::write_blackboard(board, "mode", std::string{"patrol"}));
    CHECK_FALSE(editor::write_blackboard(board, "", true));
    CHECK(board.version() == version);

    // Each editable kind is written, and the next view shows it.
    CHECK(editor::write_blackboard(board, "alert", true));
    CHECK(editor::write_blackboard(board, "mode", std::string{"idle"}));
    CHECK(editor::write_blackboard(board, "speed", 2.5));
    CHECK(editor::write_blackboard(board, "waypoint", core::math::vec3{1.0f, 2.0f, 3.0f}));
    CHECK(board.version() > version);
    editor::behavior_tree_view view = editor::make_view(*fixture.instance);
    CHECK(entry(view, "alert")->text == "true");
    CHECK(entry(view, "mode")->text == "\"idle\"");
    CHECK(entry(view, "speed")->kind == editor::blackboard_kind::number);
    CHECK(entry(view, "speed")->text == "2.5");
    CHECK(entry(view, "waypoint")->text == "(1, 2, 3)");

    // A key added holds its kind's default, and one held already is not replaced.
    CHECK(editor::add_blackboard_key(board, "count", editor::blackboard_kind::number));
    CHECK(editor::add_blackboard_key(board, "where", editor::blackboard_kind::vector));
    CHECK_FALSE(editor::add_blackboard_key(board, "alert", editor::blackboard_kind::string));
    CHECK_FALSE(editor::add_blackboard_key(board, "", editor::blackboard_kind::boolean));
    view = editor::make_view(*fixture.instance);
    CHECK(entry(view, "count")->text == "0");
    CHECK(entry(view, "where")->text == "(0, 0, 0)");
    CHECK(entry(view, "alert")->kind == editor::blackboard_kind::boolean);

    // The tree reads what was written: a noise written by hand sends the guard to investigate.
    CHECK(editor::write_blackboard(board, "heard", core::math::vec3{0.0f, 0.0f, 0.0f}));
    view = fixture.tick();
    CHECK(editor::describe_active_path(view) == "guard > investigate > go_to_noise");
}

TEST_CASE("behaviour tree view: blackboard kinds, their defaults and which the panel edits")
{
    using editor::blackboard_kind;
    CHECK(editor::kind_of(ai::blackboard_value{}) == blackboard_kind::nothing);
    CHECK(editor::kind_of(ai::blackboard_value{true}) == blackboard_kind::boolean);
    CHECK(editor::kind_of(ai::blackboard_value{1.0}) == blackboard_kind::number);
    CHECK(editor::kind_of(ai::blackboard_value{std::string{"a"}}) == blackboard_kind::string);
    CHECK(editor::kind_of(ai::blackboard_value{core::math::vec3{}}) == blackboard_kind::vector);
    CHECK(editor::kind_of(ai::blackboard_value{runtime::node_handle{}}) == blackboard_kind::node);
    for (const blackboard_kind kind :
         {blackboard_kind::boolean, blackboard_kind::number, blackboard_kind::string, blackboard_kind::vector})
    {
        CHECK(editor::is_editable(kind));
        CHECK(editor::kind_of(editor::default_value(kind)) == kind);
    }
    CHECK_FALSE(editor::is_editable(blackboard_kind::node));
    CHECK_FALSE(editor::is_editable(blackboard_kind::nothing));
    CHECK(editor::kind_of(editor::default_value(blackboard_kind::node)) == blackboard_kind::nothing);
    CHECK(std::string{editor::kind_name(blackboard_kind::vector)} == "vector");
}

TEST_CASE("behaviour tree view: the nodes carrying a behaviour tree in the enabled scenes")
{
    rendering_engine::render_world world;
    runtime::scene_manager scenes{world};
    scenes.init();
    const auto tree = std::make_shared<const assets::behavior_tree>(parse(k_guard_tree));
    runtime::scene& level = scenes.load("level", runtime::load_mode::single);
    runtime::node& guard = level.create_node(core::string_id{"guard"});
    guard.add_component(runtime::behavior_tree_component{tree});
    runtime::node& asleep = level.create_node(core::string_id{"asleep"});
    asleep.add_component(runtime::behavior_tree_component{tree});
    asleep.set_active(false);
    level.create_node(core::string_id{"crate"});
    runtime::scene& other = scenes.load("other", runtime::load_mode::additive);
    other.create_node(core::string_id{"elsewhere"}).add_component(runtime::behavior_tree_component{tree});
    scenes.set_enabled(other, false);

    const std::vector<runtime::node_handle> found = editor::behavior_tree_nodes(scenes);

    REQUIRE(found.size() == 1);
    CHECK(found[0] == guard.handle());
    scenes.quit();
}
