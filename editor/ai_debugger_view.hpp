// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file ai_debugger_view.hpp
 * @brief What the AI Debugger panel shows: a timeline per agent of an AI
 *        recording (runtime/ai/ai_recorder.hpp), live or read from a file,
 *        and one agent's state on one frame, its behaviour tree shown
 *        through @ref editor::behavior_tree_view as it was then.
 *
 * A recording keeps each agent's changes frame by frame; a frame's view is
 * rebuilt from them (@c runtime::ai::ai_recording::frame_of) and laid over
 * the rows of the agent's tree asset, read from the file the recording
 * names, so the tree reads as it did on that frame with no instance.
 *
 * Device-free and ImGui-free: the unit tests build views from recordings
 * made by hand and by the engine's recorder, with no engine.
 */

#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include <assets/behavior_tree.hpp>
#include <core/math/dvec3.hpp>
#include <editor/behavior_tree_view.hpp>
#include <runtime/ai/ai_recorder.hpp>

namespace editor
{
    /** @brief One agent's line of the timeline: the frames where something changed or happened. */
    struct ai_timeline
    {
        std::uint32_t agent{0};
        std::string name;
        /** @brief The frames where its state changed, oldest first. */
        std::vector<std::uint64_t> changes;
        /** @brief The frames where something happened to it (a line logged, a shape drawn), oldest first. */
        std::vector<std::uint64_t> events;
    };

    /** @brief A line per agent of @p recording, in id order. */
    std::vector<ai_timeline> make_timelines(const runtime::ai::ai_recording& recording);

    /** @brief What the panel shows of one agent on one frame. */
    struct ai_frame_view
    {
        std::uint32_t agent{0};
        std::string name;
        std::uint64_t frame{0};
        /** @brief The frame's game time, in seconds of the recording. */
        double seconds{0.0};
        /** @brief Whether @ref tree was built: the agent ran a tree and its asset was read. */
        bool has_tree{false};
        /** @brief The behaviour tree as it was on the frame (statuses, active path, blackboard). */
        behavior_tree_view tree;
        /** @brief The blackboard on the frame, the tree's or the state tree's, in key order. */
        std::vector<blackboard_row> blackboard;
        runtime::ai::agent_snapshot state;
        std::vector<runtime::ai::recorded_entry> entries;
        std::vector<runtime::ai::recorded_shape> shapes;
    };

    /**
     * @brief Lays @p state, an agent's recorded state, over @p view, which
     *        @ref make_view built from the tree the agent ran: each node's
     *        status, the active path and the blackboard, as of frame
     *        @p frame.
     */
    void read_recorded(behavior_tree_view& view, const runtime::ai::agent_snapshot& state, std::uint64_t frame);

    /** @brief The blackboard of @p state as rows, in key order. */
    std::vector<blackboard_row> recorded_blackboard(const runtime::ai::agent_snapshot& state);

    /**
     * @brief The view of agent @p agent of @p recording on @p frame, its
     *        tree's rows from @p tree when non-null; none for an agent the
     *        recording lacks or a frame it no longer keeps.
     */
    std::optional<ai_frame_view> make_frame_view(const runtime::ai::ai_recording& recording,
                                                 std::uint32_t agent,
                                                 std::uint64_t frame,
                                                 const assets::behavior_tree* tree);

    /**
     * @brief The first frame kept on which agent @p agent's state passes
     *        @p test, the oldest first; none when it never does.
     */
    std::optional<std::uint64_t>
    first_frame_where(const runtime::ai::ai_recording& recording,
                      std::uint32_t agent,
                      const std::function<bool(const runtime::ai::agent_snapshot& state)>& test);

    /** @brief The blackboard value of @p key on @p view's frame as text, or empty when it holds none. */
    std::string blackboard_text(const ai_frame_view& view, const std::string& key);

    /**
     * @brief The line the panel and its rehearsal log for @p view: the frame,
     *        the active path and the value of @p key (@c "frame 42: guard >
     *        chase > follow, mode = \"chase\"").
     */
    std::string describe_frame(const ai_frame_view& view, const std::string& key);

    /**
     * @brief The line @ref describe_frame writes, from its parts: @p path as
     *        @ref describe_active_path gives it (empty when nothing runs) and
     *        @p value as @c runtime::ai::describe gives it (empty for none).
     */
    std::string
    describe_frame_line(std::uint64_t frame, const std::string& path, const std::string& key, const std::string& value);
} // namespace editor
