// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file rig_graph_panel.cpp
 * @brief The Rig Graph panel: a rig graph's inputs and its nodes in the order
 *        they run, an inspector for the selected node's fields, all edited
 *        through the panel's undo history, and a live preview of the rig as
 *        edited on the animator of the selected character while the game
 *        plays.
 */

#ifdef ALPHAENGINE_HAS_IMGUI

#include <editor/editor_layer.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <imgui.h>

#include <core/log.hpp>
#include <core/os/os.hpp>
#include <core/vfs/vfs.hpp>
#include <runtime/animation/rig_graph.hpp>
#include <runtime/animation/skeleton.hpp>
#include <runtime/components/animator_component.hpp>
#include <runtime/engine.hpp>
#include <runtime/node.hpp>
#include <runtime/scene.hpp>
#include <runtime/scene_manager.hpp>

namespace editor
{
    namespace
    {
        using json = nlohmann::ordered_json;

        const ImVec4 k_error_colour{1.0f, 0.4f, 0.35f, 1.0f};
        const ImVec4 k_preview_colour{0.35f, 0.85f, 0.45f, 1.0f};
        const ImVec4 k_warning_colour{1.0f, 0.75f, 0.3f, 1.0f};

        // The rig AlphaSamples' rig_graphs project runs, which the rehearsal opens.
        constexpr const char* k_rehearsal_rig = "rigs/robot_pointer.rig.json";

        const std::array<const char*, 17> k_math_ops{"add",
                                                     "sub",
                                                     "mul",
                                                     "div",
                                                     "min",
                                                     "max",
                                                     "lerp",
                                                     "clamp",
                                                     "negate",
                                                     "abs",
                                                     "length",
                                                     "distance",
                                                     "normalize",
                                                     "dot",
                                                     "cross",
                                                     "sin",
                                                     "cos"};

        template<std::size_t Size>
        void fill(std::array<char, Size>& buffer, const std::string& text)
        {
            const std::size_t count = std::min(text.size(), Size - 1);
            std::memcpy(buffer.data(), text.data(), count);
            buffer[count] = '\0';
        }

        // A multi-line text field over @p text, which grows as it is typed into; whether it changed.
        bool input_text_multiline(const char* label, std::string& text, const ImVec2& size)
        {
            const auto resize = [](ImGuiInputTextCallbackData* data) -> int
            {
                if (data->EventFlag == ImGuiInputTextFlags_CallbackResize)
                {
                    auto* grown = static_cast<std::string*>(data->UserData);
                    grown->resize(static_cast<std::size_t>(data->BufTextLen));
                    data->Buf = grown->data();
                }
                return 0;
            };
            return ImGui::InputTextMultiline(
                label, text.data(), text.capacity() + 1, size, ImGuiInputTextFlags_CallbackResize, resize, &text);
        }

        using rig_input_values = std::vector<std::pair<std::string, runtime::animation::rig_value>>;

        bool same_value(const runtime::animation::rig_value& a, const runtime::animation::rig_value& b)
        {
            return a.type == b.type && a.scalar == b.scalar && a.vector == b.vector;
        }

        // The values @p rig's inputs hold, by name: every one, or with @p set_only those that differ from their
        // defaults (what a game set; an input at its default takes the next rig's own).
        rig_input_values read_rig_inputs(const runtime::animation::rig_instance* rig, bool set_only)
        {
            rig_input_values values;
            if (rig == nullptr || !rig->is_valid())
            {
                return values;
            }
            const std::vector<runtime::animation::rig_input>& inputs = rig->graph()->inputs;
            for (std::size_t i = 0; i < inputs.size(); ++i)
            {
                if (!set_only || !same_value(rig->input(i), inputs[i].default_value))
                {
                    values.emplace_back(inputs[i].name, rig->input(i));
                }
            }
            return values;
        }

        // The values the game set on the rig @p animator runs: those that differ from the defaults of @p reference
        // (the rig the game had before the preview, so a default edited to a value the game set does not hide it;
        // the running rig's own without one). The animator takes its world points into the rig first, so a point
        // the game set this frame counts at its new place, not the last step's.
        rig_input_values game_rig_inputs(runtime::animator_component& animator,
                                         const runtime::animation::rig_graph* reference)
        {
            animator.prepare_rig();
            const runtime::animation::rig_instance* rig = animator.rig();
            if (rig == nullptr || !rig->is_valid())
            {
                return {};
            }
            if (reference == nullptr)
            {
                return read_rig_inputs(rig, true);
            }
            rig_input_values values;
            const std::vector<runtime::animation::rig_input>& inputs = rig->graph()->inputs;
            for (std::size_t i = 0; i < inputs.size(); ++i)
            {
                const auto found = std::find_if(reference->inputs.begin(),
                                                reference->inputs.end(),
                                                [&](const runtime::animation::rig_input& input)
                                                { return input.name == inputs[i].name; });
                const runtime::animation::rig_value& fallback =
                    found != reference->inputs.end() ? found->default_value : inputs[i].default_value;
                if (!same_value(rig->input(i), fallback))
                {
                    values.emplace_back(inputs[i].name, rig->input(i));
                }
            }
            return values;
        }

