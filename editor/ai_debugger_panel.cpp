// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#define LOG_CATEGORY "editor"

#ifdef ALPHAENGINE_HAS_IMGUI

#include <editor/editor_layer.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string>

#include <imgui.h>

#include <core/log.hpp>
#include <core/math/vec3.hpp>
#include <core/os/os.hpp>
#include <rendering_engine/debug_draw/debug_draw.hpp>
#include <rendering_engine/render_world.hpp>
#include <rendering_engine/renderer.hpp>
#include <runtime/ai/ai_recorder.hpp>
#include <runtime/components/behavior_tree_component.hpp>
#include <runtime/engine.hpp>
#include <runtime/engine_services.hpp>
#include <runtime/node.hpp>

namespace editor
{
    namespace
    {
        // The frames the rehearsal plays on after the guard first sees the intruder, before it scrubs back.
        constexpr int rehearsal_frames_after_sighting = 90;
        // The frames after Play the rehearsal waits for the sighting before it fails.
        constexpr int rehearsal_frame_limit = 6000;
        // The agent and the target the rehearsal follows, and the blackboard key it logs.
        constexpr const char* rehearsal_agent = "guard";
        constexpr const char* rehearsal_target = "intruder";
        constexpr const char* rehearsal_key = "mode";

        constexpr ImU32 k_change_colour = IM_COL32(120, 170, 255, 200);
        constexpr ImU32 k_event_colour = IM_COL32(255, 200, 80, 230);
        constexpr ImU32 k_cursor_colour = IM_COL32(255, 255, 255, 255);

        core::math::vec3 colour_of(const core::math::vec4& colour)
        {
            return core::math::vec3{colour.x, colour.y, colour.z};
        }
    } // namespace

    runtime::ai::ai_recorder* editor_layer::ai_recorder() const
    {
        return m_engine != nullptr ? m_engine->services().ai_recorder : nullptr;
    }

    const runtime::ai::ai_recording* editor_layer::ai_debugger_recording() const
    {
        const ai_debugger_panel_state& state = m_ai_debugger;
        if (!state.live)
        {
            return state.loaded.has_value() ? &*state.loaded : nullptr;
        }
        const runtime::ai::ai_recorder* recorder = ai_recorder();
        return recorder != nullptr ? &recorder->recording() : nullptr;
    }

    const assets::behavior_tree* editor_layer::ai_debugger_tree(const std::string& reference)
    {
        if (reference.empty())
        {
            return nullptr;
        }
        auto found = m_ai_debugger.trees.find(reference);
        if (found == m_ai_debugger.trees.end())
        {
            std::string error;
            std::shared_ptr<const assets::behavior_tree> tree =
                runtime::ai::load_behavior_tree(reference, &m_context->asset_database(), &error);
            if (!tree)
            {
                LOG_WRN("editor: AI debugger: %s", error.c_str());
            }
            found = m_ai_debugger.trees.emplace(reference, std::move(tree)).first;
        }
        return found->second.get();
    }

    std::optional<ai_frame_view> editor_layer::ai_debugger_view_of(const runtime::ai::ai_recording& recording,
                                                                   std::uint32_t agent,
                                                                   std::uint64_t frame)
    {
        const runtime::ai::agent_track* track = recording.find(agent);
        if (track == nullptr)
        {
            return std::nullopt;
        }
        return make_frame_view(recording, agent, frame, ai_debugger_tree(track->agent.tree));
    }

    bool editor_layer::open_ai_recording(const std::string& path)
    {
        ai_debugger_panel_state& state = m_ai_debugger;
        std::string error;
        std::optional<runtime::ai::ai_recording> read = runtime::ai::load_ai_recording(path, &error);
        if (!read.has_value())
        {
            state.message = error;
            return false;
        }
        state.loaded = std::move(read);
        state.file = path;
        state.live = false;
        state.follow = false;
        state.frame = state.loaded->frames.empty() ? 0 : state.loaded->frames.front().frame;
        state.message.clear();
        return true;
    }

