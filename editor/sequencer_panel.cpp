// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file sequencer_panel.cpp
 * @brief The Sequencer panel: a timeline of a sequence's tracks and keys
 *        (assets/sequence.hpp) with a playhead to scrub, which poses the
 *        edited scenes at its time in edit mode, an inspector for the
 *        selected track and key, the selected node keyed at the playhead,
 *        and, while the game plays, the scene's sequence player shown and
 *        driven.
 */

#ifdef ALPHAENGINE_HAS_IMGUI

#include <editor/editor_layer.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <imgui.h>

#include <core/log.hpp>
#include <core/os/os.hpp>
#include <core/string_id.hpp>
#include <runtime/components/camera_component.hpp>
#include <runtime/components/sequence_player_component.hpp>
#include <runtime/engine.hpp>
#include <runtime/node.hpp>
#include <runtime/scene.hpp>
#include <runtime/scene_manager.hpp>

namespace editor
{
    namespace
    {
        using json = nlohmann::ordered_json;
        using kind = assets::sequence_track_kind;

        constexpr float k_label_width = 190.0f;
        constexpr float k_ruler_height = 22.0f;
        constexpr float k_row_height = 24.0f;
        constexpr float k_key_radius = 6.0f;
        // A dragged key or the scrubbed playhead lands on a multiple of this, in seconds, unless Alt is held.
        constexpr float k_snap = 0.05f;

        constexpr std::array<kind, 7> k_kinds{
            kind::transform, kind::camera, kind::active, kind::animation, kind::audio, kind::event, kind::dialogue};

        template<std::size_t N>
        void fill(std::array<char, N>& field, const std::string& value)
        {
            field.fill('\0');
            value.copy(field.data(), N - 1);
        }

        float snapped(float time)
        {
            return ImGui::GetIO().KeyAlt ? time : std::round(time / k_snap) * k_snap;
        }

        ImU32 track_colour(kind track)
        {
            switch (track)
            {
            case kind::transform:
                return IM_COL32(90, 160, 230, 255);
            case kind::camera:
                return IM_COL32(230, 190, 80, 255);
            case kind::active:
                return IM_COL32(150, 210, 120, 255);
            case kind::animation:
                return IM_COL32(200, 120, 220, 255);
            case kind::audio:
                return IM_COL32(110, 210, 210, 255);
            case kind::event:
                return IM_COL32(235, 120, 100, 255);
            case kind::dialogue:
                return IM_COL32(240, 150, 190, 255);
            }
            return IM_COL32(200, 200, 200, 255);
        }

        // What a key says beside its diamond: a camera, a clip, an event, a flag.
        std::string key_caption(kind track, const json& key)
        {
            switch (track)
            {
            case kind::camera:
                return key.value("camera", std::string{});
            case kind::animation:
                return key.value("clip", std::string{});
            case kind::event:
                return key.value("event", std::string{});
            case kind::dialogue:
                return key.value("line", std::string{});
            case kind::active:
                return key.value("active", true) ? "on" : "off";
            case kind::transform:
            case kind::audio:
                break;
            }
            return {};
        }

        // The node of the edited (or playing) scenes named @p name, skipping the editor's own scene.
        runtime::node*
        find_named(runtime::scene_manager& scenes, const runtime::scene* editor_scene, std::string_view name)
        {
            if (name.empty())
            {
                return nullptr;
            }
            for (std::size_t i = 0; i < scenes.scene_count(); ++i)
            {
                runtime::scene& scene = scenes.scene_at(i);
                if (&scene == editor_scene || !scenes.is_enabled(scene))
                {
                    continue;
                }
                if (runtime::node* found = scene.find(core::string_id{std::string{name}}); found != nullptr)
                {
                    return found;
                }
            }
            return nullptr;
        }

        // The first node of the edited (or playing) scenes whose sequence player plays @p path, or null.
        runtime::node*
        find_player(runtime::scene_manager& scenes, const runtime::scene* editor_scene, std::string_view path)
        {
            runtime::node* found = nullptr;
            for (std::size_t i = 0; i < scenes.scene_count() && found == nullptr; ++i)
            {
                runtime::scene& scene = scenes.scene_at(i);
                if (&scene == editor_scene || !scenes.is_enabled(scene))
                {
                    continue;
                }
                scene.each<runtime::sequence_player_component>(
                    [&found, path](runtime::node& owner, runtime::sequence_player_component& player)
                    {
                        if (found == nullptr && !path.empty() && player.reference() == path)
                        {
                            found = &owner;
                        }
                    });
            }
            return found;
        }

        bool edit_vec3(const char* label, json& value)
        {
            std::array<float, 3> v{value.size() > 0 ? value[0].get<float>() : 0.0f,
                                   value.size() > 1 ? value[1].get<float>() : 0.0f,
                                   value.size() > 2 ? value[2].get<float>() : 0.0f};
            if (!ImGui::DragFloat3(label, v.data(), 0.01f))
            {
                return false;
            }
            value = json::array({v[0], v[1], v[2]});
            return true;
        }
    } // namespace

    void editor_layer::open_sequence(const std::string& path)
    {
        sequencer_state& state = m_sequencer;
        end_sequence_preview();
        std::string error;
        if (state.document.open(path, error))
        {
            state.message = "opened " + path;
            fill(state.path, path);
            state.time = 0.0f;
            state.playing = false;
            state.fields_revision = static_cast<std::size_t>(-1);
        }
        else
        {
            state.message = error;
        }
        m_show.sequencer = true;
        ImGui::SetWindowFocus("###Sequencer");
    }

