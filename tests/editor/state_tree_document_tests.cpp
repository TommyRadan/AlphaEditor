// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <doctest/doctest.h>

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <assets/state_tree.hpp>
#include <core/os/os.hpp>
#include <editor/state_tree_document.hpp>
#include <rendering_engine/render_world.hpp>
#include <runtime/ai/state_tree.hpp>
#include <runtime/components/state_tree_component.hpp>
#include <runtime/node.hpp>
#include <runtime/scene.hpp>
#include <runtime/scene_manager.hpp>
#include <tests/support/test_support.hpp>

namespace
{
    using json = nlohmann::ordered_json;
    using editor::state_leaf_kind;
    using editor::state_leaf_list;
    using editor::state_path;
    using trigger = assets::state_transition_trigger;

    // A three-state tree built through the document's edits, one step each, as the panel and its rehearsal build
    // one: wait (a delay into work), work (sets the mode, then on success into rest) and rest (a delay into wait).
    // The document's text after each step, the empty tree's first.
    std::vector<std::string> build_cycle(editor::state_tree_document& document)
    {
        std::vector<std::string> texts{document.text()};
        const auto step = [&]
        {
            document.settle();
            texts.push_back(document.text());
        };
        REQUIRE(document.rename_state({}, "cycle"));
        step();
        REQUIRE(document.add_state({}, "wait").has_value());
        step();
        REQUIRE(document.add_state({}, "work").has_value());
        step();
        REQUIRE(document.add_state({}, "rest").has_value());
        step();
        REQUIRE(document.set_blackboard_value("mode", "idle"));
        step();
        json set_mode = editor::make_leaf(state_leaf_kind::task, "set");
        set_mode["args"] = json{{"key", "mode"}, {"value", "work"}};
        REQUIRE(document.add_leaf({1}, state_leaf_list::tasks, set_mode).has_value());
        step();
        json wait = editor::make_transition(trigger::delay, "work");
        wait["seconds"] = 0.5;
        REQUIRE(document.add_transition({0}, wait).has_value());
        step();
        REQUIRE(document.add_transition({1}, editor::make_transition(trigger::success, "rest")).has_value());
        step();
        json rest = editor::make_transition(trigger::delay, "wait");
        rest["seconds"] = 0.5;
        REQUIRE(document.add_transition({2}, rest).has_value());
        step();
        return texts;
    }

    assets::state_tree parsed(const editor::state_tree_document& document)
    {
        editor::state_tree_diagnostic diagnostic;
        std::optional<assets::state_tree> tree = document.parse("test.statetree.json", diagnostic);
        REQUIRE_MESSAGE(tree.has_value(), diagnostic.message);
        return *tree;
    }
} // namespace

TEST_CASE("state tree document: a new tree is one state the engine reads")
{
    editor::state_tree_document document;
    document.reset();
    CHECK(document.state_name({}) == "root");
    CHECK(document.states().size() == 1);
    CHECK_FALSE(document.is_dirty());
    CHECK_FALSE(document.can_undo());
    const assets::state_tree tree = parsed(document);
    CHECK(tree.states.size() == 1);
}

TEST_CASE("state tree document: a three-state tree built step by step, each step undone and redone")
{
    editor::state_tree_document document;
    document.reset();
    const std::vector<std::string> texts = build_cycle(document);

    const assets::state_tree tree = parsed(document);
    REQUIRE(tree.states.size() == 4);
    CHECK(tree.states[0].name == "cycle");
    const std::uint32_t work = tree.find("work");
    REQUIRE(work != assets::no_state);
    REQUIRE(tree.states[work].tasks.size() == 1);
    CHECK(tree.states[work].tasks[0].leaf == "set");
    REQUIRE(tree.states[work].transitions.size() == 1);
    CHECK(tree.states[work].transitions[0].trigger == trigger::success);
    CHECK(tree.states[work].transitions[0].target == tree.find("rest"));
    const std::uint32_t wait = tree.find("wait");
    REQUIRE(tree.states[wait].transitions.size() == 1);
    CHECK(tree.states[wait].transitions[0].seconds == doctest::Approx(0.5f));
    CHECK(tree.blackboard.count("mode") == 1);

    // Every step undoes to the text before it and redoes to the text after it.
    for (std::size_t step = texts.size() - 1; step > 0; --step)
    {
        REQUIRE(document.can_undo());
        document.undo();
        CHECK(document.text() == texts[step - 1]);
    }
    CHECK_FALSE(document.can_undo());
    CHECK_FALSE(document.is_dirty());
    for (std::size_t step = 1; step < texts.size(); ++step)
    {
        REQUIRE(document.can_redo());
        document.redo();
        CHECK(document.text() == texts[step]);
    }
    CHECK_FALSE(document.can_redo());
}

