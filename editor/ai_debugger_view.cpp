// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <editor/ai_debugger_view.hpp>

#include <algorithm>
#include <utility>
#include <variant>

namespace editor
{
    namespace
    {
        // @p value as a blackboard holds it, a node (which a recording keeps by name) as nothing.
        runtime::ai::blackboard_value live_value(const runtime::ai::recorded_value& value)
        {
            return std::visit(
                [](const auto& held) -> runtime::ai::blackboard_value
                {
                    using held_type = std::decay_t<decltype(held)>;
                    if constexpr (std::is_same_v<held_type, runtime::ai::recorded_node>)
                    {
                        return std::monostate{};
                    }
                    else
                    {
                        return held;
                    }
                },
                value);
        }
    } // namespace

    std::vector<ai_timeline> make_timelines(const runtime::ai::ai_recording& recording)
    {
        std::vector<ai_timeline> lines;
        for (const runtime::ai::agent_track& track : recording.agents)
        {
            ai_timeline& line = lines.emplace_back();
            line.agent = track.agent.id;
            line.name = track.agent.name;
            for (const runtime::ai::agent_delta& delta : track.deltas)
            {
                runtime::ai::agent_delta state_only = delta;
                state_only.entries.clear();
                state_only.shapes.clear();
                if (!state_only.empty())
                {
                    line.changes.push_back(delta.frame);
                }
                if (!delta.entries.empty() || !delta.shapes.empty())
                {
                    line.events.push_back(delta.frame);
                }
            }
        }
        return lines;
    }

    std::vector<blackboard_row> recorded_blackboard(const runtime::ai::agent_snapshot& state)
    {
        std::vector<blackboard_row> rows;
        for (const auto& [key, value] : state.blackboard)
        {
            blackboard_row& row = rows.emplace_back();
            row.key = key;
            row.value = live_value(value);
            row.kind =
                std::holds_alternative<runtime::ai::recorded_node>(value) ? blackboard_kind::node : kind_of(row.value);
            row.text = runtime::ai::describe(value);
        }
        return rows;
    }

    void read_recorded(behavior_tree_view& view, const runtime::ai::agent_snapshot& state, std::uint64_t frame)
    {
        view.live = true;
        view.ticks = frame;
        for (behavior_tree_row& row : view.rows)
        {
            row.status =
                row.node < state.tree_statuses.size() ? state.tree_statuses[row.node] : runtime::ai::status::idle;
            row.on_active_path = false;
            row.running = false;
            // A recording keeps each node's last status, not the tick it was reached on: a node that has
            // answered counts as reached, so its status shows at full strength.
            row.reached = row.status != runtime::ai::status::idle;
            row.last_tick = row.reached ? frame : 0;
        }
        view.active_path.clear();
        for (const std::uint32_t node : state.tree_path)
        {
            if (node < view.row_of_node.size() && view.row_of_node[node] != behavior_tree_view::no_row)
            {
                const std::size_t row = view.row_of_node[node];
                view.rows[row].on_active_path = true;
                view.rows[row].running = true;
                view.active_path.push_back(row);
            }
        }
        view.root_status = view.rows.empty() ? runtime::ai::status::idle : view.rows.front().status;
        view.blackboard = recorded_blackboard(state);
    }

    std::optional<ai_frame_view> make_frame_view(const runtime::ai::ai_recording& recording,
                                                 std::uint32_t agent,
                                                 std::uint64_t frame,
                                                 const assets::behavior_tree* tree)
    {
        const runtime::ai::agent_track* track = recording.find(agent);
        std::optional<runtime::ai::agent_frame> recorded = recording.frame_of(agent, frame);
        if (track == nullptr || !recorded.has_value())
        {
            return std::nullopt;
        }
        ai_frame_view view;
        view.agent = agent;
        view.name = track->agent.name;
        view.frame = frame;
        const auto info =
            std::find_if(recording.frames.begin(),
                         recording.frames.end(),
                         [frame](const runtime::ai::ai_recording::frame_info& each) { return each.frame == frame; });
        view.seconds = info != recording.frames.end() ? info->seconds : 0.0;
        if (tree != nullptr && !tree->nodes.empty())
        {
            view.tree = make_view(*tree);
            read_recorded(view.tree, recorded->state, frame);
            view.has_tree = true;
        }
        view.blackboard = recorded_blackboard(recorded->state);
        view.state = std::move(recorded->state);
        view.entries = std::move(recorded->entries);
        view.shapes = std::move(recorded->shapes);
        return view;
    }

    std::optional<std::uint64_t>
    first_frame_where(const runtime::ai::ai_recording& recording,
                      std::uint32_t agent,
                      const std::function<bool(const runtime::ai::agent_snapshot& state)>& test)
    {
        const runtime::ai::agent_track* track = recording.find(agent);
        if (track == nullptr || recording.frames.empty() || !test)
        {
            return std::nullopt;
        }
        runtime::ai::agent_snapshot state = track->base;
        auto delta = track->deltas.begin();
        for (const runtime::ai::ai_recording::frame_info& each : recording.frames)
        {
            while (delta != track->deltas.end() && delta->frame <= each.frame)
            {
                runtime::ai::apply(state, *delta);
                ++delta;
            }
            if (test(state))
            {
                return each.frame;
            }
        }
        return std::nullopt;
    }

    std::string blackboard_text(const ai_frame_view& view, const std::string& key)
    {
        const auto found = view.state.blackboard.find(key);
        return found != view.state.blackboard.end() ? runtime::ai::describe(found->second) : std::string{};
    }

    std::string
    describe_frame_line(std::uint64_t frame, const std::string& path, const std::string& key, const std::string& value)
    {
        return "frame " + std::to_string(frame) + ": " + (path.empty() ? std::string{"nothing runs"} : path) + ", " +
               key + " = " + (value.empty() ? std::string{"nothing"} : value);
    }

    std::string describe_frame(const ai_frame_view& view, const std::string& key)
    {
        return describe_frame_line(view.frame,
                                   view.has_tree ? describe_active_path(view.tree) : std::string{},
                                   key,
                                   blackboard_text(view, key));
    }
} // namespace editor