        // Gives the rig @p animator runs the values of @p values whose input it has, of the same kind: a scalar's
        // and a vector's as they are, a point's (held in the skeleton's model space) as the world position it is
        // now, which the animator keeps and takes into model space before each step.
        void write_rig_inputs(runtime::animator_component& animator, const rig_input_values& values)
        {
            runtime::animation::rig_instance* rig = animator.rig();
            if (rig == nullptr || !rig->is_valid())
            {
                return;
            }
            const std::vector<runtime::animation::rig_input>& inputs = rig->graph()->inputs;
            for (const auto& [name, value] : values)
            {
                const std::size_t index = rig->find_input(name);
                if (index == runtime::animation::rig_graph::npos)
                {
                    continue;
                }
                const bool scalar = value.type == runtime::animation::rig_value_type::scalar;
                switch (inputs[index].type)
                {
                case runtime::animation::rig_input_type::scalar:
                    if (scalar)
                    {
                        animator.set_rig_input(name, value.scalar);
                    }
                    break;
                case runtime::animation::rig_input_type::vector:
                    if (!scalar)
                    {
                        rig->set_input(name, value.vector);
                    }
                    break;
                case runtime::animation::rig_input_type::point:
                    if (!scalar)
                    {
                        animator.set_rig_input(name,
                                               core::math::transform_point(animator.model_to_world(0), value.vector));
                    }
                    break;
                }
            }
        }

        // Gives @p animator @p rig with @p values, posed with them at once: set_rig evaluates the new rig with its
        // inputs at their defaults (a point's at the model's origin until the next step takes it from the world), so
        // the pose shown until the next step would turn the character to them for a frame. Taking the points into
        // model space and advancing by no time twice evaluates the rig with its values and leaves both poses the
        // frame blends between on them; a trigger a script set this frame may fire on those steps, and their
        // transitions are not emitted as events.
        bool swap_rig(runtime::animator_component& animator,
                      std::shared_ptr<const runtime::animation::rig_graph> rig,
                      const rig_input_values& values)
        {
            const bool set = animator.set_rig(std::move(rig));
            write_rig_inputs(animator, values);
            if (animator.rig() != nullptr)
            {
                animator.prepare_rig();
                animator.advance(0.0);
                animator.advance(0.0);
            }
            return set;
        }

        // The node @p selected, or the first below it in depth-first order, carrying an animator; null for none.
        runtime::node* animator_node(runtime::node& selected)
        {
            if (selected.get_component<runtime::animator_component>() != nullptr)
            {
                return &selected;
            }
            for (runtime::node* child : selected.children())
            {
                if (child == nullptr || child->is_destroy_pending())
                {
                    continue;
                }
                if (runtime::node* found = animator_node(*child))
                {
                    return found;
                }
            }
            return nullptr;
        }

        bool is_numbers(const json& value, std::size_t count)
        {
            return value.is_array() && value.size() == count &&
                   std::all_of(value.begin(), value.end(), [](const json& item) { return item.is_number(); });
        }

        json numbers(const float* values, std::size_t count)
        {
            json out = json::array();
            for (std::size_t i = 0; i < count; ++i)
            {
                out.push_back(rig_number(values[i]));
            }
            return out;
        }

        // A text field with the name of a joint of @p skeleton to pick beside it; the value it was given, if any.
        std::optional<std::string>
        edit_joint(const char* label, const std::string& value, const runtime::animation::skeleton* skeleton)
        {
            std::optional<std::string> changed;
            std::array<char, 128> buffer{};
            fill(buffer, value);
            ImGui::SetNextItemWidth(160.0f);
            if (ImGui::InputText(label, buffer.data(), buffer.size()))
            {
                changed = std::string{buffer.data()};
            }
            if (skeleton != nullptr)
            {
                ImGui::SameLine();
                const std::string combo_id = std::string{"##pick"} + label;
                ImGui::SetNextItemWidth(24.0f);
                if (ImGui::BeginCombo(combo_id.c_str(), nullptr, ImGuiComboFlags_NoPreview))
                {
                    for (const runtime::animation::skeleton_joint& joint : skeleton->joints())
                    {
                        if (ImGui::Selectable(joint.name.c_str(), joint.name == value))
                        {
                            changed = joint.name;
                        }
                    }
                    ImGui::EndCombo();
                }
            }
            return changed;
        }
    } // namespace

    void editor_layer::open_rig_graph(const std::string& path)
    {
        rig_graph_panel_state& state = m_rig_graph;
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
        m_show.rig_graph = true;
    }

    void editor_layer::check_rig_graph()
    {
        rig_graph_panel_state& state = m_rig_graph;
        if (state.checked_revision == state.document.revision())
        {
            return;
        }
        state.checked_revision = state.document.revision();
        state.parsed = state.document.parse(state.diagnostic);
    }

