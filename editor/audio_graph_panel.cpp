// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file audio_graph_panel.cpp
 * @brief The Audio Graph panel: edits a procedural sound
 *        (assets/audio_graph.hpp) as a canvas of its nodes and their
 *        connections, with an inspector for the selected node, the compile's
 *        error drawn on the node it names, and an audition through the
 *        engine's mixer with a slider per parameter and a button per trigger.
 *
 * The graph is an @c editor::audio_graph_document, which holds the edits,
 * the undo history and the compile; this file draws it and turns clicks and
 * drags into its calls.
 */

#ifdef ALPHAENGINE_HAS_IMGUI

#include <editor/editor_layer.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <imgui.h>

#include <alpha/config.hpp>
#include <assets/audio_graph.hpp>
#include <core/log.hpp>
#include <core/os/os.hpp>
#include <core/vfs/vfs.hpp>
#include <runtime/engine.hpp>
#include <runtime/sound_player.hpp>

#if ALPHA_WITH_AUDIO
#include <core/audio/audio.hpp>
#endif

namespace editor
{
    namespace
    {
        using json = nlohmann::ordered_json;
        namespace math = core::math;

        // The canvas's node boxes, in points.
        constexpr float k_node_width = 200.0f;
        constexpr float k_title_height = 22.0f;
        constexpr float k_row_height = 20.0f;
        constexpr float k_pin_radius = 5.0f;
        const ImU32 k_wire_colour = IM_COL32(120, 200, 230, 255);
        const ImVec4 k_error_colour{1.0f, 0.45f, 0.4f, 1.0f};
        const ImVec4 k_good_colour{0.5f, 0.9f, 0.5f, 1.0f};
#if ALPHA_WITH_AUDIO
        // The content's click, which the rehearsal's graph is held to.
        constexpr const char* k_sample_click = "audio/graphs/click.audiograph.json";
#endif

        template<std::size_t N>
        void fill(std::array<char, N>& field, const std::string& value)
        {
            std::snprintf(field.data(), field.size(), "%s", value.c_str());
        }

        ImVec2 to_imgui(const math::vec2& value)
        {
            return ImVec2{value.x, value.y};
        }

        // The rows a node's box holds: one per input or output, whichever it has more of.
        std::size_t rows_of(const audio_graph_node_type& type)
        {
            return std::max(type.inputs.size(), type.outputs.size());
        }

        // A number as the canvas shows it, in its shortest form.
        std::string shown(double value)
        {
            std::array<char, 32> text{};
            std::snprintf(text.data(), text.size(), "%g", value);
            return text.data();
        }

        // The node's one-line summary under its title: what its settings say.
        std::string summary(const json& node)
        {
            std::string type = node.value("type", std::string{});
            const auto number = [&node](const char* key, double fallback)
            { return node.contains(key) && node[key].is_number() ? node[key].get<double>() : fallback; };
            if (type == "parameter")
            {
                return node.value("name", std::string{}) + " = " + shown(number("default", 0.0)) + " (" +
                       shown(number("min", 0.0)) + " to " + shown(number("max", 1.0)) + ")";
            }
            if (type == "trigger")
            {
                return "fires " + node.value("name", std::string{});
            }
            if (type == "clip")
            {
                std::string clip = node.value("clip", std::string{});
                if (clip.empty())
                {
                    return "(no clip)";
                }
                return node.value("loop", false) ? clip + ", loops" : clip;
            }
            if (type == "delay")
            {
                return "up to " + shown(number("max_time", 1.0)) + " s";
            }
            return type;
        }

        // An input's value as the canvas labels it: a constant, the output of a node of several, or its default.
        std::string describe(const json& value, float fallback)
        {
            if (value.is_number())
            {
                return "= " + shown(value.get<double>());
            }
            if (const std::optional<audio_graph_source> source = parse_audio_graph_source(value))
            {
                return source->output.empty() ? std::string{} : "." + source->output;
            }
            return "(" + shown(static_cast<double>(fallback)) + ")";
        }
    } // namespace

    void editor_layer::open_audio_graph(const std::string& path)
    {
        audio_graph_state& state = m_audio_graph;
        stop_audio_graph_audition();
        std::string error;
        if (state.document.open(path, error))
        {
            state.message = "opened " + path;
            fill(state.path, path);
            state.fields_for.clear();
            state.parameters.clear();
        }
        else
        {
            state.message = error;
        }
        m_show.audio_graph = true;
        ImGui::SetWindowFocus("###Audio Graph");
    }