TEST_CASE("state tree document: states named uniquely, renamed with their transitions, moved and removed")
{
    editor::state_tree_document document;
    document.reset();
    build_cycle(document);

    // A new state's name is made unique; a rename to a taken or empty name is refused.
    const std::optional<state_path> again = document.add_state({}, "wait");
    REQUIRE(again.has_value());
    CHECK(document.state_name(*again) == "wait2");
    CHECK(document.selection() == *again);
    CHECK_FALSE(document.rename_state(*again, "work"));
    CHECK_FALSE(document.rename_state(*again, ""));
    document.settle();

    // A rename follows into every transition that names the state.
    REQUIRE(document.rename_state({1}, "busy"));
    document.settle();
    CHECK(document.transition({0}, 0)->at("to") == "busy");
    CHECK(document.find_state("busy") == state_path{1});
    CHECK_FALSE(document.find_state("work").has_value());
    parsed(document);

    // A child below a child; a move among siblings.
    const std::optional<state_path> nested = document.add_state({1}, "inner");
    REQUIRE(nested.has_value());
    CHECK(*nested == state_path{1, 0});
    CHECK(document.child_count({1}) == 1);
    document.settle();
    const std::optional<state_path> moved = document.move_state({3}, 0);
    REQUIRE(moved.has_value());
    CHECK(*moved == state_path{0});
    CHECK(document.state_name({0}) == "wait2");
    CHECK(document.state_name({1}) == "wait");
    CHECK_FALSE(document.move_state({}, 0).has_value());
    document.settle();

    // Removing a state takes its descendants and every transition into any of them.
    REQUIRE(document.remove_state({2}));
    document.settle();
    CHECK_FALSE(document.find_state("busy").has_value());
    CHECK_FALSE(document.find_state("inner").has_value());
    CHECK(document.transition_count({1}) == 0);
    CHECK(document.state({1})->contains("transitions") == false);
    CHECK_FALSE(document.remove_state({}));
    parsed(document);

    document.undo();
    CHECK(document.find_state("inner") == state_path{2, 0});
    CHECK(document.transition({1}, 0)->at("to") == "busy");
}