    void editor_layer::check_sequence()
    {
        sequencer_state& state = m_sequencer;
        if (state.checked_revision == state.document.revision())
        {
            return;
        }
        state.checked_revision = state.document.revision();
        const std::string label =
            state.document.path().empty() ? std::string{"untitled.sequence.json"} : state.document.path();
        state.parsed = state.document.parse(label, state.diagnostic);
    }

    runtime::node* editor_layer::sequence_anchor()
    {
        sequencer_state& state = m_sequencer;
        if (runtime::node* player = state.player.get(); player != nullptr)
        {
            return player;
        }
        const sequence_document& document = state.document;
        for (std::size_t track = 0; track < document.track_count(); ++track)
        {
            std::string name = document.track_target(track);
            if (name.empty() && document.key_count(track) > 0)
            {
                const json* key = document.key(track, 0);
                name = key->value("camera", std::string{});
            }
            if (runtime::node* found = find_named(*m_engine->scenes, m_scene_view.scene, name))
            {
                return found;
            }
        }
        return nullptr;
    }

    void editor_layer::follow_sequence_player()
    {
        sequencer_state& state = m_sequencer;
        runtime::scene_manager& scenes = *m_engine->scenes;
        runtime::node* selected = m_selection.get();
        runtime::node* candidate = nullptr;
        if (state.follow && selected != nullptr && selected->get_component<runtime::sequence_player_component>())
        {
            candidate = selected;
        }
        else if (playing())
        {
            // The playing copy's player of the sequence open here: Play leaves nothing selected.
            runtime::node* followed = state.player.get();
            const auto* player =
                followed != nullptr ? followed->get_component<runtime::sequence_player_component>() : nullptr;
            candidate = player != nullptr && player->reference() == state.document.path()
                            ? followed
                            : find_player(scenes, m_scene_view.scene, state.document.path());
        }
        else if (runtime::node* followed = state.player.get();
                 followed != nullptr && followed->get_component<runtime::sequence_player_component>() != nullptr &&
                 !followed->is_destroy_pending())
        {
            candidate = followed;
        }
        state.player = candidate != nullptr ? candidate->handle() : runtime::node_handle{};
        if (candidate == nullptr || playing())
        {
            return;
        }
        const std::string& reference = candidate->get_component<runtime::sequence_player_component>()->reference();
        if (!reference.empty() && reference != state.document.path() && !state.document.is_dirty())
        {
            open_sequence(reference);
            state.player = candidate->handle();
        }
    }

    void editor_layer::pose_sequence_preview()
    {
        sequencer_state& state = m_sequencer;
        if (playing() || !state.preview || !state.parsed.has_value())
        {
            return;
        }
        runtime::node* anchor = sequence_anchor();
        if (anchor == nullptr)
        {
            return;
        }
        if (state.posed_revision != state.document.revision() || state.posed_time != state.time)
        {
            // Each node is remembered as it was before the preview first posed it.
            for (const assets::sequence_track& track : state.parsed->tracks)
            {
                if (track.kind != kind::transform && track.kind != kind::active)
                {
                    continue;
                }
                runtime::scene* scene = anchor->scene();
                runtime::node* target = scene != nullptr ? scene->find(core::string_id{track.target}) : nullptr;
                if (target == nullptr || std::any_of(state.saved.begin(),
                                                     state.saved.end(),
                                                     [target](const sequencer_state::saved_pose& saved)
                                                     { return saved.node.get() == target; }))
                {
                    continue;
                }
                m_hidden_nodes.lift(*target);
                state.saved.push_back({target->handle(), pose_of(*target), target->is_active()});
            }
            state.camera = runtime::pose_sequence(*anchor, *state.parsed, state.time);
            state.posed_revision = state.document.revision();
            state.posed_time = state.time;
        }
        if (state.look_through && !state.camera.empty())
        {
            runtime::scene* scene = anchor->scene();
            runtime::node* camera_node = scene != nullptr ? scene->find(core::string_id{state.camera}) : nullptr;
            const auto* camera =
                camera_node != nullptr ? camera_node->get_component<runtime::camera_component>() : nullptr;
            if (camera != nullptr)
            {
                m_scene_view.controller = fly_camera::from_world(camera->world_matrix(*camera_node));
            }
        }
    }

    void editor_layer::end_sequence_preview()
    {
        sequencer_state& state = m_sequencer;
        for (const sequencer_state::saved_pose& saved : state.saved)
        {
            if (runtime::node* node = saved.node.get(); node != nullptr)
            {
                set_pose(*node, saved.pose);
                if (node->is_active() != saved.active)
                {
                    node->set_active(saved.active);
                }
            }
        }
        state.saved.clear();
        state.posed_revision = static_cast<std::size_t>(-1);
        state.posed_time = -1.0f;
        state.camera.clear();
    }

    void editor_layer::key_sequence_selection()
    {
        sequencer_state& state = m_sequencer;
        runtime::node* node = m_selection.get();
        if (node == nullptr || playing() || node->name().empty())
        {
            return;
        }
        sequence_document& document = state.document;
        const std::optional<std::size_t> found = document.transform_track_of(node->name().view());
        const std::size_t track = found.has_value() ? *found : document.add_track(kind::transform, node->name().view());
        const core::math::trs pose = node->transform.get_trs();
        const node_pose before = pose_of(*node);
        document.set_transform_key(track, state.time, pose.translation, pose.rotation, pose.scale);
        document.settle();
        // The node is remembered as it was before it was keyed, unless the preview posed it already.
        if (std::none_of(state.saved.begin(),
                         state.saved.end(),
                         [node](const sequencer_state::saved_pose& saved) { return saved.node.get() == node; }))
        {
            m_hidden_nodes.lift(*node);
            state.saved.push_back({node->handle(), before, node->is_active()});
        }
        state.message =
            "keyed '" + std::string{node->name().view()} + "' at " + std::to_string(state.time).substr(0, 4) + " s";
    }

