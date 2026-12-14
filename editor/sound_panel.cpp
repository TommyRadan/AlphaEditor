// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file sound_panel.cpp
 * @brief The Sound panel: a sound container's tree, an inspector for the
 *        selected node's fields, all edited through the panel's undo history,
 *        and auditioning the container through the engine's sound player with
 *        its blend parameters and switches.
 */

#ifdef ALPHAENGINE_HAS_IMGUI

#include <editor/editor_layer.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <imgui.h>

#include <alpha/config.hpp>
#include <assets/asset_database.hpp>
#include <assets/sound_container.hpp>
#include <core/log.hpp>
#include <core/os/os.hpp>
#include <core/vfs/vfs.hpp>
#include <runtime/engine.hpp>
#include <runtime/sound_player.hpp>

namespace editor
{
    namespace
    {
        using type = assets::sound_node_type;

        constexpr std::array<type, 5> k_types{type::clip, type::random, type::sequence, type::switched, type::blend};
        const ImVec4 k_error_colour{1.0f, 0.4f, 0.35f, 1.0f};
        const ImVec4 k_playing_colour{0.35f, 0.85f, 0.45f, 1.0f};

        template<std::size_t Size>
        void fill(std::array<char, Size>& buffer, const std::string& text)
        {
            const std::size_t count = std::min(text.size(), Size - 1);
            std::memcpy(buffer.data(), text.data(), count);
            buffer[count] = '\0';
        }

        // A text field over @p text, written as it is typed; whether it changed.
        bool edit_text(const char* label, std::string& text)
        {
            std::array<char, 256> buffer{};
            fill(buffer, text);
            if (ImGui::InputText(label, buffer.data(), buffer.size()))
            {
                text = buffer.data();
                return true;
            }
            return false;
        }

        // A range as two numbers, its minimum kept at or below its maximum; whether it changed.
        bool edit_range(const char* label, assets::sound_range& range, float speed, float low, float high)
        {
            float values[2] = {range.min, range.max};
            if (!ImGui::DragFloat2(label, values, speed, low, high, "%.3g"))
            {
                return false;
            }
            range.min = std::min(values[0], values[1]);
            range.max = std::max(values[0], values[1]);
            return true;
        }
    } // namespace

    void editor_layer::open_sound(const std::string& path)
    {
        sound_panel_state& state = m_sound;
        stop_sound_audition();
        std::string error;
        if (state.document.open(path, error))
        {
            fill(state.path, path);
            state.message = "opened " + path;
        }
        else
        {
            state.message = error;
        }
        m_show.sound = true;
    }

    void editor_layer::check_sound()
    {
        sound_panel_state& state = m_sound;
        if (state.checked_revision == state.document.revision())
        {
            return;
        }
        state.checked_revision = state.document.revision();
        const std::string label = state.document.path().empty() ? std::string{"(unsaved)"} : state.document.path();
        state.parses = state.document.parse(label, state.error).has_value();
    }

    void editor_layer::start_sound_audition()
    {
#if ALPHA_WITH_AUDIO
        sound_panel_state& state = m_sound;
        stop_sound_audition();
        runtime::sound_player* player = m_engine->sounds.get();
        std::string error;
        std::optional<assets::sound_container> container = state.document.parse("(audition)", error);
        if (player == nullptr || !container.has_value())
        {
            state.message = player == nullptr ? "no sound player: the engine runs without its mixer" : error;
            return;
        }
        runtime::sound_controls controls;
        for (const auto& [name, value] : state.parameters)
        {
            controls.parameters[name] = value;
        }
        for (const auto& [name, value] : state.switch_values)
        {
            controls.switches[name] = value;
        }
        // The player keeps the container while an instance plays it, and the panel keeps it while it auditions.
        state.audition_container = std::make_shared<const assets::sound_container>(std::move(*container));
        // An audition plays at real time while the game's clock is held (edit mode, a paused game), its delays too.
        core::audio_play_params params;
        params.unscaled = true;
        state.audition = player->play(state.audition_container, params, controls);
        state.message = state.audition.valid() ? "auditioning"
                                               : "the sound started nothing (a switch with no "
                                                 "case for its value, or clips that did not load)";
#endif
    }

    void editor_layer::stop_sound_audition()
    {
#if ALPHA_WITH_AUDIO
        sound_panel_state& state = m_sound;
        if (state.audition.valid() && m_engine->sounds != nullptr)
        {
            m_engine->sounds->stop(state.audition);
        }
        state.audition = runtime::sound_instance_id{};
#endif
    }