    void editor_layer::check_audio_graph()
    {
        audio_graph_state& state = m_audio_graph;
        if (state.checked_revision == state.document.revision())
        {
            return;
        }
        state.checked_revision = state.document.revision();
        const std::string label =
            state.document.path().empty() ? std::string{"untitled.audiograph.json"} : state.document.path();
        state.valid = state.document.compile(label, state.diagnostic).has_value();
    }

    void editor_layer::start_audio_graph_audition()
    {
        audio_graph_state& state = m_audio_graph;
        stop_audio_graph_audition();
#if ALPHA_WITH_AUDIO
        runtime::sound_player* player = m_engine->sounds.get();
        core::audio* mixer = m_engine->audio.get();
        if (player == nullptr || mixer == nullptr)
        {
            state.message = "no mixer: the engine runs without its audio";
            return;
        }
        audio_graph_diagnostic diagnostic;
        std::optional<core::audio_graph_program> program = state.document.compile("(audition)", diagnostic);
        if (!program.has_value())
        {
            state.message = diagnostic.message;
            return;
        }
        state.audition_program = std::make_shared<const core::audio_graph_program>(std::move(*program));
        core::audio_play_params params;
        // An audition plays at real time while the game's clock is held (edit mode, a paused game).
        params.unscaled = true;
        // The player loads the clips the graph's clip players name, as it does for a graph the game plays.
        params.graph = player->instantiate_graph(state.audition_program);
        for (const auto& [name, value] : state.parameters)
        {
            if (const int index = state.audition_program->parameter_index(name); index >= 0)
            {
                params.graph->set_parameter(static_cast<std::size_t>(index), value);
            }
        }
        state.audition = mixer->play(params);
        state.message = state.audition.valid() ? "auditioning" : "the mixer played nothing (no voice was free)";
#else
        state.message = "the engine is built without audio";
#endif
    }

    void editor_layer::stop_audio_graph_audition()
    {
        audio_graph_state& state = m_audio_graph;
#if ALPHA_WITH_AUDIO
        if (state.audition.valid() && m_engine->audio != nullptr)
        {
            m_engine->audio->stop(state.audition);
        }
#endif
        state.audition = core::audio_voice_id{};
    }

    bool editor_layer::audio_graph_auditioning() const
    {
#if ALPHA_WITH_AUDIO
        return m_audio_graph.audition.valid() && m_engine->audio != nullptr &&
               m_engine->audio->is_playing(m_audio_graph.audition);
#else
        return false;
#endif
    }

    bool editor_layer::set_audio_graph_parameter(const std::string& name, float value)
    {
        audio_graph_state& state = m_audio_graph;
        state.parameters[name] = value;
#if ALPHA_WITH_AUDIO
        if (!audio_graph_auditioning() || state.audition_program == nullptr)
        {
            return false;
        }
        const int index = state.audition_program->parameter_index(name);
        if (index < 0)
        {
            return false;
        }
        m_engine->audio->set_graph_parameter(state.audition, static_cast<std::size_t>(index), value);
        return true;
#else
        return false;
#endif
    }

    bool editor_layer::fire_audio_graph_trigger(const std::string& name)
    {
#if ALPHA_WITH_AUDIO
        audio_graph_state& state = m_audio_graph;
        if (!audio_graph_auditioning() || state.audition_program == nullptr)
        {
            return false;
        }
        const int index = state.audition_program->trigger_index(name);
        if (index < 0)
        {
            return false;
        }
        m_engine->audio->fire_graph_trigger(state.audition, static_cast<std::size_t>(index));
        return true;
#else
        (void)name;
        return false;
#endif
    }

    void editor_layer::draw_audio_graph_window()
    {
        audio_graph_state& state = m_audio_graph;
        if (state.document.graph().is_null())
        {
            state.document.reset();
        }
        if (!m_show.audio_graph)
        {
            stop_audio_graph_audition();
            return;
        }
        check_audio_graph();
        const std::string title =
            std::string{"Audio Graph"} + (state.document.is_dirty() ? " *" : "") + "###Audio Graph";
        ImGui::SetNextWindowSize(ImVec2{1100.0f, 620.0f}, ImGuiCond_FirstUseEver);
        if (!ImGui::Begin(title.c_str(), &m_show.audio_graph))
        {
            ImGui::End();
            return;
        }
        draw_audio_graph_toolbar();
        const float side = 320.0f;
        if (ImGui::BeginChild("audio_graph_canvas_area", ImVec2{-side, 0.0f}, ImGuiChildFlags_Borders))
        {
            draw_audio_graph_canvas();
        }
        ImGui::EndChild();
        ImGui::SameLine();
        if (ImGui::BeginChild("audio_graph_side", ImVec2{0.0f, 0.0f}))
        {
            draw_audio_graph_audition();
            ImGui::Separator();
            draw_audio_graph_inspector();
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
        }
        ImGui::End();
    }