    void editor_layer::draw_ai_debugger_shapes()
    {
        if (!m_show.ai_debugger || !m_ai_debugger.view.has_value() || m_engine == nullptr || !m_engine->renderer)
        {
            return;
        }
        rendering_engine::render_world& world = m_engine->renderer->world();
        const core::math::dvec3 origin = world.render_origin();
        const auto at = [&origin](const core::math::dvec3& point) { return core::math::vec3{point - origin}; };
        const ai_frame_view& view = *m_ai_debugger.view;
        const core::math::vec3 path_colour{0.3f, 0.75f, 1.0f};
        for (std::size_t i = 1; i < view.state.path.size(); ++i)
        {
            rendering_engine::debug_draw::line(world, at(view.state.path[i - 1]), at(view.state.path[i]), path_colour);
        }
        if (view.state.destination.has_value())
        {
            rendering_engine::debug_draw::sphere(world, at(*view.state.destination), 0.3f, path_colour);
        }
        for (const runtime::ai::recorded_shape& shape : view.shapes)
        {
            const core::math::vec3 colour = colour_of(shape.color);
            switch (shape.shape)
            {
            case runtime::ai::recorded_shape::kind::line:
                rendering_engine::debug_draw::line(world, at(shape.from), at(shape.to), colour);
                break;
            case runtime::ai::recorded_shape::kind::sphere:
                rendering_engine::debug_draw::sphere(world, at(shape.from), shape.radius, colour);
                break;
            case runtime::ai::recorded_shape::kind::point:
                rendering_engine::debug_draw::sphere(world, at(shape.from), 0.15f, colour);
                break;
            case runtime::ai::recorded_shape::kind::text:
                rendering_engine::debug_draw::text(world, at(shape.from), shape.text, colour);
                break;
            }
        }
    }