    void editor_layer::end_rig_graph_preview()
    {
        rig_graph_panel_state& state = m_rig_graph;
        if (!state.preview_active)
        {
            return;
        }
        if (runtime::node* node = state.preview_node.get(); node != nullptr && !node->is_destroy_pending())
        {
            if (auto* animator = node->get_component<runtime::animator_component>())
            {
                // The game's rig back with the input values the game gave the preview, which a fresh instance would
                // lose (a game may set an input only once: AlphaSamples' pointer sets its reach as the robot spawns),
                // but for those the panel drove, which go back to the values they had as the preview started. Its
                // springs, if it has any, start again from the pose.
                rig_input_values values = game_rig_inputs(*animator, state.preview_saved.get());
                std::erase_if(values, [&state](const auto& entry) { return state.driven[entry.first]; });
                for (const auto& [name, value] : state.preview_saved_inputs)
                {
                    if (state.driven[name])
                    {
                        values.emplace_back(name, value);
                    }
                }
                swap_rig(*animator, state.preview_saved, values);
            }
        }
        state.preview_active = false;
        state.preview_node = {};
        state.preview_saved.reset();
        state.preview_saved_inputs.clear();
        state.driven.clear();
        state.scalars.clear();
        state.vectors.clear();
        state.previewed_revision = static_cast<std::size_t>(-1);
    }

    void editor_layer::update_rig_graph_preview()
    {
        rig_graph_panel_state& state = m_rig_graph;
        runtime::node* target = nullptr;
        if (m_show.rig_graph && state.preview && game_running())
        {
            if (runtime::node* selected = m_selection.get(); selected != nullptr && !selected->is_destroy_pending())
            {
                target = animator_node(*selected);
            }
        }
        if (target == nullptr || (state.preview_active && target != state.preview_node.get()))
        {
            end_rig_graph_preview();
        }
        if (target == nullptr)
        {
            return;
        }
        auto* animator = target->get_component<runtime::animator_component>();
        if (!state.preview_active)
        {
            // Nothing to run until the rig parses once and has a node: an empty rig would only take the game's away.
            if (state.parsed == nullptr || state.parsed->nodes.empty())
            {
                return;
            }
            state.preview_node = target->handle();
            const runtime::animation::rig_instance* current = animator->rig();
            state.preview_saved = current != nullptr ? current->graph() : nullptr;
            state.preview_saved_inputs = game_rig_inputs(*animator, nullptr);
            state.driven.clear();
            state.scalars.clear();
            state.vectors.clear();
            state.preview_active = true;
            state.previewed_revision = static_cast<std::size_t>(-1);
        }
        // The edited rig, once the edit settles (a dragged value is given once, not each frame, so the springs do
        // not start again throughout the drag); while an edit does not parse, or leaves the rig empty, the last rig
        // that did keeps running.
        if (state.parsed != nullptr && !state.parsed->nodes.empty() &&
            state.previewed_revision != state.checked_revision && !state.document.is_changing())
        {
            // It takes the values the game set on the running rig; the rest take the edited rig's defaults.
            if (!swap_rig(*animator, state.parsed, game_rig_inputs(*animator, state.preview_saved.get())))
            {
                state.message = "the selected animator has no skeleton for the rig to pose";
            }
            state.previewed_revision = state.checked_revision;
        }
        const runtime::animation::rig_instance* running = animator->rig();
        if (running == nullptr)
        {
            return;
        }
        for (const runtime::animation::rig_input& input : running->graph()->inputs)
        {
            if (!state.driven[input.name])
            {
                continue;
            }
            if (input.type == runtime::animation::rig_input_type::scalar)
            {
                animator->set_rig_input(input.name, state.scalars[input.name]);
            }
            else
            {
                const std::array<double, 3>& value = state.vectors[input.name];
                animator->set_rig_input(input.name, core::math::dvec3{value[0], value[1], value[2]});
            }
        }
    }

    void editor_layer::draw_rig_graph_window()
    {
        rig_graph_panel_state& state = m_rig_graph;
        if (state.document.revision() == 0)
        {
            state.document.reset();
        }
        check_rig_graph();
        update_rig_graph_preview();
        if (!m_show.rig_graph)
        {
            return;
        }
        const std::string title = std::string{"Rig Graph"} + (state.document.is_dirty() ? " *" : "") + "###Rig Graph";
        ImGui::SetNextWindowSize(ImVec2{860.0f, 560.0f}, ImGuiCond_FirstUseEver);
        if (!ImGui::Begin(title.c_str(), &m_show.rig_graph))
        {
            ImGui::End();
            return;
        }
        draw_rig_graph_toolbar();
        if (ImGui::BeginChild("rig_graph_list", ImVec2{340.0f, 0.0f}, ImGuiChildFlags_Borders))
        {
            draw_rig_graph_inputs();
            ImGui::Separator();
            draw_rig_graph_nodes();
            ImGui::Separator();
            draw_rig_graph_preview();
        }
        ImGui::EndChild();
        ImGui::SameLine();
        if (ImGui::BeginChild("rig_graph_inspector", ImVec2{0.0f, 0.0f}))
        {
            draw_rig_graph_inspector();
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
            else if (ImGui::IsKeyPressed(ImGuiKey_Delete) && state.document.selection().has_value())
            {
                state.document.remove_node(*state.document.selection());
                state.document.settle();
            }
        }
        ImGui::End();
    }