    void editor_layer::draw_audio_graph_toolbar()
    {
        audio_graph_state& state = m_audio_graph;
        audio_graph_document& document = state.document;
        if (ImGui::Button("New"))
        {
            stop_audio_graph_audition();
            document.reset();
            state.message = "new graph";
            state.fields_for.clear();
            state.parameters.clear();
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(320.0f);
        ImGui::InputTextWithHint("##graph_path", "audio/<name>.audiograph.json", state.path.data(), state.path.size());
        ImGui::SameLine();
        if (ImGui::Button("Open"))
        {
            open_audio_graph(state.path.data());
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
        if (state.valid)
        {
            ImGui::TextColored(k_good_colour, "The graph compiles.");
        }
        else
        {
            ImGui::TextColored(k_error_colour, "%s", state.diagnostic.message.c_str());
        }
        if (!state.message.empty())
        {
            ImGui::SameLine();
            ImGui::TextDisabled("  %s", state.message.c_str());
        }
    }

    void editor_layer::draw_audio_graph_canvas()
    {
        audio_graph_state& state = m_audio_graph;
        audio_graph_document& document = state.document;
        ImDrawList* draw = ImGui::GetWindowDrawList();
        const ImVec2 canvas_min = ImGui::GetCursorScreenPos();
        const ImVec2 canvas_size = ImGui::GetContentRegionAvail();
        ImGui::InvisibleButton("audio_graph_canvas",
                               ImVec2{std::max(canvas_size.x, 1.0f), std::max(canvas_size.y, 1.0f)},
                               ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight |
                                   ImGuiButtonFlags_MouseButtonMiddle);
        const bool canvas_hovered = ImGui::IsItemHovered();
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        const math::vec2 origin{canvas_min.x + state.scroll.x, canvas_min.y + state.scroll.y};
        draw->PushClipRect(canvas_min, ImVec2{canvas_min.x + canvas_size.x, canvas_min.y + canvas_size.y}, true);

        // The canvas scrolls with a middle-button drag.
        if (canvas_hovered && ImGui::IsMouseDragging(ImGuiMouseButton_Middle))
        {
            state.scroll.x += ImGui::GetIO().MouseDelta.x;
            state.scroll.y += ImGui::GetIO().MouseDelta.y;
        }

        const std::vector<std::string> ids = document.node_ids();
        // Where each node's outputs and inputs are drawn, for the connections and the drags.
        struct pin
        {
            std::string node;
            std::string name;
            ImVec2 at;
        };
        const auto row_y = [](const math::vec2& place, std::size_t index)
        { return place.y + k_title_height * 2.0f + (static_cast<float>(index) + 0.5f) * k_row_height; };
        std::vector<pin> outputs;
        std::vector<pin> inputs;
        for (const std::string& id : ids)
        {
            const audio_graph_node_type* type = find_audio_graph_node_type(document.node_type(id));
            if (type == nullptr)
            {
                continue;
            }
            const math::vec2 place = document.position(id) + origin;
            for (std::size_t index = 0; index < type->inputs.size(); ++index)
            {
                inputs.push_back({id, std::string{type->inputs[index].name}, ImVec2{place.x, row_y(place, index)}});
            }
            for (std::size_t index = 0; index < type->outputs.size(); ++index)
            {
                // A node of one output is read by its id alone.
                outputs.push_back({id,
                                   type->outputs.size() == 1 ? std::string{} : std::string{type->outputs[index]},
                                   ImVec2{place.x + k_node_width, row_y(place, index)}});
            }
        }

        const auto near = [&mouse](const ImVec2& at)
        {
            const float dx = mouse.x - at.x;
            const float dy = mouse.y - at.y;
            return dx * dx + dy * dy <= (k_pin_radius + 3.0f) * (k_pin_radius + 3.0f);
        };
        const auto output_pin = [&outputs](const std::string& id, const std::string& name) -> const pin*
        {
            const auto found = std::find_if(
                outputs.begin(), outputs.end(), [&](const pin& each) { return each.node == id && each.name == name; });
            return found != outputs.end() ? &*found : nullptr;
        };

        // The connections: from a node's output to each input it feeds.
        for (const pin& target : inputs)
        {
            const std::optional<audio_graph_source> source =
                parse_audio_graph_source(document.input(target.node, target.name));
            const pin* from = source ? output_pin(source->node, source->output) : nullptr;
            if (from == nullptr)
            {
                continue;
            }
            const float bend = std::max(40.0f, std::abs(target.at.x - from->at.x) * 0.5f);
            draw->AddBezierCubic(from->at,
                                 ImVec2{from->at.x + bend, from->at.y},
                                 ImVec2{target.at.x - bend, target.at.y},
                                 target.at,
                                 k_wire_colour,
                                 2.0f);
        }

        const pin* hovered_output = nullptr;
        const pin* hovered_input = nullptr;
        for (const pin& each : outputs)
        {
            if (near(each.at))
            {
                hovered_output = &each;
            }
        }
        for (const pin& each : inputs)
        {
            if (near(each.at))
            {
                hovered_input = &each;
            }
        }

        // The nodes, the one the compile's error names outlined, with the error under it.
        std::string hovered_title;
        for (const std::string& id : ids)
        {
            const json* node = document.node(id);
            const audio_graph_node_type* type = find_audio_graph_node_type(document.node_type(id));
            if (node == nullptr)
            {
                continue;
            }
            const std::size_t rows = type != nullptr ? rows_of(*type) : 0;
            const math::vec2 place = document.position(id) + origin;
            const ImVec2 min = to_imgui(place);
            const ImVec2 max{place.x + k_node_width,
                             place.y + k_title_height * 2.0f + static_cast<float>(rows) * k_row_height + 4.0f};
            const bool faulty = !state.valid && state.diagnostic.node == id;
            const bool selected = document.selection() == id;
            const bool output = type != nullptr && type->outputs.empty();
            draw->AddRectFilled(min, max, IM_COL32(45, 48, 55, 240), 4.0f);
            draw->AddRectFilled(min,
                                ImVec2{max.x, min.y + k_title_height},
                                output ? IM_COL32(110, 70, 70, 255) : IM_COL32(60, 85, 105, 255),
                                4.0f);
            draw->AddRect(min,
                          max,
                          faulty ? IM_COL32(255, 80, 70, 255)
                                 : (selected ? IM_COL32(255, 210, 90, 255) : IM_COL32(20, 20, 24, 255)),
                          4.0f,
                          0,
                          faulty || selected ? 2.0f : 1.0f);
            draw->AddText(ImVec2{min.x + 6.0f, min.y + 4.0f}, IM_COL32(240, 240, 240, 255), id.c_str());
            draw->AddText(ImVec2{min.x + 6.0f, min.y + k_title_height + 2.0f},
                          IM_COL32(170, 175, 185, 255),
                          summary(*node).c_str());
            if (type != nullptr)
            {
                for (std::size_t index = 0; index < type->inputs.size(); ++index)
                {
                    const audio_graph_input_spec& input = type->inputs[index];
                    const ImVec2 at{min.x, row_y(place, index)};
                    const json value = document.input(id, input.name);
                    draw->AddCircleFilled(
                        at, k_pin_radius, value.is_null() ? IM_COL32(110, 110, 110, 255) : k_wire_colour);
                    const std::string label = std::string{input.name} + " " + describe(value, input.fallback);
                    draw->AddText(ImVec2{at.x + 10.0f, at.y - 7.0f},
                                  value.is_null() ? IM_COL32(150, 150, 150, 255) : IM_COL32(220, 220, 220, 255),
                                  label.c_str());
                }
                for (std::size_t index = 0; index < type->outputs.size(); ++index)
                {
                    const ImVec2 at{max.x, row_y(place, index)};
                    draw->AddCircleFilled(at, k_pin_radius, k_wire_colour);
                    const std::string name{type->outputs[index]};
                    const float width = ImGui::CalcTextSize(name.c_str()).x;
                    draw->AddText(
                        ImVec2{at.x - width - 10.0f, at.y - 7.0f}, IM_COL32(220, 220, 220, 255), name.c_str());
                }
            }
            if (faulty)
            {
                draw->AddText(ImVec2{min.x, max.y + 2.0f},
                              ImGui::ColorConvertFloat4ToU32(k_error_colour),
                              state.diagnostic.message.c_str());
            }
            if (mouse.x >= min.x + k_pin_radius * 2.0f && mouse.x <= max.x - k_pin_radius * 2.0f && mouse.y >= min.y &&
                mouse.y <= min.y + k_title_height * 2.0f)
            {
                hovered_title = id;
            }
        }

        // Clicks and drags: a node's title selects and moves it, a pin starts a connection.
        if (canvas_hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            if (hovered_output != nullptr)
            {
                state.link_from = hovered_output->node;
                state.link_from_output = hovered_output->name;
            }
            else if (hovered_input != nullptr)
            {
                state.link_to = hovered_input->node;
                state.link_input = hovered_input->name;
            }
            else if (!hovered_title.empty())
            {
                document.select(hovered_title);
                state.dragging = hovered_title;
                state.drag_origin = document.position(hovered_title);
            }
            else
            {
                document.select({});
            }
        }
        // A drag moves the node once the mouse has gone past ImGui's drag threshold, so a click only selects it.
        if (!state.dragging.empty() && ImGui::IsMouseDragging(ImGuiMouseButton_Left))
        {
            const ImVec2 delta = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left);
            (void)document.move_node(state.dragging, state.drag_origin + math::vec2{delta.x, delta.y});
        }
        if (!state.link_from.empty())
        {
            if (const pin* from = output_pin(state.link_from, state.link_from_output))
            {
                draw->AddLine(from->at, mouse, IM_COL32(255, 230, 140, 255), 2.0f);
            }
        }
        if (!state.link_to.empty())
        {
            const auto target = std::find_if(inputs.begin(),
                                             inputs.end(),
                                             [&state](const pin& each)
                                             { return each.node == state.link_to && each.name == state.link_input; });
            if (target != inputs.end())
            {
                draw->AddLine(target->at, mouse, IM_COL32(255, 230, 140, 255), 2.0f);
            }
        }
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Left))
        {
            std::string refusal;
            if (!state.link_from.empty() && hovered_input != nullptr)
            {
                (void)document.connect(
                    hovered_input->node, hovered_input->name, {state.link_from, state.link_from_output}, &refusal);
            }
            else if (!state.link_to.empty() && hovered_output != nullptr)
            {
                (void)document.connect(
                    state.link_to, state.link_input, {hovered_output->node, hovered_output->name}, &refusal);
            }
            if (!refusal.empty())
            {
                state.message = refusal;
            }
            document.settle();
            state.link_from.clear();
            state.link_from_output.clear();
            state.link_to.clear();
            state.link_input.clear();
            state.dragging.clear();
        }

