// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file visual_script_panel.cpp
 * @brief The Visual Script panel: a canvas of a visual script's nodes
 *        (assets/visual_script.hpp) with their flow and data connections, an
 *        inspector for the selected node and the graph's variables, and,
 *        while the game plays, the nodes of the selected node's running
 *        instance lit up as they run, with its variables' values.
 */

#ifdef ALPHAENGINE_HAS_IMGUI

#include <editor/editor_layer.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include <imgui.h>

#include <core/log.hpp>
#include <core/os/os.hpp>
#include <core/string_id.hpp>
#include <runtime/components/behavior_component.hpp>
#include <runtime/engine.hpp>
#include <runtime/node.hpp>
#include <runtime/scene.hpp>
#include <runtime/scene_manager.hpp>
#include <runtime/scripting/lua_behavior.hpp>

namespace editor
{
    namespace
    {
        using json = nlohmann::ordered_json;
        namespace math = core::math;

        constexpr float k_node_width = 190.0f;
        constexpr float k_title_height = 22.0f;
        constexpr float k_row_height = 20.0f;
        constexpr float k_pin_radius = 5.0f;
        // How long a node stays lit after it ran, in seconds.
        constexpr double k_lit_seconds = 1.0;

        enum pin_kind : int
        {
            no_pin,
            flow_out,
            flow_in,
            data_out,
            data_in,
        };

        const ImU32 k_flow_colour = IM_COL32(235, 235, 235, 255);
        const ImU32 k_data_colour = IM_COL32(200, 190, 110, 255);

        template<std::size_t N>
        void fill(std::array<char, N>& field, const std::string& value)
        {
            field.fill('\0');
            value.copy(field.data(), N - 1);
        }

        ImVec2 to_imgui(const math::vec2& point)
        {
            return ImVec2{point.x, point.y};
        }

        // The title colour of a node by what it is: an event, a node that runs, or one that computes a value.
        ImU32 title_colour(const assets::visual_script_node_type* type)
        {
            if (type == nullptr)
            {
                return IM_COL32(120, 60, 60, 255);
            }
            switch (type->kind)
            {
            case assets::visual_script_node_kind::event:
                return IM_COL32(130, 50, 50, 255);
            case assets::visual_script_node_kind::flow:
                return IM_COL32(55, 85, 130, 255);
            case assets::visual_script_node_kind::data:
                return IM_COL32(50, 100, 70, 255);
            }
            return IM_COL32(70, 70, 70, 255);
        }

        // The fields a node shows under its title: an event's name, a variable, a constant's value.
        std::string summary(const json& node, const assets::visual_script_node_type* type)
        {
            std::string text = node.value("type", std::string{});
            if (type == nullptr)
            {
                return text + " (unknown)";
            }
            for (const assets::visual_script_field& field : type->fields)
            {
                const auto found = node.find(std::string{field.name});
                if (found == node.end())
                {
                    continue;
                }
                text += " ";
                text += found->is_string() ? found->get<std::string>() : found->dump();
            }
            return text;
        }

        // How many rows a node has below its title and summary: its inputs on the left, its outputs on the right.
        std::size_t row_count(const assets::visual_script_node_type* type)
        {
            if (type == nullptr)
            {
                return 0;
            }
            return std::max(type->inputs.size(), type->flow_outputs.size() + type->outputs.size());
        }

