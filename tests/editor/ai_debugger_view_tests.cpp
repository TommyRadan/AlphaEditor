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
#include <editor/ai_debugger_view.hpp>
#include <editor/behavior_tree_view.hpp>
#include <rendering_engine/render_world.hpp>
#include <runtime/ai/ai_recorder.hpp>
#include <runtime/ai/behavior_tree.hpp>
#include <runtime/components/behavior_tree_component.hpp>
#include <runtime/node.hpp>
#include <runtime/scene.hpp>
#include <runtime/scene_manager.hpp>

namespace
{
    namespace ai = runtime::ai;

    // A guard that patrols until its blackboard holds a target, then chases it.
    constexpr const char* k_guard_tree = R"({
        "format": "alphaengine.behavior_tree", "version": 1,
        "blackboard": {"mode": "idle"},
        "root": {"type": "selector", "name": "guard", "children": [
            {"type": "reactive_sequence", "name": "chase", "children": [
                {"type": "condition", "name": "sees", "condition": "is_set", "args": {"key": "target"}},
                {"type": "task", "name": "alarm", "task": "set", "args": {"key": "mode", "value": "chase"}},
                {"type": "wait", "name": "follow", "seconds": 10.0}
            ]},
            {"type": "sequence", "name": "patrol", "children": [
                {"type": "task", "name": "patrolling", "task": "set", "args": {"key": "mode", "value": "patrol"}},
                {"type": "wait", "name": "walk", "seconds": 2.0}
            ]}
        ]}
    })";

    assets::behavior_tree parse(const std::string& text)
    {
        std::string error;
        std::optional<assets::behavior_tree> tree = assets::parse_behavior_tree(text, "test", &error);
        REQUIRE_MESSAGE(tree.has_value(), error);
        return std::move(*tree);
    }

    // A guard ticked by hand on a node of a scene no engine made, recorded each frame as the engine records it.
    struct recorded_guard
    {
        recorded_guard()
        {
            scenes.init();
            guard = &scenes.persistent_scene().create_node(core::string_id{"guard"});
            intruder = &scenes.persistent_scene().create_node(core::string_id{"intruder"});
            guard->add_component(runtime::behavior_tree_component{tree});
        }

        ~recorded_guard()
        {
            scenes.quit();
        }

        recorded_guard(const recorded_guard&) = delete;
        recorded_guard& operator=(const recorded_guard&) = delete;

        ai::tree_instance& instance()
        {
            return *guard->get_component<runtime::behavior_tree_component>()->instance();
        }

        // Ticks and records one frame; how the live tree reads after it, as the rehearsal logs it.
        std::string frame()
        {
            runtime::tick_behavior_trees(scenes, 0.25f);
            recorder.capture(scenes, 0.25);
            const ai::blackboard_value* mode = instance().board().find("mode");
            return editor::describe_frame_line(recorder.frame() - 1,
                                               editor::describe_active_path(editor::make_view(instance())),
                                               "mode",
                                               mode != nullptr ? ai::describe(*mode) : std::string{});
        }

        std::shared_ptr<const assets::behavior_tree> tree{
            std::make_shared<const assets::behavior_tree>(parse(k_guard_tree))};
        rendering_engine::render_world world;
        runtime::scene_manager scenes{world};
        runtime::node* guard{nullptr};
        runtime::node* intruder{nullptr};
        ai::ai_recorder recorder;
    };
} // namespace

TEST_CASE("ai debugger view: a recorded frame shows the tree and blackboard as they were live on it")
{
    recorded_guard fixture;
    std::vector<std::string> live;
    for (int i = 0; i < 6; ++i)
    {
        live.push_back(fixture.frame());
    }
    fixture.instance().board().set("target", fixture.intruder->handle());
    for (int i = 0; i < 6; ++i)
    {
        live.push_back(fixture.frame());
    }
    const ai::ai_recording& recording = fixture.recorder.recording();
    REQUIRE(recording.agents.size() == 1);
    for (std::uint64_t frame = 1; frame <= live.size(); ++frame)
    {
        const std::optional<editor::ai_frame_view> view =
            editor::make_frame_view(recording, 1, frame, fixture.tree.get());
        REQUIRE(view.has_value());
        CHECK(view->has_tree);
        CHECK(editor::describe_frame(*view, "mode") == live[frame - 1]);
    }

    // The first frame the guard chased: its rows on the chase, the target a node by its name.
    const std::optional<std::uint64_t> chased = editor::first_frame_where(
        recording, 1, [](const ai::agent_snapshot& state) { return state.blackboard.contains("target"); });
    REQUIRE(chased.has_value());
    CHECK(*chased == 7);
    const std::optional<editor::ai_frame_view> view =
        editor::make_frame_view(recording, 1, *chased, fixture.tree.get());
    REQUIRE(view.has_value());
    CHECK(view->name == "guard");
    CHECK(view->seconds == doctest::Approx(1.75));
    CHECK(editor::describe_frame(*view, "mode") == "frame 7: guard > chase > follow, mode = \"chase\"");
    CHECK(editor::describe_active_path(view->tree) == "guard > chase > follow");
    const editor::behavior_tree_row& sees = view->tree.rows[view->tree.row_of_node[2]];
    CHECK(sees.status == ai::status::success);
    CHECK(sees.reached);
    CHECK_FALSE(sees.on_active_path);
    const auto target = std::find_if(view->blackboard.begin(),
                                     view->blackboard.end(),
                                     [](const editor::blackboard_row& row) { return row.key == "target"; });
    REQUIRE(target != view->blackboard.end());
    CHECK(target->kind == editor::blackboard_kind::node);
    CHECK(target->text == "node 'intruder'");
    CHECK(editor::blackboard_text(*view, "mode") == "\"chase\"");
    CHECK(view->tree.blackboard.size() == view->blackboard.size());

    // Without its tree, a frame still shows the blackboard; a frame or an agent the recording lacks shows nothing.
    const std::optional<editor::ai_frame_view> bare = editor::make_frame_view(recording, 1, 7, nullptr);
    REQUIRE(bare.has_value());
    CHECK_FALSE(bare->has_tree);
    CHECK(editor::describe_frame(*bare, "mode") == "frame 7: nothing runs, mode = \"chase\"");
    CHECK_FALSE(editor::make_frame_view(recording, 2, 7, fixture.tree.get()).has_value());
    CHECK_FALSE(editor::first_frame_where(recording, 1, [](const ai::agent_snapshot&) { return false; }).has_value());
}

TEST_CASE("ai debugger view: the timeline marks each agent's changes and events")
{
    recorded_guard fixture;
    fixture.frame();
    fixture.frame();
    fixture.recorder.log(*fixture.guard, "looked around");
    fixture.frame();
    fixture.recorder.log(*fixture.intruder, "made a noise");
    fixture.frame();
    const std::vector<editor::ai_timeline> lines = editor::make_timelines(fixture.recorder.recording());
    REQUIRE(lines.size() == 2);
    CHECK(lines[0].name == "guard");
    CHECK(lines[0].changes.front() == 1);
    CHECK(lines[0].events == std::vector<std::uint64_t>{3});
    CHECK(lines[1].name == "intruder");
    CHECK(lines[1].changes.empty());
    CHECK(lines[1].events == std::vector<std::uint64_t>{4});
    const std::optional<editor::ai_frame_view> view =
        editor::make_frame_view(fixture.recorder.recording(), 1, 3, fixture.tree.get());
    REQUIRE(view.has_value());
    REQUIRE(view->entries.size() == 1);
    CHECK(view->entries[0].text == "looked around");
}