        // A right click cuts an input's connection or constant, or adds a node where it was clicked; a right drag
        // past ImGui's drag threshold is no click.
        const ImGuiIO& io = ImGui::GetIO();
        if (canvas_hovered && ImGui::IsMouseReleased(ImGuiMouseButton_Right) &&
            io.MouseDragMaxDistanceSqr[ImGuiMouseButton_Right] <= io.MouseDragThreshold * io.MouseDragThreshold)
        {
            if (hovered_input != nullptr)
            {
                (void)document.clear_input(hovered_input->node, hovered_input->name);
                document.settle();
            }
            else
            {
                state.add_at = math::vec2{mouse.x, mouse.y} - origin;
                ImGui::OpenPopup("audio_graph_add");
            }
        }
        if (ImGui::BeginPopup("audio_graph_add"))
        {
            std::string_view category;
            bool open = false;
            for (const audio_graph_node_type& type : audio_graph_node_types())
            {
                if (type.category != category)
                {
                    if (open)
                    {
                        ImGui::EndMenu();
                    }
                    category = type.category;
                    open = ImGui::BeginMenu(std::string{category}.c_str());
                }
                if (open && ImGui::MenuItem(std::string{type.name}.c_str()))
                {
                    (void)document.add_node(type.name, state.add_at);
                    document.settle();
                }
            }
            if (open)
            {
                ImGui::EndMenu();
            }
            ImGui::EndPopup();
        }
        if (canvas_hovered && ImGui::IsKeyPressed(ImGuiKey_Delete) && !document.selection().empty())
        {
            (void)document.remove_node(std::string{document.selection()});
            document.settle();
        }
        draw->PopClipRect();
    }

    void editor_layer::draw_audio_graph_inspector()
    {
        audio_graph_state& state = m_audio_graph;
        audio_graph_document& document = state.document;
        const std::string selected = document.selection();
        if (state.fields_for != selected || state.fields_revision != document.revision())
        {
            fill(state.node_id, selected);
            state.fields_for = selected;
            state.fields_revision = document.revision();
        }
        if (selected.empty())
        {
            ImGui::TextUnformatted("Graph");
            ImGui::Text("%zu nodes", document.node_ids().size());
            ImGui::PushTextWrapPos();
            ImGui::TextDisabled("Right-click the canvas to add a node, drag from an output to an input to connect "
                                "them, and right-click an input to cut it.");
            ImGui::PopTextWrapPos();
            return;
        }
        const json* node = document.node(selected);
        const audio_graph_node_type* type = find_audio_graph_node_type(document.node_type(selected));
        if (node == nullptr || type == nullptr)
        {
            return;
        }
        ImGui::Text("Node: %s", std::string{type->name}.c_str());
        if (!state.valid && state.diagnostic.node == selected)
        {
            ImGui::PushTextWrapPos();
            ImGui::TextColored(k_error_colour, "%s", state.diagnostic.message.c_str());
            ImGui::PopTextWrapPos();
        }
        ImGui::SetNextItemWidth(-110.0f);
        if (ImGui::InputText("id", state.node_id.data(), state.node_id.size(), ImGuiInputTextFlags_EnterReturnsTrue))
        {
            std::string error;
            if (!document.rename_node(selected, state.node_id.data(), error))
            {
                state.message = error;
            }
            document.settle();
        }

        // The node's settings, beside its inputs.
        for (const audio_graph_setting& setting : type->settings)
        {
            const std::string name{setting.name};
            const json current = node->contains(name) ? (*node)[name] : json{};
            ImGui::SetNextItemWidth(-110.0f);
            switch (setting.kind)
            {
            case audio_graph_setting_kind::name:
            case audio_graph_setting_kind::clip:
            {
                std::array<char, 256> buffer{};
                fill(buffer, current.is_string() ? current.get<std::string>() : std::string{});
                if (ImGui::InputText(name.c_str(), buffer.data(), buffer.size(), ImGuiInputTextFlags_EnterReturnsTrue))
                {
                    (void)document.set_setting(selected, setting.name, std::string{buffer.data()});
                    document.settle();
                }
                break;
            }
            case audio_graph_setting_kind::number:
            {
                float value = current.is_number() ? current.get<float>() : 0.0f;
                if (ImGui::DragFloat(name.c_str(), &value, 0.01f, 0.0f, 0.0f, "%.4g"))
                {
                    (void)document.set_setting(selected, setting.name, value);
                }
                break;
            }
            case audio_graph_setting_kind::flag:
            {
                bool value = current.is_boolean() && current.get<bool>();
                if (ImGui::Checkbox(name.c_str(), &value))
                {
                    (void)document.set_setting(selected, setting.name, value);
                    document.settle();
                }
                break;
            }
            }
        }

        // Its inputs: a constant, dragged or typed, or the output of a node it reads.
        if (!type->inputs.empty())
        {
            ImGui::SeparatorText("Inputs");
        }
        for (const audio_graph_input_spec& input : type->inputs)
        {
            const std::string name{input.name};
            const json value = document.input(selected, input.name);
            ImGui::PushID(name.c_str());
            if (const std::optional<audio_graph_source> source = parse_audio_graph_source(value))
            {
                const std::string from = source->output.empty() ? source->node : source->node + "." + source->output;
                ImGui::Text("%s  <-  %s", name.c_str(), from.c_str());
                ImGui::SameLine();
                if (ImGui::SmallButton("cut"))
                {
                    (void)document.clear_input(selected, input.name);
                    document.settle();
                }
            }
            else
            {
                float constant = value.is_number() ? value.get<float>() : input.fallback;
                ImGui::SetNextItemWidth(-110.0f);
                if (ImGui::DragFloat(name.c_str(), &constant, 0.01f, 0.0f, 0.0f, "%.4g"))
                {
                    (void)document.set_constant(selected, input.name, constant);
                }
                if (value.is_number())
                {
                    ImGui::SameLine();
                    if (ImGui::SmallButton("default"))
                    {
                        (void)document.clear_input(selected, input.name);
                        document.settle();
                    }
                }
            }
            ImGui::PopID();
        }
        if (ImGui::Button("Delete node"))
        {
            (void)document.remove_node(selected);
            document.settle();
        }
    }

    void editor_layer::draw_audio_graph_audition()
    {
        audio_graph_state& state = m_audio_graph;
        ImGui::SeparatorText("Audition");
#if ALPHA_WITH_AUDIO
        if (m_engine->audio == nullptr || m_engine->sounds == nullptr)
        {
            ImGui::TextDisabled("no mixer: the engine runs without its audio");
            return;
        }
        const bool playing = audio_graph_auditioning();
        ImGui::BeginDisabled(!state.valid);
        if (ImGui::Button(playing ? "Play again" : "Play"))
        {
            start_audio_graph_audition();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!playing);
        if (ImGui::Button("Stop"))
        {
            stop_audio_graph_audition();
        }
        ImGui::EndDisabled();
        if (playing)
        {
            ImGui::SameLine();
            ImGui::TextColored(k_good_colour, "playing");
        }
        // The parameters move the voice playing as they change; the triggers fire it.
        for (const audio_graph_parameter_info& parameter : state.document.parameters())
        {
            // A parameter plays at its default, as the graph has it now, until its slider is moved.
            const auto moved = state.parameters.find(parameter.name);
            float value = moved != state.parameters.end() ? moved->second : parameter.initial;
            if (ImGui::SliderFloat(parameter.name.c_str(), &value, parameter.min, parameter.max))
            {
                (void)set_audio_graph_parameter(parameter.name, value);
            }
        }
        ImGui::BeginDisabled(!playing);
        for (const std::string& trigger : state.document.triggers())
        {
            if (ImGui::Button(("Fire " + trigger).c_str()))
            {
                (void)fire_audio_graph_trigger(trigger);
            }
            ImGui::SameLine();
        }
        ImGui::EndDisabled();
        ImGui::NewLine();
#else
        (void)state;
        ImGui::TextDisabled("the engine is built without audio");
#endif
    }

    void editor_layer::rehearse_audio_graph()
    {
        audio_graph_state& state = m_audio_graph;
        if (state.rehearsal_frame < 0)
        {
            return;
        }
#if !ALPHA_WITH_AUDIO
        LOG_INF("editor: audio graph rehearsal: the engine is built without audio, which reads audio graphs");
        state.rehearsal_frame = -1;
#else
        ++state.rehearsal_frame;
        const std::optional<std::string> file =
            core::os::environment_variable("ALPHAENGINE_EDITOR_AUDIO_GRAPH_REHEARSAL");
        if (!file.has_value() || file->empty())
        {
            return;
        }
        audio_graph_document& document = state.document;
        const auto fail = [&state](const std::string& message)
        {
            LOG_ERR("editor: the audio graph rehearsal %s", message.c_str());
            state.rehearsal_frame = -1;
        };
        const auto next = [&state]
        {
            ++state.rehearsal_stage;
            state.rehearsal_stage_frame = state.rehearsal_frame;
        };
        if (state.rehearsal_stage == 4 && audio_graph_auditioning())
        {
            // While the audition plays the master bus is listened to every frame: what the mix rendered, not only
            // that the voice is playing.
            state.rehearsal_peak =
                std::max(state.rehearsal_peak, m_engine->audio->bus_level(core::audio_buses::master));
        }
        if (state.rehearsal_frame - state.rehearsal_stage_frame < 10)
        {
            return;
        }
        switch (state.rehearsal_stage)
        {
        case 0:
        {
            // The samples' click, built from a new graph through the panel's edits, one step each.
            m_show.audio_graph = true;
            const std::vector<std::string> texts = build_click_audio_graph(document);
            for (std::size_t index = texts.size() - 1; index > 0; --index)
            {
                document.undo();
                if (document.text() != texts[index - 1])
                {
                    fail("did not restore the graph as it was before edit " + std::to_string(index) + " on undo");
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
            LOG_INF("editor: audio graph rehearsal: built the click in %zu edits, each undone and redone",
                    texts.size() - 1);
            next();
            return;
        }
        case 1:
        {
            // An edit that breaks the graph shows the compile's error on the node it names; its undo clears it.
            check_audio_graph();
            if (!state.valid)
            {
                fail("built a click that does not compile: " + state.diagnostic.message);
                return;
            }
            (void)document.clear_input("out", "in");
            document.settle();
            check_audio_graph();
            if (state.valid || state.diagnostic.node != "out")
            {
                fail("did not name the output node for an output left unfed: '" + state.diagnostic.message + "'");
                return;
            }
            LOG_INF("editor: audio graph rehearsal: an output left unfed shows on '%s': %s",
                    state.diagnostic.node.c_str(),
                    state.diagnostic.message.c_str());
            document.undo();
            check_audio_graph();
            if (!state.valid)
            {
                fail("still saw an error after the edit was undone: " + state.diagnostic.message);
                return;
            }
            next();
            return;
        }
        case 2:
        {
            // Saved, the file reads back as the graph edited, compiles, and is the content's click.
            std::string error;
            if (!document.save_as(*file, error))
            {
                fail("could not save the graph: " + error);
                return;
            }
            std::string saved_text;
            std::string sample_text;
            std::string read_error;
            if (!core::default_vfs().read_text_file(core::os::utf8_path(*file), saved_text, &read_error) ||
                !core::default_vfs().read_text_file(core::os::utf8_path(k_sample_click), sample_text, &read_error))
            {
                fail("could not read a graph back: " + read_error);
                return;
            }
            const std::optional<assets::audio_graph> saved = assets::parse_audio_graph(saved_text, *file, error);
            const std::optional<assets::audio_graph> edited =
                assets::parse_audio_graph(document.text(), "(edited)", error);
            const std::optional<assets::audio_graph> sample =
                assets::parse_audio_graph(sample_text, k_sample_click, error);
            if (!saved.has_value() || !edited.has_value() || !sample.has_value())
            {
                fail("could not parse a graph: " + error);
                return;
            }
            if (!same_audio_graph(*saved, *edited))
            {
                fail("saved a graph that does not read back as the graph edited");
                return;
            }
            if (!same_audio_graph(*saved, *sample))
            {
                fail(std::string{"saved a click that is not the content's "} + k_sample_click);
                return;
            }
            std::string compile_error;
            if (!assets::compile_audio_graph(*saved, compile_error).has_value())
            {
                fail("saved a graph that does not compile: " + compile_error);
                return;
            }
            LOG_INF("editor: audio graph rehearsal: saved %s, which reads back unchanged, compiles and is %s",
                    file->c_str(),
                    k_sample_click);
            next();
            return;
        }
        case 3:
        {
            // Auditioned at a higher pitch, then moved and clicked while it plays, the game's clock held as edit
            // mode holds it.
            // The click's tone is held for the audition (its body's sustain raised, then undone once it plays, the
            // voice keeping the program it was compiled from), so the bus carries it on every frame it is listened
            // to rather than for the few hundredths of a second a click lasts.
            state.parameters["pitch"] = 1800.0f;
            state.rehearsal_peak = 0.0f;
            state.rehearsal_mix_frame = m_engine->audio->mix_frame();
            const std::string clicked = document.text();
            if (!document.set_constant("body", "sustain", 0.5f))
            {
                fail("could not hold the click's tone for the audition");
                return;
            }
            document.settle();
            start_audio_graph_audition();
            document.undo();
            if (document.text() != clicked)
            {
                fail("did not restore the click after holding its tone for the audition");
                return;
            }
            if (!audio_graph_auditioning())
            {
                fail("could not audition the graph: " + state.message);
                return;
            }
            if (!set_audio_graph_parameter("pitch", 2400.0f) || !fire_audio_graph_trigger("click"))
            {
                fail("could not move the pitch or fire the click of the voice playing");
                return;
            }
            LOG_INF("editor: audio graph rehearsal: auditioning; the pitch moved to 2400 and the click fired");
            next();
            return;
        }
        case 4:
        {
            if (!audio_graph_auditioning() || !fire_audio_graph_trigger("click"))
            {
                fail("saw the audition end before it was stopped");
                return;
            }
            const std::uint64_t rendered = m_engine->audio->mix_frame() - state.rehearsal_mix_frame;
            if (rendered == 0)
            {
                fail("saw the mix render nothing while it auditioned (no audio device?)");
                return;
            }
            if (!(state.rehearsal_peak > 0.0f))
            {
                fail("heard nothing on the master bus while it auditioned at a time scale of " +
                     std::to_string(m_engine->audio->time_scale()) +
                     (m_engine->audio->suspended() ? ", the mix suspended" : "") +
                     (m_engine->audio->is_virtual(state.audition) ? ", the voice virtual" : ""));
                return;
            }
            LOG_INF("editor: audio graph rehearsal: the mix rendered %llu frames at a time scale of %g, the master "
                    "bus peaking at %.3f",
                    static_cast<unsigned long long>(rendered),
                    static_cast<double>(m_engine->audio->time_scale()),
                    static_cast<double>(state.rehearsal_peak));
            stop_audio_graph_audition();
            next();
            return;
        }
        case 5:
        {
            if (audio_graph_auditioning())
            {
                fail("saw the audition still playing after Stop");
                return;
            }
            LOG_INF("editor: audio graph rehearsal: stopped; the graph was built, saved and auditioned");
            next();
            return;
        }
        default:
            return;
        }
#endif
    }
} // namespace editor

#endif // ALPHAENGINE_HAS_IMGUI