        // The node of a scene a rehearsal or the follower names, in the enabled scenes but the editor's own.
        runtime::node*
        find_named(runtime::scene_manager& scenes, const runtime::scene* editor_scene, std::string_view name)
        {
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

        // The first behaviour of @p owner that runs a visual script, or null.
        runtime::lua_behavior* visual_behaviour(runtime::node& owner)
        {
            const auto* holder = owner.get_component<runtime::behavior_component>();
            if (holder == nullptr)
            {
                return nullptr;
            }
            for (std::size_t index = 0; index < holder->size(); ++index)
            {
                auto* script = dynamic_cast<runtime::lua_behavior*>(holder->at(index));
                if (script != nullptr && assets::is_visual_script_path(script->script()))
                {
                    return script;
                }
            }
            return nullptr;
        }

        std::string value_text(const runtime::field_value& value)
        {
            char text[96];
            if (const bool* flag = std::get_if<bool>(&value))
            {
                return *flag ? "true" : "false";
            }
            if (const float* number = std::get_if<float>(&value))
            {
                std::snprintf(text, sizeof(text), "%.3g", static_cast<double>(*number));
                return text;
            }
            if (const std::int64_t* integer = std::get_if<std::int64_t>(&value))
            {
                return std::to_string(*integer);
            }
            if (const std::string* string = std::get_if<std::string>(&value))
            {
                return "\"" + *string + "\"";
            }
            if (const math::vec3* vector = std::get_if<math::vec3>(&value))
            {
                std::snprintf(text,
                              sizeof(text),
                              "(%.2f, %.2f, %.2f)",
                              static_cast<double>(vector->x),
                              static_cast<double>(vector->y),
                              static_cast<double>(vector->z));
                return text;
            }
            return "?";
        }

        // Edits a literal (a boolean, a number, a text or an array of three numbers) in place; true when it changed.
        bool edit_literal(const char* label, json& value, bool allow_text)
        {
            bool changed = false;
            if (value.is_boolean())
            {
                bool flag = value.get<bool>();
                changed = ImGui::Checkbox(label, &flag);
                value = flag;
            }
            else if (value.is_number())
            {
                float number = value.get<float>();
                changed = ImGui::DragFloat(label, &number, 0.05f);
                value = number;
            }
            else if (value.is_string() && allow_text)
            {
                std::array<char, 256> text{};
                fill(text, value.get<std::string>());
                changed = ImGui::InputText(label, text.data(), text.size());
                value = std::string{text.data()};
            }
            else if (value.is_array() && value.size() == 3)
            {
                float vector[3] = {value[0].get<float>(), value[1].get<float>(), value[2].get<float>()};
                changed = ImGui::DragFloat3(label, vector, 0.05f);
                value = json::array({vector[0], vector[1], vector[2]});
            }
            return changed;
        }
    } // namespace

    void editor_layer::open_visual_script(const std::string& path)
    {
        visual_script_state& state = m_visual_script;
        std::string error;
        if (state.document.open(path, error))
        {
            state.message = "opened " + path;
            fill(state.path, path);
            state.fields_for.clear();
            state.lit_at.clear();
            state.has_activity = false;
        }
        else
        {
            state.message = error;
        }
        m_show.visual_script = true;
        ImGui::SetWindowFocus("###Visual Script");
    }

    void editor_layer::check_visual_script()
    {
        visual_script_state& state = m_visual_script;
        if (state.checked_revision == state.document.revision())
        {
            return;
        }
        state.checked_revision = state.document.revision();
        const std::string label =
            state.document.path().empty() ? std::string{"untitled.vscript.json"} : state.document.path();
        state.valid = state.document.generate(label, state.diagnostic).has_value();
    }

    void editor_layer::follow_visual_script()
    {
        visual_script_state& state = m_visual_script;
        runtime::node* selected = m_selection.get();
        runtime::lua_behavior* script = selected != nullptr ? visual_behaviour(*selected) : nullptr;
        if (!state.follow || script == nullptr)
        {
            state.has_activity = false;
            state.followed = {};
            return;
        }
        state.followed = selected->handle();
        // The selection's graph is shown, unless the panel holds unsaved edits of another.
        if (script->script() != state.document.path() && !state.document.is_dirty())
        {
            open_visual_script(script->script());
        }
        if (script->script() != state.document.path())
        {
            state.has_activity = false;
            return;
        }
        const std::optional<runtime::visual_script_trace> trace = script->read_visual_script_trace();
        if (!trace.has_value())
        {
            state.has_activity = false;
            return;
        }
        visual_script_activity now{trace->step, trace->nodes};
        const double clock = ImGui::GetTime();
        for (const std::string& ran : now.since(state.has_activity ? state.activity : visual_script_activity{}))
        {
            state.lit_at[ran] = clock;
        }
        state.activity = std::move(now);
        state.has_activity = true;
    }