TEST_CASE("state tree document: leaves, evaluators, transitions and the blackboard's defaults")
{
    editor::state_tree_document document;
    document.reset();
    build_cycle(document);

    // A condition to enter, an evaluator, a task replaced and moved, a leaf removed with its list.
    json is_set = editor::make_leaf(state_leaf_kind::condition, "is_set");
    is_set["args"] = json{{"key", "target"}};
    REQUIRE(document.add_leaf({0}, state_leaf_list::conditions, is_set) == std::optional<std::size_t>{0});
    REQUIRE(document.add_leaf({}, state_leaf_list::evaluators, editor::make_leaf(state_leaf_kind::script, "a.lua"))
                .has_value());
    CHECK(document.leaf_count({2}, state_leaf_list::evaluators) == 1);
    CHECK(document.content().at("evaluators").size() == 1);
    REQUIRE(
        document.add_leaf({1}, state_leaf_list::tasks, editor::make_leaf(state_leaf_kind::task, "log")).has_value());
    REQUIRE(document.move_leaf({1}, state_leaf_list::tasks, 1, 0));
    CHECK(editor::leaf_name_of(*document.leaf({1}, state_leaf_list::tasks, 0)) == "log");
    CHECK_FALSE(document.set_leaf({1}, state_leaf_list::tasks, 0, *document.leaf({1}, state_leaf_list::tasks, 0)));
    json logged = editor::make_leaf(state_leaf_kind::task, "log");
    logged["args"] = json{{"message", "working"}};
    REQUIRE(document.set_leaf({1}, state_leaf_list::tasks, 0, logged));
    CHECK(editor::describe_leaf(logged) == "log(message=\"working\")");
    REQUIRE(document.remove_leaf({}, state_leaf_list::evaluators, 0));
    CHECK_FALSE(document.content().contains("evaluators"));
    CHECK_FALSE(document.remove_leaf({}, state_leaf_list::evaluators, 0));
    document.settle();
    const assets::state_tree tree = parsed(document);
    CHECK(tree.states[tree.find("wait")].conditions.size() == 1);
    CHECK(tree.states[tree.find("work")].tasks.size() == 2);

    // Transitions: each trigger's defaults parse; replaced, moved and removed.
    for (const trigger each : {trigger::success, trigger::failure, trigger::condition, trigger::event, trigger::delay})
    {
        REQUIRE(document.add_transition({2}, editor::make_transition(each, "work")).has_value());
    }
    parsed(document);
    CHECK(editor::describe_transition(*document.transition({2}, 0)) == "after 0.5 s > wait");
    CHECK(editor::describe_transition(*document.transition({2}, 4)) == "on event event > work");
    REQUIRE(document.move_transition({2}, 5, 0));
    CHECK(document.transition({2}, 0)->at("on") == "delay");
    json event = editor::make_transition(trigger::event, "wait");
    event["event"] = "alarm";
    REQUIRE(document.set_transition({2}, 1, event));
    CHECK(editor::describe_transition(event) == "on event alarm > wait");
    while (document.transition_count({2}) > 0)
    {
        REQUIRE(document.remove_transition({2}, 0));
    }
    CHECK_FALSE(document.state({2})->contains("transitions"));
    document.settle();

    // The blackboard: a value of each form the file holds, renamed in place, refused when not one.
    REQUIRE(document.set_blackboard_value("alert", true));
    REQUIRE(document.set_blackboard_value("shots", 3));
    REQUIRE(document.set_blackboard_value("home", json::array({1.0, 2.0, 0.5})));
    CHECK_FALSE(document.set_blackboard_value("bad", json::array({1.0, 2.0})));
    CHECK_FALSE(document.set_blackboard_value("bad", json::object()));
    CHECK_FALSE(document.set_blackboard_value("", 1));
    CHECK_FALSE(document.set_blackboard_value("shots", 3));
    REQUIRE(document.rename_blackboard_key("alert", "alarmed"));
    CHECK_FALSE(document.rename_blackboard_key("alarmed", "shots"));
    CHECK(document.blackboard_keys() == std::vector<std::string>{"mode", "alarmed", "shots", "home"});
    REQUIRE(document.remove_blackboard_key("home"));
    CHECK_FALSE(document.remove_blackboard_key("home"));
    document.settle();
    const assets::state_tree with_board = parsed(document);
    CHECK(with_board.blackboard.size() == 3);
}

TEST_CASE("state tree document: the parser's error names its state")
{
    editor::state_tree_document document;
    document.reset();
    build_cycle(document);
    REQUIRE(document.set_transition({0}, 0, editor::make_transition(trigger::success, "nowhere")));
    editor::state_tree_diagnostic diagnostic;
    CHECK_FALSE(document.parse("test.statetree.json", diagnostic).has_value());
    CHECK(diagnostic.message.find("nowhere") != std::string::npos);
    REQUIRE(diagnostic.state.has_value());
    CHECK(*diagnostic.state == "wait");

    const editor::state_tree_diagnostic plain = editor::diagnose_state_tree_error("not a JSON object");
    CHECK_FALSE(plain.state.has_value());
}