    bool editor_layer::sound_auditioning() const
    {
#if ALPHA_WITH_AUDIO
        return m_sound.audition.valid() && m_engine->sounds != nullptr &&
               m_engine->sounds->is_playing(m_sound.audition);
#else
        return false;
#endif
    }

    void editor_layer::draw_sound_window()
    {
        sound_panel_state& state = m_sound;
        if (state.document.revision() == 0)
        {
            state.document.reset();
        }
        if (!m_show.sound)
        {
            stop_sound_audition();
            return;
        }
        check_sound();
        const std::string title = std::string{"Sound"} + (state.document.is_dirty() ? " *" : "") + "###Sound";
        ImGui::SetNextWindowSize(ImVec2{820.0f, 520.0f}, ImGuiCond_FirstUseEver);
        if (!ImGui::Begin(title.c_str(), &m_show.sound))
        {
            ImGui::End();
            return;
        }
        draw_sound_toolbar();
        if (ImGui::BeginChild("sound_tree", ImVec2{300.0f, 0.0f}, ImGuiChildFlags_Borders))
        {
            draw_sound_tree();
            draw_sound_audition();
        }
        ImGui::EndChild();
        ImGui::SameLine();
        if (ImGui::BeginChild("sound_inspector", ImVec2{0.0f, 0.0f}))
        {
            draw_sound_inspector();
        }
        ImGui::EndChild();
        // A typed name or a dragged number is one undo step.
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
            else if (ImGui::IsKeyPressed(ImGuiKey_Delete) && !state.document.selection().empty())
            {
                state.document.remove(state.document.selection());
                state.document.settle();
            }
        }
        ImGui::End();
    }

    void editor_layer::draw_sound_toolbar()
    {
        sound_panel_state& state = m_sound;
        sound_document& document = state.document;
        if (ImGui::Button("New"))
        {
            stop_sound_audition();
            document.reset();
            state.message = "new sound";
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(300.0f);
        ImGui::InputTextWithHint("##sound_path", "audio/<name>.sound.json", state.path.data(), state.path.size());
        ImGui::SameLine();
        if (ImGui::Button("Open"))
        {
            open_sound(state.path.data());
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
        ImGui::TextDisabled("%s", document.path().empty() ? "(unsaved)" : document.path().c_str());
        if (!state.parses)
        {
            ImGui::TextColored(k_error_colour, "%s", state.error.c_str());
        }
        else if (!state.message.empty())
        {
            ImGui::TextDisabled("%s", state.message.c_str());
        }
    }

    void editor_layer::draw_sound_tree()
    {
        sound_document& document = m_sound.document;
        ImGui::SeparatorText("Tree");
        const std::vector<sound_row> rows = document.rows();
        std::optional<sound_path> remove;
        for (std::size_t index = 0; index < rows.size(); ++index)
        {
            const sound_row& row = rows[index];
            ImGui::PushID(static_cast<int>(index));
            const float indent = static_cast<float>(row.depth) * 14.0f;
            if (indent > 0.0f)
            {
                ImGui::Indent(indent);
            }
            const std::string label = row.role.empty() ? row.label : row.label + "  [" + row.role + "]";
            if (ImGui::Selectable(label.c_str(), document.selection() == row.path))
            {
                document.select(row.path);
            }
            const assets::sound_node* node = document.node(row.path);
            if (node != nullptr && ImGui::BeginPopupContextItem())
            {
                if (node->type != type::clip && ImGui::BeginMenu("Add child"))
                {
                    for (const type each : k_types)
                    {
                        if (ImGui::MenuItem(assets::sound_node_type_name(each).data()))
                        {
                            document.add_child(row.path, each);
                            document.settle();
                        }
                    }
                    ImGui::EndMenu();
                }
                if (!row.path.empty())
                {
                    sound_path parent = row.path;
                    parent.pop_back();
                    const std::size_t siblings = document.node(parent)->children.size();
                    if (ImGui::MenuItem("Move up", nullptr, false, row.path.back() > 0))
                    {
                        document.move(row.path, row.path.back() - 1);
                        document.settle();
                    }
                    if (ImGui::MenuItem("Move down", nullptr, false, row.path.back() + 1 < siblings))
                    {
                        document.move(row.path, row.path.back() + 1);
                        document.settle();
                    }
                    if (ImGui::MenuItem("Delete"))
                    {
                        remove = row.path;
                    }
                }
                ImGui::EndPopup();
            }
            if (indent > 0.0f)
            {
                ImGui::Unindent(indent);
            }
            ImGui::PopID();
        }
        if (remove.has_value())
        {
            document.remove(*remove);
            document.settle();
        }
        const assets::sound_node* selected = document.node(document.selection());
        ImGui::BeginDisabled(selected == nullptr || selected->type == type::clip);
        if (ImGui::BeginCombo("##add", "+ child", ImGuiComboFlags_NoArrowButton))
        {
            for (const type each : k_types)
            {
                if (ImGui::Selectable(assets::sound_node_type_name(each).data()))
                {
                    document.add_child(document.selection(), each);
                    document.settle();
                }
            }
            ImGui::EndCombo();
        }
        ImGui::EndDisabled();
    }

    void editor_layer::draw_sound_inspector()
    {
        sound_panel_state& state = m_sound;
        sound_document& document = state.document;
        const sound_path path = document.selection();
        const assets::sound_node* current = document.node(path);
        if (current == nullptr)
        {
            return;
        }
        const assets::sound_node* parent = nullptr;
        if (!path.empty())
        {
            sound_path above = path;
            above.pop_back();
            parent = document.node(above);
        }
        // Each widget edits a copy; a change is handed to the document, which records the tree before it.
        assets::sound_node node = *current;
        node.children.clear();
        bool changed = false;

        ImGui::SeparatorText("Node");
        int kind = static_cast<int>(std::find(k_types.begin(), k_types.end(), node.type) - k_types.begin());
        std::array<const char*, k_types.size()> names{};
        for (std::size_t index = 0; index < k_types.size(); ++index)
        {
            names[index] = assets::sound_node_type_name(k_types[index]).data();
        }
        if (ImGui::Combo("Type", &kind, names.data(), static_cast<int>(names.size())))
        {
            if (!document.set_type(path, k_types[static_cast<std::size_t>(kind)]))
            {
                state.message = "a node with children cannot become a clip";
            }
            document.settle();
            return;
        }
        changed = edit_text("Name", node.name) || changed;

        switch (node.type)
        {
        case type::clip:
        {
            changed = edit_text("Clip", node.clip) || changed;
            if (m_context != nullptr && ImGui::BeginCombo("##clip_picker", "pick an audio asset"))
            {
                for (const assets::asset_record& record : m_context->asset_database().records())
                {
                    if (record.importer == "audio" && ImGui::Selectable(record.path.c_str(), record.path == node.clip))
                    {
                        node.clip = record.path;
                        changed = true;
                    }
                }
                ImGui::EndCombo();
            }
            changed = ImGui::Checkbox("Loop", &node.loop) || changed;
            break;
        }
        case type::random:
        {
            int avoid = static_cast<int>(node.avoid_repeat);
            if (ImGui::InputInt("No repeat of the last", &avoid))
            {
                node.avoid_repeat = static_cast<std::uint32_t>(std::max(avoid, 0));
                changed = true;
            }
            changed = ImGui::Checkbox("Shuffle", &node.shuffle) || changed;
            break;
        }
        case type::sequence:
        {
            int mode = node.mode == assets::sound_sequence_mode::chain ? 1 : 0;
            const char* modes[] = {"step: the next child each play", "chain: every child in order"};
            if (ImGui::Combo("Mode", &mode, modes, 2))
            {
                node.mode = mode == 1 ? assets::sound_sequence_mode::chain : assets::sound_sequence_mode::step;
                changed = true;
            }
            ImGui::BeginDisabled(node.mode != assets::sound_sequence_mode::chain);
            changed = ImGui::DragFloat("Gap (s)", &node.gap, 0.01f, 0.0f, 60.0f, "%.3f") || changed;
            ImGui::EndDisabled();
            break;
        }
        case type::switched:
            changed = edit_text("Switch", node.switch_name) || changed;
            changed = edit_text("Default case", node.default_case) || changed;
            break;
        case type::blend:
            changed = edit_text("Parameter", node.parameter) || changed;
            break;
        }

        if (parent != nullptr && parent->type != type::sequence && parent->type != type::clip)
        {
            ImGui::SeparatorText("Under its parent");
            switch (parent->type)
            {
            case type::random:
                changed = ImGui::DragFloat("Weight", &node.weight, 0.05f, 0.0f, 1000.0f, "%.3g") || changed;
                break;
            case type::switched:
                changed = edit_text("Case", node.case_value) || changed;
                break;
            case type::blend:
                changed = edit_range("Range", node.range, 0.05f, -1.0e6f, 1.0e6f) || changed;
                changed = edit_range("Fade (in, out)", node.fade, 0.05f, 0.0f, 1.0e6f) || changed;
                break;
            case type::clip:
            case type::sequence:
                break;
            }
        }

        ImGui::SeparatorText("Each play");
        changed = edit_range("Gain", node.gain, 0.01f, 0.0f, 4.0f) || changed;
        changed = edit_range("Pitch", node.pitch, 0.01f, 0.01f, 4.0f) || changed;
        changed = edit_range("Start offset (s)", node.start_offset, 0.01f, 0.0f, 3600.0f) || changed;
        changed = ImGui::DragFloat("Delay (s)", &node.delay, 0.01f, 0.0f, 60.0f, "%.3f") || changed;
        bool prioritised = node.priority.has_value();
        if (ImGui::Checkbox("Priority", &prioritised))
        {
            node.priority = prioritised ? std::optional<std::uint8_t>{128} : std::nullopt;
            changed = true;
        }
        if (node.priority.has_value())
        {
            ImGui::SameLine();
            int priority = *node.priority;
            ImGui::SetNextItemWidth(120.0f);
            if (ImGui::SliderInt("##priority", &priority, 0, 255))
            {
                node.priority = static_cast<std::uint8_t>(priority);
                changed = true;
            }
        }
        changed = edit_text("Concurrency group", node.concurrency) || changed;

        if (changed)
        {
            if (assets::sound_node* edited = document.edit(path))
            {
                node.children = std::move(edited->children);
                *edited = std::move(node);
            }
        }
    }

    void editor_layer::draw_sound_audition()
    {
        sound_panel_state& state = m_sound;
        ImGui::SeparatorText("Audition");
#if ALPHA_WITH_AUDIO
        runtime::sound_player* player = m_engine->sounds.get();
        if (player == nullptr)
        {
            ImGui::TextDisabled("no sound player: the engine runs without its mixer");
            return;
        }
        const bool playing = sound_auditioning();
        ImGui::BeginDisabled(!state.parses);
        if (ImGui::Button(playing ? "Play again" : "Play"))
        {
            start_sound_audition();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!playing);
        if (ImGui::Button("Stop"))
        {
            stop_sound_audition();
        }
        ImGui::EndDisabled();
        if (playing)
        {
            ImGui::SameLine();
            ImGui::TextColored(k_playing_colour, "%zu voices", player->voices(state.audition).size());
        }
        // The parameters and switches move the instance playing as they change.
        for (const sound_parameter& parameter : state.document.parameters())
        {
            float& value = state.parameters.try_emplace(parameter.name, parameter.min).first->second;
            if (ImGui::SliderFloat(parameter.name.c_str(), &value, parameter.min, parameter.max) && playing)
            {
                player->set_parameter(state.audition, parameter.name, value);
            }
        }
        for (const sound_switch& each : state.document.switches())
        {
            std::string& value = state.switch_values[each.name];
            if (ImGui::BeginCombo(each.name.c_str(), value.empty() ? "(default)" : value.c_str()))
            {
                if (ImGui::Selectable("(default)", value.empty()))
                {
                    value.clear();
                }
                for (const std::string& option : each.cases)
                {
                    if (ImGui::Selectable(option.c_str(), option == value))
                    {
                        value = option;
                        if (playing)
                        {
                            player->set_switch(state.audition, each.name, value);
                        }
                    }
                }
                ImGui::EndCombo();
            }
        }
#else
        ImGui::TextDisabled("the engine is built without audio");
#endif
    }

    void editor_layer::rehearse_sound()
    {
        sound_panel_state& state = m_sound;
        if (state.rehearsal_frame < 0)
        {
            return;
        }
        ++state.rehearsal_frame;
        const std::optional<std::string> file = core::os::environment_variable("ALPHAENGINE_EDITOR_SOUND_REHEARSAL");
        if (!file.has_value() || file->empty())
        {
            return;
        }
        sound_document& document = state.document;
        const auto fail = [&state](const std::string& message)
        {
            LOG_ERR("editor: the sound rehearsal %s", message.c_str());
            state.rehearsal_frame = -1;
        };
        const auto next = [&state]
        {
            ++state.rehearsal_stage;
            state.rehearsal_stage_frame = state.rehearsal_frame;
        };
        if (state.rehearsal_frame - state.rehearsal_stage_frame < 10)
        {
            return;
        }
        switch (state.rehearsal_stage)
        {
        case 0:
        {
            // A sound authored from a new one through the panel's edits, one step each: a blend of two engine
            // loops by speed, beside a switch of footsteps by surface, under a sequence.
            m_show.sound = true;
            document.reset();
            std::vector<std::string> texts{document.text()};
            const auto step = [&]
            {
                document.settle();
                texts.push_back(document.text());
            };
            document.set_type({}, type::sequence);
            step();
            document.remove({0});
            step();
            document.add_child({}, type::blend);
            document.edit({0})->parameter = "speed";
            step();
            document.add_child({0}, type::clip);
            assets::sound_node* idle = document.edit({0, 0});
            idle->clip = "audio/engine/idle.ogg";
            idle->loop = true;
            idle->range = {0.0f, 14.0f};
            idle->fade = {0.0f, 8.0f};
            step();
            document.add_child({0}, type::clip);
            assets::sound_node* drive = document.edit({0, 1});
            drive->clip = "audio/engine/drive.ogg";
            drive->loop = true;
            drive->range = {6.0f, 40.0f};
            drive->fade = {8.0f, 0.0f};
            step();
            document.add_child({}, type::switched);
            document.edit({1})->switch_name = "surface";
            document.edit({1})->default_case = "stone";
            document.edit({1})->pitch = {0.95f, 1.05f};
            step();
            document.add_child({1}, type::clip);
            document.edit({1, 0})->case_value = "stone";
            document.edit({1, 0})->clip = "audio/footsteps/stone_1.ogg";
            step();
            document.add_child({1}, type::clip);
            document.edit({1, 1})->case_value = "grass";
            document.edit({1, 1})->clip = "audio/footsteps/grass_1.ogg";
            document.edit({1, 1})->gain = {0.7f, 0.8f};
            step();
            for (std::size_t index = texts.size() - 1; index > 0; --index)
            {
                document.undo();
                if (document.text() != texts[index - 1])
                {
                    fail("did not restore the sound as it was before edit " + std::to_string(index) + " on undo");
                    return;
                }
            }
            for (std::size_t index = 1; index < texts.size(); ++index)
            {
                document.redo();
                if (document.text() != texts[index])
                {
                    fail("did not restore edit " + std::to_string(index) + " on redo");
                    return;
                }
            }
            std::string error;
            if (!document.save_as(*file, error))
            {
                fail("could not save the sound: " + error);
                return;
            }
            std::string text;
            std::string read_error;
            if (!core::default_vfs().read_text_file(core::os::utf8_path(*file), text, &read_error))
            {
                fail("could not read the saved sound back: " + read_error);
                return;
            }
            const std::optional<assets::sound_container> read = assets::parse_sound_container(text, *file, error);
            if (!read.has_value() || !(*read == document.container()))
            {
                fail("saved a sound that does not read back as the tree edited: " + error);
                return;
            }
            LOG_INF("editor: sound rehearsal: authored %zu nodes in %zu edits, each undone and redone, and saved %s, "
                    "which reads back unchanged",
                    document.rows().size(),
                    texts.size() - 1,
                    file->c_str());
            next();
            return;
        }
        case 1:
        {
#if ALPHA_WITH_AUDIO
            // Auditioned: the engine sweeping from idle into drive, the footsteps on grass.
            state.parameters["speed"] = 10.0f;
            state.switch_values["surface"] = "grass";
            start_sound_audition();
            if (!state.audition.valid())
            {
                fail("could not audition the sound: " + state.message);
                return;
            }
            LOG_INF("editor: sound rehearsal: auditioning with speed 10 and surface grass: %zu voices",
                    m_engine->sounds->voices(state.audition).size());
            next();
#else
            LOG_INF("editor: sound rehearsal: the engine is built without audio, so nothing is auditioned");
            state.rehearsal_frame = -1;
#endif
            return;
        }
        case 2:
        {
#if ALPHA_WITH_AUDIO
            runtime::sound_player& player = *m_engine->sounds;
            if (!sound_auditioning())
            {
                fail("saw the audition end while its engine loops play");
                return;
            }
            state.parameters["speed"] = 30.0f;
            player.set_parameter(state.audition, "speed", 30.0f);
            LOG_INF("editor: sound rehearsal: speed moved to 30 while playing: %zu voices, the parameter reads %.0f",
                    player.voices(state.audition).size(),
                    static_cast<double>(player.parameter(state.audition, "speed")));
            if (player.parameter(state.audition, "speed") != 30.0f)
            {
                fail("did not move the playing sound's parameter");
                return;
            }
            stop_sound_audition();
            next();
#endif
            return;
        }
        case 3:
        {
            if (sound_auditioning())
            {
                fail("saw the audition still playing after Stop");
                return;
            }
            LOG_INF("editor: sound rehearsal: stopped; the sound was authored, saved and auditioned");
            next();
            return;
        }
        default:
            return;
        }
    }
} // namespace editor

#endif // ALPHAENGINE_HAS_IMGUI