    void editor_layer::draw_rig_graph_toolbar()
    {
        rig_graph_panel_state& state = m_rig_graph;
        rig_graph_document& document = state.document;
        if (ImGui::Button("New"))
        {
            document.reset();
            state.message = "new rig graph";
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(300.0f);
        ImGui::InputTextWithHint("##rig_graph_path", "rigs/<name>.rig.json", state.path.data(), state.path.size());
        ImGui::SameLine();
        if (ImGui::Button("Open"))
        {
            open_rig_graph(state.path.data());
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
        if (state.parsed == nullptr)
        {
            ImGui::TextColored(k_error_colour, "%s", state.diagnostic.message.c_str());
        }
        else if (!state.message.empty())
        {
            ImGui::TextDisabled("%s", state.message.c_str());
        }
    }

    void editor_layer::draw_rig_graph_inputs()
    {
        rig_graph_panel_state& state = m_rig_graph;
        rig_graph_document& document = state.document;
        ImGui::TextUnformatted("Inputs");
        const std::vector<std::string>& types = rig_input_types();
        for (std::size_t i = 0; i < document.input_count(); ++i)
        {
            const json& input = *document.input(i);
            ImGui::PushID(static_cast<int>(i));
            const std::string name = input.value("name", std::string{});
            const bool faulty = state.diagnostic.input == name;
            if (faulty)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, k_error_colour);
            }
            std::array<char, 64> buffer{};
            fill(buffer, name);
            ImGui::SetNextItemWidth(110.0f);
            if (ImGui::InputText("##name", buffer.data(), buffer.size(), ImGuiInputTextFlags_EnterReturnsTrue))
            {
                if (!document.rename_input(i, buffer.data()))
                {
                    state.message = "an input's name is not empty and no other input or output has it";
                }
            }
            if (faulty)
            {
                ImGui::PopStyleColor();
            }
            ImGui::SameLine();
            const std::string type = input.value("type", std::string{"scalar"});
            ImGui::SetNextItemWidth(80.0f);
            if (ImGui::BeginCombo("##type", type.c_str()))
            {
                for (const std::string& option : types)
                {
                    if (ImGui::Selectable(option.c_str(), option == type))
                    {
                        document.set_input_type(i, option);
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            const auto found = input.find("default");
            if (type == "scalar")
            {
                float value = found != input.end() && found->is_number() ? found->get<float>() : 0.0f;
                ImGui::SetNextItemWidth(70.0f);
                if (ImGui::DragFloat("##default", &value, 0.01f))
                {
                    document.set_input_default(i, rig_number(value));
                }
            }
            else
            {
                float value[3] = {0.0f, 0.0f, 0.0f};
                if (found != input.end() && is_numbers(*found, 3))
                {
                    for (std::size_t c = 0; c < 3; ++c)
                    {
                        value[c] = (*found)[c].get<float>();
                    }
                }
                ImGui::SetNextItemWidth(70.0f);
                if (ImGui::DragFloat3("##default", value, 0.01f))
                {
                    document.set_input_default(i, numbers(value, 3));
                }
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("x"))
            {
                document.remove_input(i);
                document.settle();
                ImGui::PopID();
                break;
            }
            ImGui::PopID();
        }
        ImGui::SetNextItemWidth(110.0f);
        ImGui::InputTextWithHint("##new_input", "name", state.new_input_name.data(), state.new_input_name.size());
        ImGui::SameLine();
        ImGui::SetNextItemWidth(80.0f);
        const std::size_t chosen =
            std::min(static_cast<std::size_t>(std::max(state.new_input_type, 0)), types.size() - 1);
        if (ImGui::BeginCombo("##new_input_type", types[chosen].c_str()))
        {
            for (std::size_t t = 0; t < types.size(); ++t)
            {
                if (ImGui::Selectable(types[t].c_str(), t == chosen))
                {
                    state.new_input_type = static_cast<int>(t);
                }
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        if (ImGui::Button("Add input"))
        {
            document.add_input(state.new_input_name.data(), types[chosen]);
            document.settle();
            state.new_input_name[0] = '\0';
        }
    }

    void editor_layer::draw_rig_graph_nodes()
    {
        rig_graph_panel_state& state = m_rig_graph;
        rig_graph_document& document = state.document;
        ImGui::TextUnformatted("Nodes, in the order they run");
        const std::vector<std::string>& types = rig_node_types();
        std::optional<std::size_t> remove;
        std::optional<std::pair<std::size_t, std::size_t>> move;
        const std::vector<rig_dangling_operand> dangling = document.dangling_operands();
        for (std::size_t i = 0; i < document.node_count(); ++i)
        {
            ImGui::PushID(static_cast<int>(i));
            // Red where the parser's error points; amber where an operand reads a slot nothing before it writes.
            std::string reads_nothing;
            for (const rig_dangling_operand& operand : dangling)
            {
                if (operand.node == i)
                {
                    reads_nothing += (reads_nothing.empty() ? "" : ", ") + operand.key + " reads $" + operand.name;
                }
            }
            const bool faulty = state.diagnostic.node == i;
            const bool colour = faulty || !reads_nothing.empty();
            if (colour)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, faulty ? k_error_colour : k_warning_colour);
            }
            const std::string label = std::to_string(i) + "  " + describe_rig_node(*document.node(i));
            if (ImGui::Selectable(label.c_str(), document.selection() == i))
            {
                document.select(i);
            }
            if (colour)
            {
                ImGui::PopStyleColor();
            }
            if (!reads_nothing.empty() && ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("No input or node before it writes what it reads: %s", reads_nothing.c_str());
            }
            if (ImGui::BeginPopupContextItem("node_menu"))
            {
                if (ImGui::MenuItem("Move up", nullptr, false, i > 0))
                {
                    move = std::pair{i, i - 1};
                }
                if (ImGui::MenuItem("Move down", nullptr, false, i + 1 < document.node_count()))
                {
                    move = std::pair{i, i + 1};
                }
                if (ImGui::BeginMenu("Insert before"))
                {
                    for (const std::string& type : types)
                    {
                        if (ImGui::MenuItem(type.c_str()))
                        {
                            document.add_node(type, i);
                            document.settle();
                        }
                    }
                    ImGui::EndMenu();
                }
                if (ImGui::MenuItem("Delete", "Del"))
                {
                    remove = i;
                }
                ImGui::EndPopup();
            }
            ImGui::PopID();
        }
        if (move.has_value())
        {
            document.move_node(move->first, move->second);
            document.settle();
        }
        if (remove.has_value())
        {
            document.remove_node(*remove);
            document.settle();
        }
        const std::size_t chosen =
            std::min(static_cast<std::size_t>(std::max(state.new_node_type, 0)), types.size() - 1);
        ImGui::SetNextItemWidth(150.0f);
        if (ImGui::BeginCombo("##new_node_type", types[chosen].c_str()))
        {
            for (std::size_t t = 0; t < types.size(); ++t)
            {
                if (ImGui::Selectable(types[t].c_str(), t == chosen))
                {
                    state.new_node_type = static_cast<int>(t);
                }
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        if (ImGui::Button("Add node"))
        {
            // After the selected node, or at the end.
            const std::optional<std::size_t> selected = document.selection();
            document.add_node(types[chosen], selected.has_value() ? *selected + 1 : document.node_count());
            document.settle();
        }
    }

    void editor_layer::draw_rig_graph_inspector()
    {
        rig_graph_panel_state& state = m_rig_graph;
        rig_graph_document& document = state.document;
        const std::optional<std::size_t> selected = document.selection();
        if (!selected.has_value() || document.node(*selected) == nullptr)
        {
            ImGui::TextDisabled("Select a node to edit its fields.");
            return;
        }
        const std::size_t index = *selected;
        // A copy: an edit replaces the document's JSON as the fields are drawn.
        const json node = *document.node(index);
        const std::string type = node.value("type", std::string{});
        ImGui::Text("Node %zu: %s", index, type.c_str());
        if (state.diagnostic.node == index)
        {
            ImGui::TextColored(k_error_colour, "%s", state.diagnostic.message.c_str());
        }
        for (const rig_dangling_operand& operand : document.dangling_operands())
        {
            if (operand.node == index)
            {
                ImGui::TextColored(k_warning_colour,
                                   "%s reads $%s, which no input or node before this one writes",
                                   operand.key.c_str(),
                                   operand.name.c_str());
            }
        }
        const runtime::animation::skeleton* skeleton = nullptr;
        if (runtime::node* previewed = state.preview_node.get(); state.preview_active && previewed != nullptr)
        {
            if (const auto* animator = previewed->get_component<runtime::animator_component>())
            {
                skeleton = animator->skeleton().get();
            }
        }
        const std::vector<std::string> operand_keys = rig_operand_keys(type);
        const std::vector<std::string> slots = document.slots_before(index);
        std::optional<std::string> remove_key;

        for (const auto& [key, value] : node.items())
        {
            if (key == "type")
            {
                continue;
            }
            ImGui::PushID(key.c_str());
            if (ImGui::SmallButton("x"))
            {
                remove_key = key;
            }
            ImGui::SameLine();
            ImGui::TextUnformatted(key.c_str());
            ImGui::SameLine(150.0f);
            const bool operand = std::find(operand_keys.begin(), operand_keys.end(), key) != operand_keys.end();
            if (key == "output" && value.is_string())
            {
                // Renamed with every operand after the node that reads it, once Enter takes the name.
                std::array<char, 128> buffer{};
                fill(buffer, value.get<std::string>());
                ImGui::SetNextItemWidth(160.0f);
                if (ImGui::InputText("##output", buffer.data(), buffer.size(), ImGuiInputTextFlags_EnterReturnsTrue) &&
                    !document.rename_output(index, buffer.data()) && value.get<std::string>() != buffer.data())
                {
                    state.message = "an output's name is not empty and no input or other output has it";
                }
            }
            else if (key == "joint" || key == "root" || key == "source")
            {
                if (const auto picked =
                        edit_joint("##joint", value.is_string() ? value.get<std::string>() : "", skeleton))
                {
                    document.set_node_field(index, key, *picked);
                }
            }
            else if (key == "op" && value.is_string())
            {
                const std::string op = value.get<std::string>();
                ImGui::SetNextItemWidth(160.0f);
                if (ImGui::BeginCombo("##op", op.c_str()))
                {
                    for (const char* option : k_math_ops)
                    {
                        if (ImGui::Selectable(option, op == option))
                        {
                            document.set_node_field(index, key, option);
                        }
                    }
                    ImGui::EndCombo();
                }
            }
            else if (key == "space" && value.is_string())
            {
                const std::string space = value.get<std::string>();
                ImGui::SetNextItemWidth(160.0f);
                if (ImGui::BeginCombo("##space", space.c_str()))
                {
                    for (const char* option : {"model", "local"})
                    {
                        if (ImGui::Selectable(option, space == option))
                        {
                            document.set_node_field(index, key, option);
                        }
                    }
                    ImGui::EndCombo();
                }
            }
            else if (operand && value.is_string())
            {
                // An operand that reads a slot or a parameter: picked from the slots before the node, or typed.
                const std::string reads = value.get<std::string>();
                ImGui::SetNextItemWidth(160.0f);
                if (ImGui::BeginCombo("##slot", reads.c_str()))
                {
                    for (const std::string& slot : slots)
                    {
                        const std::string named = "$" + slot;
                        if (ImGui::Selectable(named.c_str(), named == reads))
                        {
                            document.set_node_field(index, key, named);
                        }
                    }
                    if (ImGui::Selectable("a number"))
                    {
                        document.set_node_field(index, key, 0);
                    }
                    if (ImGui::Selectable("a vector"))
                    {
                        document.set_node_field(index, key, json::array({0, 0, 0}));
                    }
                    ImGui::EndCombo();
                }
                ImGui::SameLine();
                std::array<char, 128> buffer{};
                fill(buffer, reads);
                ImGui::SetNextItemWidth(120.0f);
                if (ImGui::InputText("##typed", buffer.data(), buffer.size(), ImGuiInputTextFlags_EnterReturnsTrue))
                {
                    document.set_node_field(index, key, std::string{buffer.data()});
                }
            }
            else if (value.is_number())
            {
                float number = value.get<float>();
                ImGui::SetNextItemWidth(160.0f);
                if (ImGui::DragFloat("##number", &number, 0.01f))
                {
                    document.set_node_field(index, key, rig_number(number));
                }
                if (operand)
                {
                    ImGui::SameLine();
                    if (ImGui::SmallButton("read a slot"))
                    {
                        document.set_node_field(index, key, slots.empty() ? "@" : "$" + slots.front());
                    }
                }
            }
            else if (value.is_boolean())
            {
                bool flag = value.get<bool>();
                if (ImGui::Checkbox("##flag", &flag))
                {
                    document.set_node_field(index, key, flag);
                }
            }
            else if (value.is_string())
            {
                std::array<char, 256> buffer{};
                fill(buffer, value.get<std::string>());
                ImGui::SetNextItemWidth(220.0f);
                if (ImGui::InputText("##text", buffer.data(), buffer.size()))
                {
                    document.set_node_field(index, key, std::string{buffer.data()});
                }
            }
            else if (is_numbers(value, 3) || is_numbers(value, 4))
            {
                float values[4] = {0.0f, 0.0f, 0.0f, 0.0f};
                for (std::size_t c = 0; c < value.size(); ++c)
                {
                    values[c] = value[c].get<float>();
                }
                ImGui::SetNextItemWidth(220.0f);
                const bool changed = value.size() == 3 ? ImGui::DragFloat3("##vector", values, 0.01f)
                                                       : ImGui::DragFloat4("##rotation", values, 0.01f);
                if (changed)
                {
                    document.set_node_field(index, key, numbers(values, value.size()));
                }
                if (operand)
                {
                    ImGui::SameLine();
                    if (ImGui::SmallButton("read a slot"))
                    {
                        document.set_node_field(index, key, slots.empty() ? "@" : "$" + slots.front());
                    }
                }
            }
            else
            {
                // A list of effectors or colliders, or anything else: its JSON, applied once it parses.
                // Filled again whenever the document changes under it, so an undo or a rename shows.
                state.json_field.sync(std::to_string(index) + "/" + key, document.revision(), value);
                ImGui::NewLine();
                input_text_multiline("##json", state.json_field.text, ImVec2{-1.0f, ImGui::GetTextLineHeight() * 8.0f});
                if (ImGui::SmallButton("Apply"))
                {
                    json parsed = json::parse(state.json_field.text, nullptr, false);
                    if (parsed.is_discarded())
                    {
                        state.message = "the field '" + key + "' is not JSON";
                    }
                    else
                    {
                        document.set_node_field(index, key, std::move(parsed));
                        document.settle();
                    }
                }
            }
            ImGui::PopID();
        }
        if (remove_key.has_value())
        {
            document.set_node_field(index, *remove_key, json{});
            document.settle();
        }

        ImGui::Separator();
        ImGui::SetNextItemWidth(120.0f);
        ImGui::InputTextWithHint("##new_field", "field", state.new_field_key.data(), state.new_field_key.size());
        ImGui::SameLine();
        ImGui::SetNextItemWidth(160.0f);
        ImGui::InputTextWithHint("##new_value",
                                 "value as JSON: 1, [0, 1, 0], \"$x\"",
                                 state.new_field_value.data(),
                                 state.new_field_value.size());
        ImGui::SameLine();
        if (ImGui::Button("Add field"))
        {
            json parsed = json::parse(state.new_field_value.data(), nullptr, false);
            if (parsed.is_discarded() || state.new_field_key[0] == '\0')
            {
                state.message = "a field needs a name and a value in JSON";
            }
            else if (document.set_node_field(index, state.new_field_key.data(), std::move(parsed)))
            {
                document.settle();
                state.new_field_key[0] = '\0';
                state.new_field_value[0] = '\0';
            }
        }
    }

    void editor_layer::draw_rig_graph_preview()
    {
        rig_graph_panel_state& state = m_rig_graph;
        ImGui::Checkbox("Preview on the selected character", &state.preview);
        if (!state.preview)
        {
            return;
        }
        if (!game_running())
        {
            ImGui::TextDisabled("The preview runs while the game plays.");
            return;
        }
        runtime::node* previewed = state.preview_node.get();
        if (!state.preview_active || previewed == nullptr)
        {
            ImGui::TextDisabled("Select a character: a node with an animator, or one above it.");
            return;
        }
        ImGui::TextColored(k_preview_colour, "Running on '%s'", std::string{previewed->name().view()}.c_str());
        auto* animator = previewed->get_component<runtime::animator_component>();
        const runtime::animation::rig_instance* running = animator != nullptr ? animator->rig() : nullptr;
        if (running == nullptr)
        {
            return;
        }
        ImGui::TextDisabled("Inputs the panel drives (the rest are the game's):");
        for (const runtime::animation::rig_input& input : running->graph()->inputs)
        {
            ImGui::PushID(input.name.c_str());
            bool& driven = state.driven[input.name];
            if (ImGui::Checkbox(input.name.c_str(), &driven) && driven)
            {
                // Driven from the value it has now: a vector's in the skeleton's model space, a point's taken from
                // there into the world.
                const runtime::animation::rig_value* now = running->value(input.name);
                if (input.type == runtime::animation::rig_input_type::scalar)
                {
                    state.scalars[input.name] = now != nullptr ? now->scalar : 0.0f;
                }
                else
                {
                    const core::math::vec3 model = now != nullptr ? now->vector : core::math::vec3{0.0f, 0.0f, 0.0f};
                    const core::math::dvec3 value =
                        input.type == runtime::animation::rig_input_type::point
                            ? core::math::transform_point(animator->model_to_world(0), model)
                            : core::math::dvec3{model};
                    state.vectors[input.name] = {value.x, value.y, value.z};
                }
            }
            if (driven)
            {
                ImGui::SameLine();
                ImGui::SetNextItemWidth(160.0f);
                if (input.type == runtime::animation::rig_input_type::scalar)
                {
                    ImGui::DragFloat("##value", &state.scalars[input.name], 0.01f);
                }
                else
                {
                    ImGui::DragScalarN("##value", ImGuiDataType_Double, state.vectors[input.name].data(), 3, 0.01f);
                }
            }
            ImGui::PopID();
        }
    }

    void editor_layer::rehearse_rig_graph()
    {
        rig_graph_panel_state& state = m_rig_graph;
        if (state.rehearsal_frame < 0)
        {
            return;
        }
        ++state.rehearsal_frame;
        const std::optional<std::string> file =
            core::os::environment_variable("ALPHAENGINE_EDITOR_RIG_GRAPH_REHEARSAL");
        if (!file.has_value() || file->empty())
        {
            return;
        }
        rig_graph_document& document = state.document;
        const auto fail = [&state](const std::string& message)
        {
            LOG_ERR("editor: the rig graph rehearsal %s", message.c_str());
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
            // The sample's rig opened, a node edited, undone and redone, saved and reopened.
            open_rig_graph(k_rehearsal_rig);
            if (document.path() != k_rehearsal_rig)
            {
                fail("could not open " + std::string{k_rehearsal_rig} + ": " + state.message);
                return;
            }
            check_rig_graph();
            if (state.parsed == nullptr)
            {
                fail("opened a rig that does not parse: " + state.diagnostic.message);
                return;
            }
            std::optional<std::size_t> look;
            for (std::size_t i = 0; i < document.node_count(); ++i)
            {
                if (document.node(i)->value("type", std::string{}) == "look_at")
                {
                    look = i;
                }
            }
            if (!look.has_value())
            {
                fail("found no look_at node in the sample's rig");
                return;
            }
            const std::string before = document.text();
            const json angle_before = document.node(*look)->value("max_angle", json{});
            document.select(look);
            // The edit widens the head's reach: the preview runs it in the game, whose script checks that the head
            // follows the orb within 55 degrees of the robot's facing.
            if (!document.set_node_field(*look, "max_angle", rig_number(80.0f)))
            {
                fail("could not edit the look_at node's max_angle");
                return;
            }
            document.settle();
            const std::string edited = document.text();
            document.undo();
            if (document.text() != before)
            {
                fail("did not restore the rig as it was on undo");
                return;
            }
            document.redo();
            if (document.text() != edited)
            {
                fail("did not restore the edit on redo");
                return;
            }
            std::string error;
            if (!document.save_as(*file, error))
            {
                fail("could not save the rig: " + error);
                return;
            }
            rig_graph_document reopened;
            if (!reopened.open(*file, error))
            {
                fail("could not reopen the saved rig: " + error);
                return;
            }
            if (reopened.content() != document.content() || reopened.text() != document.text())
            {
                fail("saved a rig that does not reopen as the rig edited");
                return;
            }
            rig_graph_diagnostic diagnostic;
            if (reopened.parse(diagnostic) == nullptr)
            {
                fail("saved a rig the engine does not read: " + diagnostic.message);
                return;
            }
            LOG_INF("editor: rig graph rehearsal: opened %s, edited node %zu (look_at max_angle %s to 80), undid and "
                    "redid it, and saved %s, which reopens unchanged",
                    k_rehearsal_rig,
                    *look,
                    angle_before.dump().c_str(),
                    file->c_str());
            start_play();
            next();
            return;
        }
        case 1:
        {
            // The robot's animator, which its script gives the sample's rig, selected once it has spawned.
            if (!playing())
            {
                return;
            }
            runtime::node* found = nullptr;
            runtime::scene_manager& scenes = *m_engine->scenes;
            for (std::size_t index = 0; index < scenes.scene_count() && found == nullptr; ++index)
            {
                runtime::scene& scene = scenes.scene_at(index);
                if (!scenes.is_enabled(scene))
                {
                    continue;
                }
                scene.each<runtime::animator_component>(
                    [&found](runtime::node& owner, runtime::animator_component& animator)
                    {
                        if (found == nullptr && animator.rig() != nullptr && owner.is_effective_active())
                        {
                            found = &owner;
                        }
                    });
            }
            if (found == nullptr)
            {
                if (state.rehearsal_frame - state.rehearsal_stage_frame > 600)
                {
                    fail("found no animator running a rig in the game");
                }
                return;
            }
            const runtime::animation::rig_instance* game_rig =
                found->get_component<runtime::animator_component>()->rig();
            m_selection = found->handle();
            m_show.rig_graph = true;
            state.preview = true;
            LOG_INF("editor: rig graph rehearsal: Play; previewing on '%s', whose animator runs a rig of %zu nodes",
                    std::string{found->name().view()}.c_str(),
                    game_rig->graph()->nodes.size());
            next();
            return;
        }
        case 2:
        {
            runtime::node* previewed = state.preview_node.get();
            auto* animator = previewed != nullptr ? previewed->get_component<runtime::animator_component>() : nullptr;
            const runtime::animation::rig_instance* running = animator != nullptr ? animator->rig() : nullptr;
            if (!state.preview_active || running == nullptr || running->graph() != state.parsed)
            {
                fail("did not see the selected animator run the rig as edited");
                return;
            }
            const auto game_rig = state.preview_saved;
            if (game_rig == nullptr)
            {
                fail("kept no rig of the game's to give back");
                return;
            }
            // The preview turned off: the animator runs the game's rig again, with the input values the game set
            // (the orb's place), a point's given back in the world.
            const rig_input_values game_inputs = game_rig_inputs(*animator, game_rig.get());
            state.preview = false;
            update_rig_graph_preview();
            const runtime::animation::rig_instance* after = animator->rig();
            if (after == nullptr || after->graph() != game_rig)
            {
                fail("did not give the animator its own rig back when the preview ended");
                return;
            }
            for (const auto& [name, value] : game_inputs)
            {
                const runtime::animation::rig_value* now = after->value(name);
                if (now == nullptr || std::abs(now->scalar - value.scalar) > 1e-4f ||
                    core::math::length(now->vector - value.vector) > 1e-3f)
                {
                    fail("did not give the game's rig back the value of its input '" + name + "'");
                    return;
                }
            }
            LOG_INF("editor: rig graph rehearsal: the robot's animator ran the edited rig while previewed and got "
                    "its own back after, with the %zu input values the game set",
                    game_inputs.size());
            stop_play();
            state.preview = true;
            next();
            return;
        }
        case 3:
        {
            if (playing())
            {
                return;
            }
            LOG_INF("editor: rig graph rehearsal: done; the rig was edited, saved, reopened unchanged and previewed");
            next();
            return;
        }
        default:
            return;
        }
    }
} // namespace editor

#endif