    void editor_layer::draw_sequencer_window()
    {
        sequencer_state& state = m_sequencer;
        if (state.document.content().is_null())
        {
            state.document.reset();
        }
        if (!m_show.sequencer)
        {
            end_sequence_preview();
            return;
        }
        follow_sequence_player();
        check_sequence();
        // The game's player, while it plays, is what the timeline shows.
        auto* player = playing() && state.player.get() != nullptr
                           ? state.player.get()->get_component<runtime::sequence_player_component>()
                           : nullptr;
        if (player != nullptr)
        {
            state.time = player->time();
            state.playing = player->playing();
        }
        else if (playing())
        {
            state.playing = false;
        }
        else if (state.playing)
        {
            const float length = state.document.length();
            state.time += ImGui::GetIO().DeltaTime;
            if (state.time >= length)
            {
                state.time = state.loop && length > 0.0f ? std::fmod(state.time, length) : length;
                state.playing = state.loop;
            }
        }
        pose_sequence_preview();

        const std::string title = std::string{"Sequencer"} + (state.document.is_dirty() ? " *" : "") + "###Sequencer";
        ImGui::SetNextWindowSize(ImVec2{1100.0f, 420.0f}, ImGuiCond_FirstUseEver);
        if (!ImGui::Begin(title.c_str(), &m_show.sequencer))
        {
            ImGui::End();
            return;
        }
        draw_sequencer_toolbar();
        draw_sequencer_transport();
        const float side = 330.0f;
        if (ImGui::BeginChild("sequencer_timeline", ImVec2{-side, 0.0f}, ImGuiChildFlags_Borders))
        {
            draw_sequencer_timeline();
        }
        ImGui::EndChild();
        ImGui::SameLine();
        if (ImGui::BeginChild("sequencer_side", ImVec2{0.0f, 0.0f}))
        {
            draw_sequencer_inspector();
        }
        ImGui::EndChild();
        // A drag, or a dragged number, is one undo step.
        if (!ImGui::IsAnyItemActive() && !ImGui::IsMouseDown(ImGuiMouseButton_Left))
        {
            state.document.settle();
        }
        // Focused, the panel's own history takes Ctrl+Z, Ctrl+Y and Delete from the scene's.
        claim_edit_shortcuts();
        if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::GetIO().WantTextInput)
        {
            const bool control = ImGui::GetIO().KeyCtrl;
            if (control && ImGui::IsKeyPressed(ImGuiKey_Z) && !ImGui::GetIO().KeyShift)
            {
                state.document.undo();
            }
            else if (control &&
                     (ImGui::IsKeyPressed(ImGuiKey_Y) || (ImGui::IsKeyPressed(ImGuiKey_Z) && ImGui::GetIO().KeyShift)))
            {
                state.document.redo();
            }
            else if (ImGui::IsKeyPressed(ImGuiKey_Delete) && state.document.selection().key.has_value())
            {
                state.document.remove_key(*state.document.selection().track, *state.document.selection().key);
                state.document.settle();
            }
        }
        ImGui::End();
    }

    void editor_layer::draw_sequencer_toolbar()
    {
        sequencer_state& state = m_sequencer;
        sequence_document& document = state.document;
        if (ImGui::Button("New"))
        {
            end_sequence_preview();
            document.reset();
            state.time = 0.0f;
            state.playing = false;
            state.message = "new sequence";
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(320.0f);
        ImGui::InputTextWithHint(
            "##sequence_path", "cutscenes/<name>.sequence.json", state.path.data(), state.path.size());
        ImGui::SameLine();
        if (ImGui::Button("Open"))
        {
            open_sequence(state.path.data());
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(document.path().empty());
        if (ImGui::Button("Save"))
        {
            std::string error;
            state.message = document.save(error) ? "saved " + document.path() : error;
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Save As"))
        {
            std::string error;
            state.message = document.save_as(state.path.data(), error) ? "saved " + document.path() : error;
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(!document.can_undo());
        if (ImGui::Button("Undo"))
        {
            document.undo();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!document.can_redo());
        if (ImGui::Button("Redo"))
        {
            document.redo();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::Checkbox("Follow selection", &state.follow);
        if (ImGui::IsItemHovered())
        {
            ImGui::SetTooltip("Opens the sequence of the sequence player selected in the Hierarchy and, while the\n"
                              "game plays, shows and drives the player of the sequence open here.");
        }
        if (state.parsed.has_value())
        {
            ImGui::TextColored(ImVec4{0.5f, 0.9f, 0.5f, 1.0f},
                               "%zu tracks, %.2f s.",
                               state.parsed->tracks.size(),
                               static_cast<double>(state.parsed->length));
        }
        else
        {
            ImGui::TextColored(ImVec4{1.0f, 0.45f, 0.4f, 1.0f}, "%s", state.diagnostic.message.c_str());
        }
        if (const runtime::node* followed = state.player.get(); followed != nullptr)
        {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4{0.5f, 0.85f, 1.0f, 1.0f},
                               "  %s '%s'",
                               playing() ? "playing on" : "player on",
                               followed->name().c_str());
        }
        if (!state.message.empty())
        {
            ImGui::SameLine();
            ImGui::TextDisabled("  %s", state.message.c_str());
        }
    }

    void editor_layer::draw_sequencer_transport()
    {
        sequencer_state& state = m_sequencer;
        sequence_document& document = state.document;
        auto* player = playing() && state.player.get() != nullptr
                           ? state.player.get()->get_component<runtime::sequence_player_component>()
                           : nullptr;
        const float length = document.length();
        if (ImGui::Button("|<"))
        {
            state.time = 0.0f;
            if (player != nullptr)
            {
                player->seek(0.0f);
            }
        }
        ImGui::SameLine();
        if (ImGui::Button(state.playing ? "Pause" : "Play", ImVec2{56.0f, 0.0f}))
        {
            if (player != nullptr)
            {
                state.playing ? player->pause() : player->play();
            }
            else if (!playing())
            {
                if (!state.playing && state.time >= length)
                {
                    state.time = 0.0f;
                }
                state.playing = !state.playing;
            }
        }
        if (ImGui::IsItemHovered())
        {
            ImGui::SetTooltip(playing() ? "Plays or pauses the game's sequence player."
                                        : "Plays the sequence on the edited scenes, as a preview.");
        }
        ImGui::SameLine();
        if (ImGui::Button("Stop"))
        {
            state.playing = false;
            state.time = 0.0f;
            if (player != nullptr)
            {
                player->stop();
            }
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(260.0f);
        float time = state.time;
        if (ImGui::SliderFloat("##time", &time, 0.0f, std::max(length, 0.01f), "%.2f s"))
        {
            state.time = time;
            if (player != nullptr)
            {
                player->seek(time);
            }
        }
        ImGui::SameLine();
        ImGui::Checkbox("Loop", &state.loop);
        ImGui::SameLine();
        ImGui::BeginDisabled(playing());
        if (ImGui::Checkbox("Preview", &state.preview) && !state.preview)
        {
            end_sequence_preview();
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        {
            ImGui::SetTooltip("Poses the edited scenes at the playhead. Turning it off, Play, a save or another\n"
                              "sequence puts the nodes back as they were.");
        }
        ImGui::SameLine();
        ImGui::Checkbox("Look through camera", &state.look_through);
        ImGui::SameLine();
        ImGui::BeginDisabled(m_selection.get() == nullptr);
        if (ImGui::Button("Key selection"))
        {
            key_sequence_selection();
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        {
            ImGui::SetTooltip("Records the selected node's position, rotation and scale at the playhead.");
        }
        ImGui::EndDisabled();
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Add track"))
        {
            ImGui::OpenPopup("sequencer_add_track");
        }
        if (ImGui::BeginPopup("sequencer_add_track"))
        {
            const runtime::node* selected = m_selection.get();
            const std::string target = selected != nullptr ? std::string{selected->name().view()} : std::string{};
            for (const kind each : k_kinds)
            {
                const std::string label =
                    std::string{assets::sequence_track_kind_name(each)} +
                    (each != kind::camera && each != kind::event && !target.empty() ? " (" + target + ")"
                                                                                    : std::string{});
                if (ImGui::MenuItem(label.c_str()))
                {
                    document.add_track(each, target);
                    document.settle();
                }
            }
            ImGui::EndPopup();
        }
        if (!state.camera.empty())
        {
            ImGui::SameLine();
            ImGui::TextDisabled("  camera: %s", state.camera.c_str());
        }
    }

    void editor_layer::draw_sequencer_timeline()
    {
        sequencer_state& state = m_sequencer;
        sequence_document& document = state.document;
        auto* player = playing() && state.player.get() != nullptr
                           ? state.player.get()->get_component<runtime::sequence_player_component>()
                           : nullptr;
        const float length = std::max(document.length(), 0.01f);
        const std::size_t tracks = document.track_count();
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const ImVec2 available = ImGui::GetContentRegionAvail();
        const float lane_x = origin.x + k_label_width;
        const float lane_width = std::max(available.x - k_label_width - 48.0f, 50.0f);
        const float pps = lane_width / length;
        const float height = std::max(available.y, k_ruler_height + k_row_height * static_cast<float>(tracks + 1));
        const auto time_at = [&](float x) { return std::clamp((x - lane_x) / pps, 0.0f, length); };
        const auto x_at = [&](float time) { return lane_x + time * pps; };

        ImDrawList* draw = ImGui::GetWindowDrawList();
        const ImU32 text = ImGui::GetColorU32(ImGuiCol_Text);
        const ImU32 faint = IM_COL32(255, 255, 255, 40);
        draw->AddRectFilled(origin, ImVec2{origin.x + available.x, origin.y + height}, IM_COL32(26, 26, 30, 255));
        // The ruler: a tick every quarter of a step, a label every step.
        draw->AddRectFilled(
            origin, ImVec2{origin.x + available.x, origin.y + k_ruler_height}, IM_COL32(40, 40, 46, 255));
        const float step = pps >= 60.0f ? 1.0f : pps >= 25.0f ? 2.0f : 5.0f;
        const int ticks = static_cast<int>(std::floor(length / (step / 4.0f) + 1e-3f));
        for (int tick = 0; tick <= ticks; ++tick)
        {
            const float t = static_cast<float>(tick) * step / 4.0f;
            const bool labelled = tick % 4 == 0;
            const float x = x_at(t);
            draw->AddLine(ImVec2{x, origin.y + (labelled ? 4.0f : 14.0f)},
                          ImVec2{x, origin.y + k_ruler_height},
                          labelled ? text : faint);
            if (labelled)
            {
                char label[16];
                std::snprintf(label, sizeof(label), "%gs", static_cast<double>(t));
                draw->AddText(ImVec2{x + 3.0f, origin.y + 2.0f}, text, label);
            }
        }
        // The rows: each track's label and its keys.
        const sequence_selection& selection = document.selection();
        std::optional<std::size_t> hovered_track;
        std::optional<std::size_t> hovered_key;
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        for (std::size_t track = 0; track < tracks; ++track)
        {
            const float top = origin.y + k_ruler_height + k_row_height * static_cast<float>(track);
            const ImVec2 row_min{origin.x, top};
            const ImVec2 row_max{origin.x + available.x, top + k_row_height};
            const bool selected = selection.track == track;
            ImU32 background = track % 2 == 0 ? IM_COL32(32, 32, 36, 255) : IM_COL32(38, 38, 42, 255);
            if (state.diagnostic.track == track)
            {
                background = IM_COL32(90, 35, 35, 255);
            }
            else if (selected)
            {
                background = IM_COL32(45, 60, 85, 255);
            }
            draw->AddRectFilled(row_min, row_max, background);
            const kind track_kind = document.track_kind(track);
            draw->AddRectFilled(ImVec2{origin.x, top + 3.0f},
                                ImVec2{origin.x + 4.0f, top + k_row_height - 3.0f},
                                track_colour(track_kind));
            draw->PushClipRect(row_min, ImVec2{lane_x - 4.0f, row_max.y}, true);
            draw->AddText(ImVec2{origin.x + 10.0f, top + 4.0f}, text, document.track_label(track).c_str());
            draw->PopClipRect();
            if (mouse.y >= top && mouse.y < top + k_row_height && mouse.x >= origin.x &&
                mouse.x < origin.x + available.x)
            {
                hovered_track = track;
            }
            for (std::size_t key = 0; key < document.key_count(track); ++key)
            {
                const float x = x_at(document.key_time(track, key));
                const float y = top + k_row_height * 0.5f;
                const bool key_selected = selected && selection.key == key;
                const float r = key_selected ? k_key_radius + 1.5f : k_key_radius;
                const ImU32 colour = key_selected ? IM_COL32(255, 255, 255, 255) : track_colour(track_kind);
                draw->AddQuadFilled(ImVec2{x, y - r}, ImVec2{x + r, y}, ImVec2{x, y + r}, ImVec2{x - r, y}, colour);
                const std::string caption = key_caption(track_kind, *document.key(track, key));
                if (!caption.empty())
                {
                    draw->AddText(ImVec2{x + r + 2.0f, top + 4.0f}, IM_COL32(220, 220, 220, 200), caption.c_str());
                }
                if (std::abs(mouse.x - x) <= k_key_radius + 2.0f && std::abs(mouse.y - y) <= k_key_radius + 2.0f)
                {
                    hovered_track = track;
                    hovered_key = key;
                }
            }
        }
        // The length's end and the playhead.
        const float bottom = origin.y + height;
        draw->AddLine(ImVec2{x_at(length), origin.y}, ImVec2{x_at(length), bottom}, faint, 2.0f);
        const float head = x_at(std::clamp(state.time, 0.0f, length));
        draw->AddLine(ImVec2{head, origin.y}, ImVec2{head, bottom}, IM_COL32(255, 90, 80, 255), 2.0f);
        draw->AddTriangleFilled(ImVec2{head - 6.0f, origin.y},
                                ImVec2{head + 6.0f, origin.y},
                                ImVec2{head, origin.y + 8.0f},
                                IM_COL32(255, 90, 80, 255));
        if (tracks == 0)
        {
            draw->AddText(ImVec2{origin.x + 10.0f, origin.y + k_ruler_height + 6.0f},
                          IM_COL32(170, 170, 170, 255),
                          "No tracks: Add track, or select a node and Key selection.");
        }

        // One button over the whole timeline takes its clicks and drags.
        ImGui::SetCursorScreenPos(origin);
        ImGui::InvisibleButton("##sequencer_timeline",
                               ImVec2{std::max(available.x, 1.0f), height},
                               ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
        const bool over = ImGui::IsItemHovered();
        const bool on_ruler = mouse.y < origin.y + k_ruler_height;
        const bool on_lane = mouse.x >= lane_x - k_key_radius;
        if (over && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            if (on_ruler)
            {
                state.scrubbing = true;
            }
            else if (hovered_key.has_value())
            {
                document.select(hovered_track, hovered_key);
                state.drag_track = hovered_track;
                state.drag_key = hovered_key;
            }
            else
            {
                document.select(hovered_track);
            }
        }
        if (over && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && hovered_track.has_value() &&
            !hovered_key.has_value() && on_lane && !on_ruler)
        {
            const float time = snapped(time_at(mouse.x));
            json fields;
            // A transform key starts from where its node stands.
            if (document.track_kind(*hovered_track) == kind::transform)
            {
                if (runtime::node* target =
                        find_named(*m_engine->scenes, m_scene_view.scene, document.track_target(*hovered_track)))
                {
                    const core::math::trs pose = target->transform.get_trs();
                    fields =
                        json{{"position", json::array({pose.translation.x, pose.translation.y, pose.translation.z})}};
                }
            }
            document.add_key(*hovered_track, time, fields);
            document.settle();
        }
        if (state.scrubbing)
        {
            if (ImGui::IsMouseDown(ImGuiMouseButton_Left))
            {
                state.time = snapped(time_at(mouse.x));
                if (player != nullptr)
                {
                    player->seek(state.time);
                }
            }
            else
            {
                state.scrubbing = false;
            }
        }
        if (state.drag_key.has_value())
        {
            if (ImGui::IsMouseDown(ImGuiMouseButton_Left) && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2.0f))
            {
                if (const std::optional<std::size_t> moved =
                        document.move_key(*state.drag_track, *state.drag_key, snapped(time_at(mouse.x))))
                {
                    state.drag_key = moved;
                }
            }
            else if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
            {
                state.drag_track.reset();
                state.drag_key.reset();
            }
        }
        if (over && ImGui::IsMouseClicked(ImGuiMouseButton_Right) && hovered_track.has_value())
        {
            document.select(hovered_track, hovered_key);
            ImGui::OpenPopup(hovered_key.has_value() ? "sequencer_key_menu" : "sequencer_track_menu");
        }
        if (ImGui::BeginPopup("sequencer_key_menu"))
        {
            const sequence_selection chosen = document.selection();
            if (ImGui::MenuItem("Delete key") && chosen.key.has_value())
            {
                document.remove_key(*chosen.track, *chosen.key);
                document.settle();
            }
            if (ImGui::MenuItem("Move the playhead here") && chosen.key.has_value())
            {
                state.time = document.key_time(*chosen.track, *chosen.key);
            }
            ImGui::EndPopup();
        }
        if (ImGui::BeginPopup("sequencer_track_menu"))
        {
            const std::optional<std::size_t> chosen = document.selection().track;
            if (chosen.has_value())
            {
                if (ImGui::MenuItem("Add a key at the playhead"))
                {
                    document.add_key(*chosen, state.time);
                    document.settle();
                }
                if (ImGui::MenuItem("Move up", nullptr, false, *chosen > 0))
                {
                    document.move_track(*chosen, *chosen - 1);
                    document.settle();
                }
                if (ImGui::MenuItem("Move down", nullptr, false, *chosen + 1 < document.track_count()))
                {
                    document.move_track(*chosen, *chosen + 1);
                    document.settle();
                }
                if (ImGui::MenuItem("Remove track"))
                {
                    document.remove_track(*chosen);
                    document.settle();
                }
            }
            ImGui::EndPopup();
        }
    }

    void editor_layer::draw_sequencer_inspector()
    {
        sequencer_state& state = m_sequencer;
        sequence_document& document = state.document;
        const sequence_selection selection = document.selection();
        if (!ImGui::IsAnyItemActive() &&
            (state.fields_revision != document.revision() || state.fields_for.track != selection.track ||
             state.fields_for.key != selection.key))
        {
            state.fields_for = selection;
            state.fields_revision = document.revision();
            fill(state.target, selection.track.has_value() ? document.track_target(*selection.track) : std::string{});
            std::string name;
            if (selection.key.has_value())
            {
                const json& key = *document.key(*selection.track, *selection.key);
                for (const char* field : {"camera", "clip", "event", "line"})
                {
                    if (key.contains(field) && key[field].is_string())
                    {
                        name = key[field].get<std::string>();
                    }
                }
            }
            fill(state.name, name);
        }
        const runtime::node* selected_node = m_selection.get();

        ImGui::SeparatorText("Sequence");
        float length = document.length();
        if (ImGui::DragFloat("Length (s)", &length, 0.05f, std::max(document.last_key_time(), 0.05f), 600.0f, "%.2f"))
        {
            document.set_length(length);
        }
        if (!selection.track.has_value())
        {
            ImGui::TextDisabled("Select a track or a key on the timeline.");
            return;
        }
        const std::size_t track = *selection.track;
        const kind track_kind = document.track_kind(track);
        ImGui::SeparatorText(("Track: " + std::string{assets::sequence_track_kind_name(track_kind)}).c_str());
        if (track_kind != kind::camera && track_kind != kind::event)
        {
            if (ImGui::InputText("Target", state.target.data(), state.target.size()))
            {
                document.set_track_target(track, state.target.data());
            }
            ImGui::SameLine();
            ImGui::BeginDisabled(selected_node == nullptr);
            if (ImGui::SmallButton("Use selection##target") && selected_node != nullptr)
            {
                document.set_track_target(track, selected_node->name().view());
                document.settle();
            }
            ImGui::EndDisabled();
        }
        if (track_kind == kind::transform)
        {
            bool smooth = document.track_smooth(track);
            if (ImGui::Checkbox("Ease in and out", &smooth))
            {
                document.set_track_smooth(track, smooth);
                document.settle();
            }
        }
        if (ImGui::Button("Remove track"))
        {
            document.remove_track(track);
            document.settle();
            return;
        }
        if (!selection.key.has_value())
        {
            ImGui::TextDisabled("%zu keys. Double-click the track's lane to add one.", document.key_count(track));
            return;
        }
        const std::size_t key = *selection.key;
        ImGui::SeparatorText("Key");
        float time = document.key_time(track, key);
        if (ImGui::DragFloat("Time (s)", &time, 0.01f, 0.0f, document.length(), "%.2f"))
        {
            document.move_key(track, key, time);
        }
        const std::size_t current = *document.selection().key;
        json fields = *document.key(track, current);
        switch (track_kind)
        {
        case kind::transform:
            for (const char* channel : {"position", "rotation", "scale"})
            {
                bool keyed = fields.contains(channel);
                if (ImGui::Checkbox((std::string{"##has_"} + channel).c_str(), &keyed))
                {
                    const json value = std::string_view{channel} == "rotation" ? json::array({1.0, 0.0, 0.0, 0.0})
                                       : std::string_view{channel} == "scale"  ? json::array({1.0, 1.0, 1.0})
                                                                               : json::array({0.0, 0.0, 0.0});
                    document.set_key_field(track, current, channel, keyed ? value : json{});
                    document.settle();
                    continue;
                }
                ImGui::SameLine();
                if (!keyed)
                {
                    ImGui::TextDisabled("%s (not keyed)", channel);
                    continue;
                }
                json value = fields[channel];
                if (std::string_view{channel} == "rotation")
                {
                    std::array<float, 4> q{value.size() > 0 ? value[0].get<float>() : 1.0f,
                                           value.size() > 1 ? value[1].get<float>() : 0.0f,
                                           value.size() > 2 ? value[2].get<float>() : 0.0f,
                                           value.size() > 3 ? value[3].get<float>() : 0.0f};
                    if (ImGui::DragFloat4("rotation (w x y z)", q.data(), 0.005f, -1.0f, 1.0f))
                    {
                        document.set_key_field(track, current, channel, json::array({q[0], q[1], q[2], q[3]}));
                    }
                }
                else if (edit_vec3(channel, value))
                {
                    document.set_key_field(track, current, channel, value);
                }
            }
            ImGui::BeginDisabled(selected_node == nullptr);
            if (ImGui::Button("Set from selection") && selected_node != nullptr)
            {
                const core::math::trs pose = selected_node->transform.get_trs();
                document.set_transform_key(track, time, pose.translation, pose.rotation, pose.scale);
                document.settle();
            }
            ImGui::EndDisabled();
            break;
        case kind::camera:
        case kind::animation:
        case kind::event:
        case kind::dialogue:
        {
            const char* field = track_kind == kind::camera     ? "camera"
                                : track_kind == kind::event    ? "event"
                                : track_kind == kind::dialogue ? "line"
                                                               : "clip";
            if (ImGui::InputText(field, state.name.data(), state.name.size()))
            {
                document.set_key_field(track, current, field, std::string{state.name.data()});
            }
            if (track_kind == kind::camera)
            {
                ImGui::SameLine();
                ImGui::BeginDisabled(selected_node == nullptr);
                if (ImGui::SmallButton("Use selection##camera") && selected_node != nullptr)
                {
                    document.set_key_field(track, current, field, std::string{selected_node->name().view()});
                    document.settle();
                }
                ImGui::EndDisabled();
            }
            if (track_kind == kind::animation)
            {
                float fade = fields.value("fade", 0.0f);
                if (ImGui::DragFloat("fade (s)", &fade, 0.01f, 0.0f, 10.0f, "%.2f"))
                {
                    document.set_key_field(track, current, "fade", fade);
                }
                bool loop = fields.value("loop", true);
                if (ImGui::Checkbox("loop", &loop))
                {
                    document.set_key_field(track, current, "loop", loop);
                    document.settle();
                }
            }
            break;
        }
        case kind::active:
        {
            bool active = fields.value("active", true);
            if (ImGui::Checkbox("active", &active))
            {
                document.set_key_field(track, current, "active", active);
                document.settle();
            }
            break;
        }
        case kind::audio:
            ImGui::TextDisabled("Plays the target's audio source.");
            break;
        }
        if (ImGui::Button("Delete key"))
        {
            document.remove_key(track, current);
            document.settle();
        }
    }

    void editor_layer::rehearse_sequencer()
    {
        sequencer_state& state = m_sequencer;
        if (state.rehearsal_frame < 0)
        {
            return;
        }
        ++state.rehearsal_frame;
        const std::optional<std::string> file =
            core::os::environment_variable("ALPHAENGINE_EDITOR_SEQUENCER_REHEARSAL");
        if (!file.has_value() || file->empty())
        {
            return;
        }
        runtime::scene_manager& scenes = *m_engine->scenes;
        sequence_document& document = state.document;
        const auto fail = [&state](const std::string& message)
        {
            LOG_ERR("editor: the sequencer rehearsal %s", message.c_str());
            state.rehearsal_frame = -1;
        };
        const auto next = [&state]
        {
            ++state.rehearsal_stage;
            state.rehearsal_stage_frame = state.rehearsal_frame;
        };
        constexpr int k_gap = 10;
        if (state.rehearsal_frame - state.rehearsal_stage_frame < k_gap)
        {
            if (state.rehearsal_stage < 4)
            {
                return;
            }
        }
        switch (state.rehearsal_stage)
        {
        case 0:
        {
            // Authored from an empty sequence, as a user would: a cut to the close shot, the trophy keyed where it
            // stands and keyed again raised, the spotlight shown, and an event at the end.
            runtime::node* trophy = find_named(scenes, m_scene_view.scene, "trophy");
            if (trophy == nullptr || find_named(scenes, m_scene_view.scene, "spotlight") == nullptr ||
                find_named(scenes, m_scene_view.scene, "shot_close") == nullptr)
            {
                fail("needs AlphaSamples' cutscene project (its trophy, spotlight and shot_close nodes)");
                return;
            }
            m_show.sequencer = true;
            end_sequence_preview();
            document.reset();
            state.time = 0.0f;
            document.set_length(3.0f);
            const std::size_t camera = document.add_track(kind::camera, "");
            document.add_key(camera, 0.0f, json{{"camera", "shot_close"}});
            m_selection = trophy->handle();
            key_sequence_selection();
            const core::math::trs start = trophy->transform.get_trs();
            core::math::trs raised = start;
            raised.translation.z += 1.5f;
            trophy->transform.set_trs(raised);
            state.time = 2.0f;
            key_sequence_selection();
            const std::size_t light = document.add_track(kind::active, "spotlight");
            document.add_key(light, 0.0f, json{{"active", false}});
            document.add_key(light, 1.0f, json{{"active", true}});
            const std::size_t events = document.add_track(kind::event, "");
            document.add_key(events, 3.0f, json{{"event", "rehearsal_done"}});
            document.settle();
            state.time = 0.0f;
            check_sequence();
            if (!state.parsed.has_value())
            {
                fail("authored a sequence the engine does not read: " + state.diagnostic.message);
                return;
            }
            LOG_INF("editor: sequencer rehearsal: authored %zu tracks over %.1f s",
                    state.parsed->tracks.size(),
                    static_cast<double>(state.parsed->length));
            next();
            return;
        }
        case 1:
        {
            // Scrubbed to 1.5 s: the trophy half way up, the spotlight on, the close shot named.
            state.time = 1.5f;
            pose_sequence_preview();
            const runtime::node* trophy = find_named(scenes, m_scene_view.scene, "trophy");
            const runtime::node* light = find_named(scenes, m_scene_view.scene, "spotlight");
            const auto saved =
                std::find_if(state.saved.begin(),
                             state.saved.end(),
                             [trophy](const sequencer_state::saved_pose& entry) { return entry.node.get() == trophy; });
            if (trophy == nullptr || light == nullptr || saved == state.saved.end())
            {
                fail("lost the trophy or the spotlight while scrubbing");
                return;
            }
            const auto rise = static_cast<float>(trophy->transform.get_position().z - saved->pose.position.z);
            LOG_INF("editor: sequencer rehearsal: scrubbed to %.2f s: the trophy %.2f m up, the spotlight %s, "
                    "camera %s",
                    static_cast<double>(state.time),
                    static_cast<double>(rise),
                    light->is_active() ? "on" : "off",
                    state.camera.c_str());
            if (std::abs(rise - 1.125f) > 0.01f || !light->is_active() || state.camera != "shot_close")
            {
                fail("did not pose the scene at the playhead");
                return;
            }
            next();
            return;
        }
        case 2:
        {
            // The preview ends with the scene as it was; the sequence is saved and read back by the engine.
            const runtime::node* trophy = find_named(scenes, m_scene_view.scene, "trophy");
            const runtime::node* light = find_named(scenes, m_scene_view.scene, "spotlight");
            const auto saved =
                std::find_if(state.saved.begin(),
                             state.saved.end(),
                             [trophy](const sequencer_state::saved_pose& entry) { return entry.node.get() == trophy; });
            const double start = saved != state.saved.end() ? saved->pose.position.z : 0.0;
            end_sequence_preview();
            if (trophy == nullptr || light == nullptr || light->is_active() ||
                std::abs(trophy->transform.get_position().z - start) > 0.001f)
            {
                fail("did not put the scene back after the preview");
                return;
            }
            std::string error;
            if (!document.save_as(*file, error))
            {
                fail("could not save the sequence: " + error);
                return;
            }
            if (runtime::load_sequence(*file, m_engine->asset_database.get(), &error) == nullptr)
            {
                fail("saved a sequence the engine does not load: " + error);
                return;
            }
            LOG_INF("editor: sequencer rehearsal: saved %s, which the engine loads", file->c_str());
            next();
            return;
        }
        case 3:
        {
            // Given to the scene's sequence player, as a drop on its field does, and played in the game.
            runtime::node* root = find_named(scenes, m_scene_view.scene, "cutscene");
            if (root == nullptr || root->get_component<runtime::sequence_player_component>() == nullptr)
            {
                fail("found no sequence player on the cutscene's root");
                return;
            }
            const property_target target =
                property_target::of_component(typeid(runtime::sequence_player_component), "sequence");
            const std::optional<runtime::field_value> before = read_property(*root, target);
            const runtime::field_value after{*file};
            if (!before.has_value() || !write_property(*root, target, after))
            {
                fail("could not give the sequence player the sequence");
                return;
            }
            note_property_edit(*root, target, *before, after);
            state.rehearsal_listener = m_engine->events->subscribe<runtime::sequence_event>(
                [&state](const runtime::sequence_event& event)
                {
                    state.rehearsal_events.emplace_back(event.name);
                    LOG_INF("editor: sequencer rehearsal: the game's sequence emitted '%.*s' at %.2f s",
                            static_cast<int>(event.name.size()),
                            event.name.data(),
                            static_cast<double>(event.time));
                });
            start_play();
            next();
            return;
        }
        case 4:
        {
            if (!playing())
            {
                return;
            }
            runtime::node* followed = state.player.get();
            const auto* player =
                followed != nullptr ? followed->get_component<runtime::sequence_player_component>() : nullptr;
            runtime::node* shot = find_named(scenes, m_scene_view.scene, "shot_close");
            const auto* camera = shot != nullptr ? shot->get_component<runtime::camera_component>() : nullptr;
            if (camera != nullptr && camera->get() != nullptr &&
                camera->get()->get_priority() == runtime::sequence_camera_priority && state.rehearsal_cuts.empty())
            {
                state.rehearsal_cuts.emplace_back("shot_close");
                LOG_INF("editor: sequencer rehearsal: the game cut to shot_close at %.2f s",
                        static_cast<double>(player != nullptr ? player->time() : 0.0f));
            }
            if (player != nullptr && !state.rehearsal_events.empty() && !player->playing())
            {
                state.rehearsal_finished =
                    !state.rehearsal_cuts.empty() &&
                    std::find(state.rehearsal_events.begin(), state.rehearsal_events.end(), "rehearsal_done") !=
                        state.rehearsal_events.end();
                LOG_INF("editor: sequencer rehearsal: the sequence played to its end in the game (%.2f s)%s",
                        static_cast<double>(player->time()),
                        state.rehearsal_finished ? "" : ", but without its cut or its event");
                if (!state.rehearsal_finished)
                {
                    fail("saw the game's sequence end without its cut or its event");
                    return;
                }
                state.rehearsal_listener = core::subscription{};
                stop_play();
                next();
            }
            return;
        }
        default:
            return;
        }
    }
} // namespace editor

#endif // ALPHAENGINE_HAS_IMGUI