    void editor_layer::draw_visual_script_window()
    {
        visual_script_state& state = m_visual_script;
        if (state.document.graph().is_null())
        {
            state.document.reset();
        }
        if (!m_show.visual_script)
        {
            return;
        }
        follow_visual_script();
        check_visual_script();
        const std::string title =
            std::string{"Visual Script"} + (state.document.is_dirty() ? " *" : "") + "###Visual Script";
        ImGui::SetNextWindowSize(ImVec2{1100.0f, 620.0f}, ImGuiCond_FirstUseEver);
        if (!ImGui::Begin(title.c_str(), &m_show.visual_script))
        {
            ImGui::End();
            return;
        }
        draw_visual_script_toolbar();
        const float side = 320.0f;
        if (ImGui::BeginChild("visual_script_canvas_area", ImVec2{-side, 0.0f}, ImGuiChildFlags_Borders))
        {
            draw_visual_script_canvas();
        }
        ImGui::EndChild();
        ImGui::SameLine();
        if (ImGui::BeginChild("visual_script_side", ImVec2{0.0f, 0.0f}))
        {
            draw_visual_script_inspector();
            ImGui::Separator();
            draw_visual_script_variables();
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

    void editor_layer::draw_visual_script_toolbar()
    {
        visual_script_state& state = m_visual_script;
        visual_script_document& document = state.document;
        if (ImGui::Button("New"))
        {
            document.reset();
            state.message = "new graph";
            state.fields_for.clear();
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(320.0f);
        ImGui::InputTextWithHint("##script_path", "scripts/<name>.vscript.json", state.path.data(), state.path.size());
        ImGui::SameLine();
        if (ImGui::Button("Open"))
        {
            open_visual_script(state.path.data());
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
            ImGui::SetTooltip("Shows the visual script of the node selected in the Hierarchy and, while the game\n"
                              "plays, lights up its nodes as they run.");
        }
        if (state.valid)
        {
            ImGui::TextColored(ImVec4{0.5f, 0.9f, 0.5f, 1.0f}, "The graph generates.");
        }
        else
        {
            ImGui::TextColored(ImVec4{1.0f, 0.45f, 0.4f, 1.0f}, "%s", state.diagnostic.message.c_str());
        }
        if (state.has_activity)
        {
            const runtime::node* followed = state.followed.get();
            ImGui::SameLine();
            ImGui::TextColored(ImVec4{0.5f, 0.85f, 1.0f, 1.0f},
                               "  running on '%s', step %llu",
                               followed != nullptr ? followed->name().c_str() : "?",
                               static_cast<unsigned long long>(state.activity.step));
        }
        if (!state.message.empty())
        {
            ImGui::SameLine();
            ImGui::TextDisabled("  %s", state.message.c_str());
        }
    }

    void editor_layer::draw_visual_script_canvas()
    {
        visual_script_state& state = m_visual_script;
        visual_script_document& document = state.document;
        ImDrawList* draw = ImGui::GetWindowDrawList();
        const ImVec2 canvas_min = ImGui::GetCursorScreenPos();
        const ImVec2 canvas_size = ImGui::GetContentRegionAvail();
        ImGui::InvisibleButton("visual_script_canvas",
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

        // Every pin, for the connections and the drags.
        struct pin
        {
            std::string node;
            std::string name;
            int kind{no_pin};
            ImVec2 at;
        };
        std::vector<pin> pins;
        const std::vector<std::string> ids = document.node_ids();
        for (const std::string& id : ids)
        {
            const assets::visual_script_node_type* type = document.node_type(id);
            const math::vec2 place = document.position(id) + origin;
            const float rows_top = place.y + k_title_height * 2.0f;
            if (type == nullptr)
            {
                continue;
            }
            if (type->kind == assets::visual_script_node_kind::flow)
            {
                pins.push_back({id, "in", flow_in, ImVec2{place.x, place.y + k_title_height * 0.5f}});
            }
            for (std::size_t index = 0; index < type->inputs.size(); ++index)
            {
                pins.push_back({id,
                                std::string{type->inputs[index]},
                                data_in,
                                ImVec2{place.x, rows_top + (static_cast<float>(index) + 0.5f) * k_row_height}});
            }
            std::size_t row = 0;
            for (const std::string_view output : type->flow_outputs)
            {
                pins.push_back(
                    {id,
                     std::string{output},
                     flow_out,
                     ImVec2{place.x + k_node_width, rows_top + (static_cast<float>(row++) + 0.5f) * k_row_height}});
            }
            for (const std::string_view output : type->outputs)
            {
                pins.push_back(
                    {id,
                     std::string{output},
                     data_out,
                     ImVec2{place.x + k_node_width, rows_top + (static_cast<float>(row++) + 0.5f) * k_row_height}});
            }
        }
        const auto find_pin = [&pins](std::string_view node, std::string_view name, int kind) -> const pin*
        {
            for (const pin& each : pins)
            {
                if (each.node == node && each.name == name && each.kind == kind)
                {
                    return &each;
                }
            }
            return nullptr;
        };
        const auto curve = [draw](const ImVec2& from, const ImVec2& to, ImU32 colour, float thickness)
        {
            const float bend = std::max(40.0f, std::abs(to.x - from.x) * 0.5f);
            draw->AddBezierCubic(from, ImVec2{from.x + bend, from.y}, ImVec2{to.x - bend, to.y}, to, colour, thickness);
        };

        // The connections: each flow output to the node it runs, each node's value to the inputs reading it.
        const double clock = ImGui::GetTime();
        const auto lit = [&state, clock](const std::string& id)
        {
            const auto found = state.lit_at.find(id);
            if (found == state.lit_at.end())
            {
                return 0.0f;
            }
            return static_cast<float>(std::clamp(1.0 - (clock - found->second) / k_lit_seconds, 0.0, 1.0));
        };
        for (const std::string& id : ids)
        {
            const assets::visual_script_node_type* type = document.node_type(id);
            if (type == nullptr)
            {
                continue;
            }
            for (const std::string_view output : type->flow_outputs)
            {
                const std::string target = document.flow_target(id, output);
                const pin* from = find_pin(id, output, flow_out);
                const pin* to = target.empty() ? nullptr : find_pin(target, "in", flow_in);
                if (from != nullptr && to != nullptr)
                {
                    const float glow = lit(target);
                    curve(from->at,
                          to->at,
                          glow > 0.0f ? IM_COL32(120, 255, 140, 255) : k_flow_colour,
                          glow > 0.0f ? 3.0f : 2.0f);
                }
            }
            for (const std::string_view input : type->inputs)
            {
                const json value = document.input(id, input);
                if (!value.is_string())
                {
                    continue;
                }
                const std::string text = value.get<std::string>();
                const std::size_t dot = text.find('.');
                const std::string source = text.substr(0, dot);
                const assets::visual_script_node_type* source_type = document.node_type(source);
                if (source_type == nullptr || source_type->outputs.empty())
                {
                    continue;
                }
                const std::string output =
                    dot == std::string::npos ? std::string{source_type->outputs.front()} : text.substr(dot + 1);
                const pin* from = find_pin(source, output, data_out);
                const pin* to = find_pin(id, input, data_in);
                if (from != nullptr && to != nullptr)
                {
                    curve(from->at, to->at, k_data_colour, 1.5f);
                }
            }
        }

        const auto near = [&mouse](const ImVec2& at)
        {
            const float dx = mouse.x - at.x;
            const float dy = mouse.y - at.y;
            return dx * dx + dy * dy <= (k_pin_radius + 3.0f) * (k_pin_radius + 3.0f);
        };
        const pin* hovered_pin = nullptr;
        for (const pin& each : pins)
        {
            if (near(each.at))
            {
                hovered_pin = &each;
            }
        }

        // The nodes.
        std::string hovered_title;
        for (const std::string& id : ids)
        {
            const json* node = document.node(id);
            if (node == nullptr)
            {
                continue;
            }
            const assets::visual_script_node_type* type = document.node_type(id);
            const math::vec2 place = document.position(id) + origin;
            const ImVec2 min = to_imgui(place);
            const ImVec2 max{place.x + k_node_width,
                             place.y + k_title_height * 2.0f + static_cast<float>(row_count(type)) * k_row_height +
                                 4.0f};
            const bool faulty = state.diagnostic.node == id;
            const bool selected = document.selection() == id;
            const float glow = lit(id);
            draw->AddRectFilled(min, max, IM_COL32(40, 43, 50, 240), 4.0f);
            draw->AddRectFilled(min, ImVec2{max.x, min.y + k_title_height}, title_colour(type), 4.0f);
            if (glow > 0.0f)
            {
                draw->AddRect(ImVec2{min.x - 3.0f, min.y - 3.0f},
                              ImVec2{max.x + 3.0f, max.y + 3.0f},
                              IM_COL32(120, 255, 140, static_cast<int>(255.0f * glow)),
                              6.0f,
                              0,
                              3.0f);
            }
            draw->AddRect(min,
                          max,
                          faulty ? IM_COL32(255, 80, 70, 255)
                                 : (selected ? IM_COL32(255, 210, 90, 255) : IM_COL32(20, 20, 24, 255)),
                          4.0f,
                          0,
                          faulty || selected ? 2.0f : 1.0f);
            draw->AddText(ImVec2{min.x + 12.0f, min.y + 4.0f}, IM_COL32(240, 240, 240, 255), id.c_str());
            if (state.has_activity)
            {
                if (const std::optional<std::uint64_t> age = state.activity.age(id); age.has_value())
                {
                    char ran[32];
                    std::snprintf(
                        ran, sizeof(ran), "#%llu", static_cast<unsigned long long>(state.activity.step - *age));
                    draw->AddText(ImVec2{max.x - 46.0f, min.y + 4.0f}, IM_COL32(170, 230, 180, 255), ran);
                }
            }
            draw->AddText(ImVec2{min.x + 6.0f, min.y + k_title_height + 2.0f},
                          IM_COL32(170, 175, 185, 255),
                          summary(*node, type).c_str());
            if (type != nullptr)
            {
                const float rows_top = min.y + k_title_height * 2.0f;
                if (type->kind == assets::visual_script_node_kind::flow)
                {
                    const ImVec2 at{min.x, min.y + k_title_height * 0.5f};
                    draw->AddTriangleFilled(ImVec2{at.x - 5.0f, at.y - 6.0f},
                                            ImVec2{at.x + 5.0f, at.y},
                                            ImVec2{at.x - 5.0f, at.y + 6.0f},
                                            k_flow_colour);
                }
                for (std::size_t index = 0; index < type->inputs.size(); ++index)
                {
                    const ImVec2 at{min.x, rows_top + (static_cast<float>(index) + 0.5f) * k_row_height};
                    const json value = document.input(id, type->inputs[index]);
                    const bool required = index < type->required_inputs;
                    draw->AddCircleFilled(at,
                                          k_pin_radius,
                                          value.is_null()
                                              ? (required ? IM_COL32(200, 90, 80, 255) : IM_COL32(110, 110, 110, 255))
                                              : k_data_colour);
                    std::string label{type->inputs[index]};
                    if (!value.is_null() && !value.is_string())
                    {
                        label += " = " + value.dump();
                    }
                    draw->AddText(ImVec2{at.x + 10.0f, at.y - 7.0f}, IM_COL32(220, 220, 220, 255), label.c_str());
                }
                std::size_t row = 0;
                for (const std::string_view output : type->flow_outputs)
                {
                    const ImVec2 at{max.x, rows_top + (static_cast<float>(row++) + 0.5f) * k_row_height};
                    draw->AddTriangleFilled(ImVec2{at.x - 5.0f, at.y - 6.0f},
                                            ImVec2{at.x + 5.0f, at.y},
                                            ImVec2{at.x - 5.0f, at.y + 6.0f},
                                            document.flow_target(id, output).empty() ? IM_COL32(120, 120, 120, 255)
                                                                                     : k_flow_colour);
                    const ImVec2 size = ImGui::CalcTextSize(std::string{output}.c_str());
                    draw->AddText(ImVec2{at.x - 10.0f - size.x, at.y - 7.0f},
                                  IM_COL32(220, 220, 220, 255),
                                  std::string{output}.c_str());
                }
                for (const std::string_view output : type->outputs)
                {
                    const ImVec2 at{max.x, rows_top + (static_cast<float>(row++) + 0.5f) * k_row_height};
                    draw->AddCircleFilled(at, k_pin_radius, k_data_colour);
                    const ImVec2 size = ImGui::CalcTextSize(std::string{output}.c_str());
                    draw->AddText(ImVec2{at.x - 10.0f - size.x, at.y - 7.0f},
                                  IM_COL32(220, 220, 220, 255),
                                  std::string{output}.c_str());
                }
            }
            if (faulty)
            {
                draw->AddText(
                    ImVec2{min.x, max.y + 2.0f}, IM_COL32(255, 110, 100, 255), state.diagnostic.message.c_str());
            }
            const bool on_title = mouse.x >= min.x + k_pin_radius * 2.0f && mouse.x <= max.x && mouse.y >= min.y &&
                                  mouse.y <= min.y + k_title_height * 2.0f;
            if (on_title)
            {
                hovered_title = id;
            }
        }

        // Clicks and drags: a pin starts a connection, a node's title moves it.
        if (canvas_hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            if (hovered_pin != nullptr)
            {
                state.link_node = hovered_pin->node;
                state.link_pin = hovered_pin->name;
                state.link_kind = hovered_pin->kind;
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
        if (!state.dragging.empty() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.0f))
        {
            const ImVec2 delta = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left, 0.0f);
            (void)document.move_node(state.dragging, state.drag_origin + math::vec2{delta.x, delta.y});
        }
        if (state.link_kind != no_pin)
        {
            if (const pin* from = find_pin(state.link_node, state.link_pin, state.link_kind); from != nullptr)
            {
                const bool flow = state.link_kind == flow_in || state.link_kind == flow_out;
                draw->AddLine(from->at, mouse, flow ? k_flow_colour : k_data_colour, 2.0f);
            }
        }
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Left))
        {
            if (state.link_kind != no_pin)
            {
                // A flow output joins a node's flow input, or its title; a value joins an input; either way round.
                const pin* target = hovered_pin;
                if (state.link_kind == flow_out)
                {
                    if (target != nullptr && target->kind == flow_in)
                    {
                        (void)document.connect_flow(state.link_node, state.link_pin, target->node);
                    }
                    else if (target == nullptr && !hovered_title.empty())
                    {
                        (void)document.connect_flow(state.link_node, state.link_pin, hovered_title);
                    }
                }
                else if (state.link_kind == flow_in && target != nullptr && target->kind == flow_out)
                {
                    (void)document.connect_flow(target->node, target->name, state.link_node);
                }
                else if (state.link_kind == data_out && target != nullptr && target->kind == data_in)
                {
                    (void)document.connect_input(target->node, target->name, state.link_node, state.link_pin);
                }
                else if (state.link_kind == data_in && target != nullptr && target->kind == data_out)
                {
                    (void)document.connect_input(state.link_node, state.link_pin, target->node, target->name);
                }
                document.settle();
            }
            state.link_node.clear();
            state.link_pin.clear();
            state.link_kind = no_pin;
            state.dragging.clear();
        }

        // A right click cuts what a pin is joined to, or adds a node where it was clicked.
        if (canvas_hovered && ImGui::IsMouseReleased(ImGuiMouseButton_Right) &&
            !ImGui::IsMouseDragging(ImGuiMouseButton_Right))
        {
            if (hovered_pin != nullptr && hovered_pin->kind == flow_out)
            {
                (void)document.disconnect_flow(hovered_pin->node, hovered_pin->name);
                document.settle();
            }
            else if (hovered_pin != nullptr && hovered_pin->kind == data_in)
            {
                (void)document.clear_input(hovered_pin->node, hovered_pin->name);
                document.settle();
            }
            else
            {
                state.add_at = math::vec2{mouse.x, mouse.y} - origin;
                ImGui::OpenPopup("visual_script_add");
            }
        }
        if (ImGui::BeginPopup("visual_script_add"))
        {
            std::string_view category;
            bool open = false;
            for (const assets::visual_script_node_type& type : assets::visual_script_node_types())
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

    void editor_layer::draw_visual_script_inspector()
    {
        visual_script_state& state = m_visual_script;
        visual_script_document& document = state.document;
        const std::string id = document.selection();
        ImGui::SeparatorText("Node");
        const json* node = id.empty() ? nullptr : document.node(id);
        if (node == nullptr)
        {
            ImGui::TextDisabled("Select a node; right-click the canvas to add one.");
            return;
        }
        if (state.fields_for != id || state.fields_revision != document.revision())
        {
            fill(state.node_id, id);
            state.fields_for = id;
            state.fields_revision = document.revision();
        }
        const assets::visual_script_node_type* type = document.node_type(id);
        ImGui::Text("Type: %s", node->value("type", std::string{}).c_str());
        if (ImGui::InputText("Id", state.node_id.data(), state.node_id.size(), ImGuiInputTextFlags_EnterReturnsTrue))
        {
            std::string error;
            if (document.rename_node(id, state.node_id.data(), error))
            {
                document.settle();
            }
            else
            {
                state.message = error;
            }
        }
        if (type == nullptr)
        {
            return;
        }
        const std::vector<std::string> variables = document.variable_names();
        for (const assets::visual_script_field& field : type->fields)
        {
            const std::string name{field.name};
            json value = node->value(name, json{});
            ImGui::PushID(name.c_str());
            switch (field.kind)
            {
            case assets::visual_script_field_kind::event:
            {
                std::array<char, 128> text{};
                fill(text, value.is_string() ? value.get<std::string>() : std::string{});
                if (ImGui::InputText(name.c_str(), text.data(), text.size(), ImGuiInputTextFlags_EnterReturnsTrue))
                {
                    (void)document.set_field(id, name, std::string{text.data()});
                    document.settle();
                }
                break;
            }
            case assets::visual_script_field_kind::variable:
            {
                const std::string current = value.is_string() ? value.get<std::string>() : std::string{};
                if (ImGui::BeginCombo(name.c_str(), current.c_str()))
                {
                    for (const std::string& variable : variables)
                    {
                        if (ImGui::Selectable(variable.c_str(), variable == current))
                        {
                            (void)document.set_field(id, name, variable);
                            document.settle();
                        }
                    }
                    ImGui::EndCombo();
                }
                break;
            }
            case assets::visual_script_field_kind::literal:
            {
                const char* kinds[] = {"bool", "number", "string", "vec3"};
                const int kind = value.is_boolean() ? 0 : value.is_string() ? 2 : value.is_array() ? 3 : 1;
                int chosen = kind;
                ImGui::SetNextItemWidth(90.0f);
                if (ImGui::Combo("##kind", &chosen, kinds, 4) && chosen != kind)
                {
                    (void)document.set_field(id, name, visual_script_zero(kinds[chosen]));
                    document.settle();
                }
                ImGui::SameLine();
                if (edit_literal(name.c_str(), value, true))
                {
                    (void)document.set_field(id, name, value);
                }
                break;
            }
            }
            ImGui::PopID();
        }
        if (!type->inputs.empty())
        {
            ImGui::SeparatorText("Inputs");
        }
        for (std::size_t index = 0; index < type->inputs.size(); ++index)
        {
            const std::string input{type->inputs[index]};
            json value = document.input(id, input);
            ImGui::PushID(input.c_str());
            ImGui::Text("%s%s", input.c_str(), index < type->required_inputs ? "" : " (optional)");
            if (value.is_string())
            {
                ImGui::SameLine();
                ImGui::TextColored(ImVec4{0.8f, 0.78f, 0.45f, 1.0f}, "from %s", value.get<std::string>().c_str());
            }
            else if (!value.is_null())
            {
                ImGui::SameLine();
                ImGui::SetNextItemWidth(-60.0f);
                if (edit_literal("##literal", value, false))
                {
                    (void)document.set_input_literal(id, input, value);
                }
            }
            if (ImGui::SmallButton("bool"))
            {
                (void)document.set_input_literal(id, input, false);
                document.settle();
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("number"))
            {
                (void)document.set_input_literal(id, input, 0);
                document.settle();
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("vec3"))
            {
                (void)document.set_input_literal(id, input, json::array({0, 0, 0}));
                document.settle();
            }
            ImGui::SameLine();
            ImGui::BeginDisabled(value.is_null());
            if (ImGui::SmallButton("clear"))
            {
                (void)document.clear_input(id, input);
                document.settle();
            }
            ImGui::EndDisabled();
            ImGui::PopID();
        }
        if (ImGui::Button("Delete node"))
        {
            (void)document.remove_node(id);
            document.settle();
        }
    }

    void editor_layer::draw_visual_script_variables()
    {
        visual_script_state& state = m_visual_script;
        visual_script_document& document = state.document;
        ImGui::SeparatorText("Variables");
        // The values the followed instance holds, beside each variable's default.
        runtime::node* followed = state.has_activity ? state.followed.get() : nullptr;
        runtime::lua_behavior* running = followed != nullptr ? visual_behaviour(*followed) : nullptr;
        const std::vector<std::string> names = document.variable_names();
        state.variable_names.resize(names.size());
        std::string remove;
        for (std::size_t index = 0; index < names.size(); ++index)
        {
            const std::string& name = names[index];
            const json* entry = document.variable(name);
            if (entry == nullptr)
            {
                continue;
            }
            ImGui::PushID(static_cast<int>(index));
            std::array<char, 64>& typed = state.variable_names[index];
            if (std::string_view{typed.data()} != name && !ImGui::IsAnyItemActive())
            {
                fill(typed, name);
            }
            ImGui::SetNextItemWidth(110.0f);
            if (ImGui::InputText("##name", typed.data(), typed.size(), ImGuiInputTextFlags_EnterReturnsTrue))
            {
                std::string error;
                if (document.rename_variable(name, typed.data(), error))
                {
                    document.settle();
                }
                else
                {
                    state.message = error;
                    fill(typed, name);
                }
            }
            ImGui::SameLine();
            const std::string type = entry->value("type", std::string{});
            ImGui::SetNextItemWidth(80.0f);
            if (ImGui::BeginCombo("##type", type.c_str()))
            {
                for (const std::string_view choice : assets::visual_script_variable_types())
                {
                    if (ImGui::Selectable(std::string{choice}.c_str(), choice == type))
                    {
                        (void)document.set_variable_type(name, choice);
                        document.settle();
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("x"))
            {
                remove = name;
            }
            json value = entry->value("default", visual_script_zero(type));
            ImGui::SetNextItemWidth(-1.0f);
            if (edit_literal("##default", value, true))
            {
                (void)document.set_variable_default(name, value);
            }
            if (running != nullptr)
            {
                if (const std::optional<runtime::field_value> live = running->property(name); live.has_value())
                {
                    ImGui::TextColored(ImVec4{0.5f, 0.85f, 1.0f, 1.0f}, "  now %s", value_text(*live).c_str());
                }
            }
            if (state.diagnostic.variable == name)
            {
                ImGui::TextColored(ImVec4{1.0f, 0.45f, 0.4f, 1.0f}, "  %s", state.diagnostic.message.c_str());
            }
            ImGui::PopID();
        }
        if (!remove.empty())
        {
            (void)document.remove_variable(remove);
            document.settle();
        }
        for (const std::string_view type : assets::visual_script_variable_types())
        {
            if (ImGui::SmallButton(("+ " + std::string{type}).c_str()))
            {
                (void)document.add_variable(type);
                document.settle();
            }
            ImGui::SameLine();
        }
        ImGui::NewLine();
    }

    void editor_layer::rehearse_visual_script()
    {
        visual_script_state& state = m_visual_script;
        if (state.rehearsal_frame < 0)
        {
            return;
        }
        ++state.rehearsal_frame;
        const std::optional<std::string> name =
            core::os::environment_variable("ALPHAENGINE_EDITOR_VISUAL_SCRIPT_REHEARSAL");
        if (!name.has_value())
        {
            return;
        }
        runtime::scene_manager& scenes = *m_engine->scenes;
        constexpr int k_open_frame = 10;
        constexpr int k_play_frame = 20;
        if (state.rehearsal_stage == 0 && state.rehearsal_frame >= k_open_frame)
        {
            runtime::node* owner = find_named(scenes, m_scene_view.scene, *name);
            runtime::lua_behavior* script = owner != nullptr ? visual_behaviour(*owner) : nullptr;
            if (script == nullptr)
            {
                LOG_ERR("editor: the visual script rehearsal found no node '%s' running a visual script",
                        name->c_str());
                state.rehearsal_frame = -1;
                return;
            }
            open_visual_script(script->script());
            check_visual_script();
            LOG_INF("editor: visual script rehearsal: opened %s (%zu nodes, %s)",
                    script->script().c_str(),
                    state.document.node_ids().size(),
                    state.valid ? "it generates" : state.diagnostic.message.c_str());
            if (!state.valid)
            {
                LOG_ERR("editor: the visual script rehearsal's graph does not generate: %s",
                        state.diagnostic.message.c_str());
            }
            state.rehearsal_stage = 1;
            return;
        }
        if (state.rehearsal_stage == 1 && state.rehearsal_frame >= k_play_frame)
        {
            start_play();
            state.rehearsal_stage = 2;
            return;
        }
        if (state.rehearsal_stage != 2 || !playing())
        {
            return;
        }
        // The node in the playing copy, selected so the panel follows it as a user would.
        runtime::node* owner = find_named(scenes, m_scene_view.scene, *name);
        if (owner != nullptr && m_selection.get() != owner)
        {
            m_selection = owner->handle();
        }
        const visual_script_activity before = state.has_activity ? state.activity : visual_script_activity{};
        follow_visual_script();
        if (!state.has_activity)
        {
            return;
        }
        const std::vector<std::string> ran = state.activity.since(before);
        if (ran.empty())
        {
            return;
        }
        std::string list;
        for (const std::string& id : ran)
        {
            list += (list.empty() ? "" : ", ") + id;
            state.rehearsal_ran.push_back(id);
        }
        LOG_INF("editor: visual script rehearsal: '%s' ran %s (step %llu)",
                name->c_str(),
                list.c_str(),
                static_cast<unsigned long long>(state.activity.step));
    }
} // namespace editor

#endif // ALPHAENGINE_HAS_IMGUI