    void editor_layer::draw_ai_debugger_timeline(const runtime::ai::ai_recording& recording)
    {
        ai_debugger_panel_state& state = m_ai_debugger;
        const std::uint64_t first = recording.frames.front().frame;
        const std::uint64_t last = recording.frames.back().frame;
        state.frame = std::clamp(state.frame, first, last);
        if (state.live && state.follow)
        {
            state.frame = last;
        }
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderScalar("##frame", ImGuiDataType_U64, &state.frame, &first, &last, "frame %llu"))
        {
            state.follow = false;
        }
        // A line per agent, its changes and events marked along the frames kept, the selected frame as a cursor.
        const float width = ImGui::GetContentRegionAvail().x;
        const float row_height = ImGui::GetTextLineHeight();
        const double span = static_cast<double>(std::max<std::uint64_t>(last - first, 1));
        const auto x_of = [&](std::uint64_t frame)
        { return static_cast<float>(static_cast<double>(frame - first) / span) * width; };
        for (const ai_timeline& line : make_timelines(recording))
        {
            ImGui::PushID(static_cast<int>(line.agent));
            const bool selected = line.agent == state.agent;
            if (ImGui::Selectable(line.name.c_str(), selected))
            {
                state.agent = line.agent;
            }
            const ImVec2 corner = ImGui::GetCursorScreenPos();
            ImGui::InvisibleButton("##timeline", ImVec2{std::max(width, 1.0f), row_height});
            if (ImGui::IsItemActive() && width > 0.0f)
            {
                const float t = std::clamp((ImGui::GetIO().MousePos.x - corner.x) / width, 0.0f, 1.0f);
                state.frame = first + static_cast<std::uint64_t>(std::llround(t * span));
                state.agent = line.agent;
                state.follow = false;
            }
            ImDrawList* draw = ImGui::GetWindowDrawList();
            draw->AddRectFilled(
                corner, ImVec2{corner.x + width, corner.y + row_height}, IM_COL32(255, 255, 255, selected ? 24 : 10));
            for (const std::uint64_t frame : line.changes)
            {
                const float x = corner.x + x_of(frame);
                draw->AddLine(
                    ImVec2{x, corner.y + row_height * 0.5f}, ImVec2{x, corner.y + row_height}, k_change_colour);
            }
            for (const std::uint64_t frame : line.events)
            {
                const float x = corner.x + x_of(frame);
                draw->AddLine(ImVec2{x, corner.y}, ImVec2{x, corner.y + row_height * 0.5f}, k_event_colour);
            }
            const float cursor = corner.x + x_of(state.frame);
            draw->AddLine(ImVec2{cursor, corner.y}, ImVec2{cursor, corner.y + row_height}, k_cursor_colour, 2.0f);
            ImGui::PopID();
        }
    }

    void editor_layer::draw_ai_debugger_window()
    {
        ai_debugger_panel_state& state = m_ai_debugger;
        state.view.reset();
        if (!m_show.ai_debugger)
        {
            return;
        }
        const runtime::ai::ai_recording* recording = ai_debugger_recording();
        if (recording != nullptr && !recording->frames.empty())
        {
            if (recording->find(state.agent) == nullptr && !recording->agents.empty())
            {
                state.agent = recording->agents.front().agent.id;
            }
            const std::uint64_t frame =
                state.live && state.follow
                    ? recording->frames.back().frame
                    : std::clamp(state.frame, recording->frames.front().frame, recording->frames.back().frame);
            state.view = ai_debugger_view_of(*recording, state.agent, frame);
        }

        ImGui::SetNextWindowSize(ImVec2{720.0f, 640.0f}, ImGuiCond_FirstUseEver);
        if (state.focus)
        {
            ImGui::SetNextWindowFocus();
            state.focus = false;
        }
        if (!ImGui::Begin("AI Debugger###AI Debugger", &m_show.ai_debugger))
        {
            ImGui::End();
            return;
        }

        if (ImGui::RadioButton("Live", state.live))
        {
            state.live = true;
            state.follow = true;
        }
        ImGui::SameLine();
        if (ImGui::RadioButton("Recording", !state.live) && state.loaded.has_value())
        {
            state.live = false;
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 18.0f);
        ImGui::InputTextWithHint("##file", "a recording file (--ai-record)", state.path.data(), state.path.size());
        ImGui::SameLine();
        if (ImGui::Button("Open"))
        {
            open_ai_recording(state.path.data());
        }
        if (state.live)
        {
            runtime::ai::ai_recorder* recorder = ai_recorder();
            if (recorder == nullptr)
            {
                ImGui::TextDisabled("This engine records no AI.");
            }
            else
            {
                bool paused = recorder->paused();
                if (ImGui::Checkbox("Pause recording", &paused))
                {
                    recorder->set_paused(paused);
                }
                ImGui::SameLine();
                ImGui::Checkbox("Follow the last frame", &state.follow);
                ImGui::SameLine();
                if (ImGui::SmallButton("Save"))
                {
                    std::string error;
                    state.message =
                        recorder->save(state.path.data(), &error) ? std::string{"saved "} + state.path.data() : error;
                }
                runtime::ai::record_categories categories = recorder->categories();
                for (std::size_t index = 0; index < runtime::ai::record_category_count; ++index)
                {
                    const auto category = static_cast<runtime::ai::record_category>(index);
                    bool on = (categories & runtime::ai::record_bit(category)) != 0;
                    if (index > 0)
                    {
                        ImGui::SameLine();
                    }
                    if (ImGui::Checkbox(runtime::ai::record_category_name(category).data(), &on))
                    {
                        categories ^= runtime::ai::record_bit(category);
                        recorder->set_categories(categories);
                    }
                }
            }
        }
        else
        {
            ImGui::Text("Recording %s", state.file.c_str());
        }

        if (recording == nullptr || recording->frames.empty())
        {
            ImGui::TextDisabled("Nothing recorded yet: the recorder captures the AI while the game plays.");
        }
        else
        {
            ImGui::SeparatorText("Timeline");
            draw_ai_debugger_timeline(*recording);
            if (state.view.has_value())
            {
                const ai_frame_view& view = *state.view;
                ImGui::SeparatorText(view.name.c_str());
                ImGui::Text("Frame %llu, %.2f s", static_cast<unsigned long long>(view.frame), view.seconds);
                if (!view.state.states.empty())
                {
                    std::string states;
                    for (const std::string& name : view.state.states)
                    {
                        states += (states.empty() ? "" : " > ") + name;
                    }
                    ImGui::Text("States: %s", states.c_str());
                }
                ImGui::Text("Sees: %s", view.state.target.empty() ? "nothing" : view.state.target.c_str());
                if (view.state.destination.has_value())
                {
                    ImGui::Text("Going to (%.2f, %.2f, %.2f), %zu corners",
                                view.state.destination->x,
                                view.state.destination->y,
                                view.state.destination->z,
                                view.state.path.size());
                }
                if (!view.entries.empty())
                {
                    ImGui::SeparatorText("On this frame");
                    for (const runtime::ai::recorded_entry& entry : view.entries)
                    {
                        ImGui::TextDisabled("%s", runtime::ai::record_category_name(entry.category).data());
                        ImGui::SameLine();
                        ImGui::TextWrapped("%s", entry.text.c_str());
                    }
                }
                if (view.has_tree)
                {
                    ImGui::SeparatorText("Behaviour tree");
                    draw_behavior_tree_rows(view.tree);
                }
                behavior_tree_view board;
                board.blackboard = view.blackboard;
                draw_behavior_tree_blackboard(board, nullptr);
            }
        }
        if (!state.message.empty())
        {
            ImGui::TextWrapped("%s", state.message.c_str());
        }
        ImGui::End();
    }

    void editor_layer::rehearse_ai_debugger()
    {
        ai_debugger_panel_state& state = m_ai_debugger;
        if (state.rehearsal_frame < 0)
        {
            return;
        }
        ++state.rehearsal_frame;
        if (state.rehearsal_frame == 30)
        {
            LOG_INF("editor: AI debugger rehearsal: Play");
            m_show.ai_debugger = true;
            state.focus = true;
            start_play();
            return;
        }
        runtime::ai::ai_recorder* recorder = ai_recorder();
        if (state.rehearsal_frame < 30 || state.rehearsal_done || recorder == nullptr || !playing())
        {
            return;
        }
        if (!state.rehearsal_seen.has_value())
        {
            // The live guard, as the recorder captured it this frame: the tools' frame runs after the update.
            runtime::node* guard = nullptr;
            for (const runtime::node_handle& handle : behavior_tree_nodes(*m_engine->scenes))
            {
                runtime::node* each = handle.get();
                if (each != nullptr && each->name().view() == rehearsal_agent)
                {
                    guard = each;
                }
            }
            if (guard != nullptr && recorder->snapshot_of(*guard).target == rehearsal_target)
            {
                const runtime::behavior_tree_component* component =
                    guard->get_component<runtime::behavior_tree_component>();
                const runtime::ai::tree_instance* instance = component != nullptr ? component->instance() : nullptr;
                if (instance != nullptr)
                {
                    const behavior_tree_view live = make_view(*instance);
                    const auto mode = instance->board().find(rehearsal_key);
                    state.rehearsal_seen = recorder->frame() - 1;
                    state.rehearsal_live =
                        describe_frame_line(*state.rehearsal_seen,
                                            describe_active_path(live),
                                            rehearsal_key,
                                            mode != nullptr ? runtime::ai::describe(*mode) : std::string{});
                    state.rehearsal_wait = 0;
                    LOG_INF("editor: AI debugger rehearsal: live, the guard first sees the intruder on %s",
                            state.rehearsal_live.c_str());
                }
            }
            else if (state.rehearsal_frame > rehearsal_frame_limit)
            {
                LOG_ERR("editor: AI debugger rehearsal: the guard never saw the intruder");
                state.rehearsal_done = true;
            }
            return;
        }
        if (++state.rehearsal_wait < rehearsal_frames_after_sighting)
        {
            return;
        }
        state.rehearsal_done = true;
        // Scrubs back through the live recording, then through the same recording written to a file and read again.
        const auto check = [&](const runtime::ai::ai_recording& recording, const char* source)
        {
            const runtime::ai::agent_track* track = recording.find(rehearsal_agent);
            const std::optional<std::uint64_t> frame =
                track == nullptr ? std::nullopt
                                 : first_frame_where(recording,
                                                     track->agent.id,
                                                     [](const runtime::ai::agent_snapshot& snapshot)
                                                     { return snapshot.target == rehearsal_target; });
            std::optional<ai_frame_view> view =
                frame.has_value() ? ai_debugger_view_of(recording, track->agent.id, *frame) : std::nullopt;
            if (!view.has_value())
            {
                LOG_ERR(
                    "editor: AI debugger rehearsal: the %s recording has no frame where the guard sees the intruder",
                    source);
                return;
            }
            state.agent = track->agent.id;
            state.frame = *frame;
            state.follow = false;
            const std::string line = describe_frame(*view, rehearsal_key);
            LOG_INF("editor: AI debugger rehearsal: scrubbed the %s recording back to %s", source, line.c_str());
            if (line != state.rehearsal_live)
            {
                LOG_ERR("editor: AI debugger rehearsal: the %s recording shows '%s' where the game showed '%s'",
                        source,
                        line.c_str(),
                        state.rehearsal_live.c_str());
            }
        };
        check(recorder->recording(), "live");
        if (!state.rehearsal_file.empty())
        {
            std::string error;
            if (!recorder->save(state.rehearsal_file, &error))
            {
                LOG_ERR("editor: AI debugger rehearsal: %s", error.c_str());
                return;
            }
            if (!open_ai_recording(state.rehearsal_file))
            {
                LOG_ERR("editor: AI debugger rehearsal: %s", state.message.c_str());
                return;
            }
            check(*state.loaded, "saved");
        }
    }
} // namespace editor

#endif // ALPHAENGINE_HAS_IMGUI