TEST_CASE("state tree document: saved and opened again, unknown fields kept, with the dirty state following undo")
{
    const tests::temporary_directory directory;
    editor::state_tree_document document;
    document.reset();
    build_cycle(document);
    document.modify()["editor"] = json{{"zoom", 2}};
    document.settle();
    std::string error;
    CHECK_FALSE(document.save(error));
    CHECK_FALSE(document.save_as(core::os::path_to_utf8(directory.path() / "cycle.json"), error));
    CHECK(error.find(".statetree.json") != std::string::npos);
    const std::string path = core::os::path_to_utf8(directory.path() / "cycle.statetree.json");
    REQUIRE_MESSAGE(document.save_as(path, error), error);
    CHECK_FALSE(document.is_dirty());
    REQUIRE(document.add_state({}, "extra").has_value());
    CHECK(document.is_dirty());
    document.undo();
    CHECK_FALSE(document.is_dirty());

    editor::state_tree_document reopened;
    REQUIRE_MESSAGE(reopened.open(path, error), error);
    CHECK(reopened.path() == path);
    CHECK(reopened.states().size() == 4);
    CHECK(reopened.content()["editor"]["zoom"] == 2);
    CHECK_FALSE(reopened.can_undo());
    REQUIRE(runtime::ai::load_state_tree(path, nullptr, &error) != nullptr);

    const std::string other = core::os::path_to_utf8(directory.path() / "other.json");
    tests::temporary_directory scratch;
    CHECK_FALSE(
        reopened.open(core::os::path_to_utf8(scratch.write_file("x.statetree.json", "{\"format\": \"x\"}")), error));
    CHECK(error.find("not a state tree") != std::string::npos);
    CHECK_FALSE(reopened.open(other, error));
    CHECK(reopened.path() == path);
}

TEST_CASE("state tree document: the registered leaves' names")
{
    const std::vector<std::string> tasks = editor::registered_leaf_names(state_leaf_kind::task);
    const std::vector<std::string> conditions = editor::registered_leaf_names(state_leaf_kind::condition);
    for (const char* name : {"set", "clear", "log", "run_query"})
    {
        CHECK_MESSAGE(std::find(tasks.begin(), tasks.end(), name) != tasks.end(), name);
    }
    for (const char* name : {"is_set", "compare"})
    {
        CHECK_MESSAGE(std::find(conditions.begin(), conditions.end(), name) != conditions.end(), name);
    }
    CHECK(std::is_sorted(tasks.begin(), tasks.end()));
    CHECK(editor::registered_leaf_names(state_leaf_kind::script).empty());
}

TEST_CASE("state tree document: the live state of a tree ticked by hand, and the nodes carrying one")
{
    editor::state_tree_document document;
    document.reset();
    build_cycle(document);
    const auto tree = std::make_shared<const assets::state_tree>(parsed(document));

    rendering_engine::render_world world;
    runtime::scene_manager scenes{world};
    scenes.init();
    runtime::scene& level = scenes.load("level", runtime::load_mode::single);
    runtime::node& sentry = level.create_node(core::string_id{"sentry"});
    sentry.add_component(runtime::state_tree_component{tree});
    runtime::node& asleep = level.create_node(core::string_id{"asleep"});
    asleep.add_component(runtime::state_tree_component{tree});
    asleep.set_active(false);
    level.create_node(core::string_id{"crate"});
    const std::vector<runtime::node_handle> found = editor::state_tree_nodes(scenes);
    REQUIRE(found.size() == 1);
    CHECK(found[0] == sentry.handle());

    {
        runtime::ai::state_tree_instance instance{tree};
        editor::state_tree_live live = editor::read_state_tree(instance);
        CHECK(live.active_path.empty());
        CHECK(editor::describe_active_path(live).empty());

        // Through wait, work and rest, each seen as the leaf of the active path.
        std::vector<std::string> seen;
        for (int tick = 0; tick < 16; ++tick)
        {
            instance.tick(sentry, nullptr, 0.25f);
            live = editor::read_state_tree(instance);
            REQUIRE(live.active_path.size() == 2);
            CHECK(live.active_path[0] == "cycle");
            if (seen.empty() || seen.back() != live.active_path.back())
            {
                seen.push_back(live.active_path.back());
            }
        }
        REQUIRE(seen.size() >= 4);
        CHECK(seen[0] == "wait");
        CHECK(seen[1] == "work");
        CHECK(seen[2] == "rest");
        CHECK(seen[3] == "wait");
        CHECK(live.ticks == 16);
        CHECK(live.transitions >= 3);
        const auto mode = std::find_if(live.blackboard.begin(),
                                       live.blackboard.end(),
                                       [](const editor::blackboard_row& row) { return row.key == "mode"; });
        REQUIRE(mode != live.blackboard.end());
        CHECK(mode->text == "\"work\"");
        CHECK(editor::describe_active_path(live).rfind("cycle > ", 0) == 0);
        instance.stop(sentry, nullptr);
    }
    scenes.quit();
}
