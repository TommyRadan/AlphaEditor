// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file state_tree_panel.cpp
 * @brief The State Tree panel: a state tree's hierarchy of states, the
 *        selected state's enter conditions, tasks and transitions, the
 *        tree's evaluators and blackboard defaults, all edited through the
 *        panel's undo history, and, while the game plays, the live active
 *        path, time in state and blackboard of the selected node's tree.
 */

#ifdef ALPHAENGINE_HAS_IMGUI

#include <editor/editor_layer.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

#include <imgui.h>

#include <assets/asset_database.hpp>
#include <assets/state_tree.hpp>
#include <core/guid.hpp>
#include <core/log.hpp>
#include <core/os/os.hpp>
#include <runtime/ai/behavior_tree.hpp>
#include <runtime/ai/state_tree.hpp>
#include <runtime/components/state_tree_component.hpp>
#include <runtime/engine.hpp>
#include <runtime/node.hpp>
#include <runtime/reflection.hpp>
#include <runtime/scene.hpp>
#include <runtime/scene_manager.hpp>

namespace editor
{
    namespace
    {
        using json = nlohmann::ordered_json;
        using trigger = assets::state_transition_trigger;

        constexpr std::array<trigger, 5> k_triggers{
            trigger::success, trigger::failure, trigger::condition, trigger::event, trigger::delay};
        constexpr std::array<const char*, 4> k_value_kinds{"boolean", "number", "string", "vector"};

        const ImVec4 k_active_colour{0.35f, 0.85f, 0.45f, 1.0f};
        const ImVec4 k_error_colour{1.0f, 0.4f, 0.35f, 1.0f};

        // The node the state tree rehearsal gives its tree.
        constexpr const char* k_rehearsal_node = "state_tree_rehearsal";

        template<std::size_t Size>
        void fill(std::array<char, Size>& buffer, const std::string& text)
        {
            const std::size_t count = std::min(text.size(), Size - 1);
            std::memcpy(buffer.data(), text.data(), count);
            buffer[count] = '\0';
        }

        // The kind of a blackboard default or an argument as the combo lists it: boolean, number, string, vector.
        int value_kind(const json& value)
        {
            if (value.is_boolean())
            {
                return 0;
            }
            if (value.is_number())
            {
                return 1;
            }
            if (value.is_array())
            {
                return 3;
            }
            return 2;
        }

        json value_of_kind(int kind)
        {
            switch (kind)
            {
            case 0:
                return false;
            case 1:
                return 0.0;
            case 3:
                return json::array({0.0, 0.0, 0.0});
            default:
                return "";
            }
        }

        // Edits @p value in place by its kind; whether it changed.
        bool edit_value(const char* label, json& value)
        {
            if (value.is_boolean())
            {
                bool flag = value.get<bool>();
                const bool changed = ImGui::Checkbox(label, &flag);
                value = flag;
                return changed;
            }
            if (value.is_number())
            {
                double number = value.get<double>();
                const bool changed = ImGui::InputDouble(label, &number, 0.0, 0.0, "%.4g");
                if (changed)
                {
                    value = number;
                }
                return changed;
            }
            if (value.is_array() && value.size() == 3)
            {
                float vector[3] = {value[0].get<float>(), value[1].get<float>(), value[2].get<float>()};
                const bool changed = ImGui::DragFloat3(label, vector, 0.05f);
                if (changed)
                {
                    value = json::array({vector[0], vector[1], vector[2]});
                }
                return changed;
            }
            std::array<char, 256> text{};
            fill(text, value.is_string() ? value.get<std::string>() : std::string{});
            const bool changed = ImGui::InputText(label, text.data(), text.size());
            if (changed)
            {
                value = std::string{text.data()};
            }
            return changed;
        }

        // A key of @p object no other key has: @p base, or @p base with a number.
        std::string unique_key(const json& object, const std::string& base)
        {
            if (!object.is_object() || !object.contains(base))
            {
                return base;
            }
            for (int number = 2;; ++number)
            {
                std::string candidate = base + std::to_string(number);
                if (!object.contains(candidate))
                {
                    return candidate;
                }
            }
        }

        // Edits a key / value table (a leaf's arguments): each key renamed on Enter, its kind and value, removed;
        // a key added. Whether it changed.
        bool edit_arguments(json& args)
        {
            bool changed = false;
            if (!args.is_object())
            {
                args = json::object();
            }
            std::optional<std::string> removed;
            std::optional<std::pair<std::string, std::string>> renamed;
            if (ImGui::BeginTable("args", 4, ImGuiTableFlags_SizingStretchProp))
            {
                for (auto& [key, value] : args.items())
                {
                    ImGui::PushID(key.c_str());
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    std::array<char, 128> typed{};
                    fill(typed, key);
                    ImGui::SetNextItemWidth(-1.0f);
                    if (ImGui::InputText("##key", typed.data(), typed.size(), ImGuiInputTextFlags_EnterReturnsTrue))
                    {
                        renamed = std::make_pair(key, std::string{typed.data()});
                    }
                    ImGui::TableNextColumn();
                    int kind = value_kind(value);
                    ImGui::SetNextItemWidth(80.0f);
                    if (ImGui::Combo("##kind", &kind, k_value_kinds.data(), static_cast<int>(k_value_kinds.size())) &&
                        kind != value_kind(value))
                    {
                        value = value_of_kind(kind);
                        changed = true;
                    }
                    ImGui::TableNextColumn();
                    ImGui::SetNextItemWidth(-1.0f);
                    changed = edit_value("##value", value) || changed;
                    ImGui::TableNextColumn();
                    if (ImGui::SmallButton("x"))
                    {
                        removed = key;
                    }
                    ImGui::PopID();
                }
                ImGui::EndTable();
            }
            if (removed.has_value())
            {
                args.erase(*removed);
                changed = true;
            }
            if (renamed.has_value() && !renamed->second.empty() && !args.contains(renamed->second))
            {
                json rebuilt = json::object();
                for (auto& [key, value] : args.items())
                {
                    rebuilt[key == renamed->first ? renamed->second : key] = std::move(value);
                }
                args = std::move(rebuilt);
                changed = true;
            }
            if (ImGui::SmallButton("+ argument"))
            {
                args[unique_key(args, "key")] = "";
                changed = true;
            }
            return changed;
        }

        // Edits @p leaf: what it runs (a registered name, picked or typed, or a script), and its arguments. A
        // condition leaf when @p condition, else a task leaf; either may name a script instead. Whether it changed.
        bool edit_leaf(json& leaf, bool condition)
        {
            bool changed = false;
            const state_leaf_kind registered = condition ? state_leaf_kind::condition : state_leaf_kind::task;
            const state_leaf_kind kind = leaf_kind_of(leaf);
            int script = kind == state_leaf_kind::script ? 1 : 0;
            ImGui::SetNextItemWidth(110.0f);
            const char* kinds[] = {condition ? "condition" : "task", "script"};
            if (ImGui::Combo("##leaf_kind", &script, kinds, 2))
            {
                json args = leaf.value("args", json::object());
                leaf = script == 1 ? make_leaf(state_leaf_kind::script, "scripts/ai/<name>.lua")
                                   : make_leaf(registered, condition ? "is_set" : "log");
                if (!args.empty())
                {
                    leaf["args"] = std::move(args);
                }
                changed = true;
            }
            ImGui::SameLine();
            const char* key = script == 1 ? "script" : (condition ? "condition" : "task");
            std::array<char, 256> name{};
            fill(name, leaf_name_of(leaf));
            ImGui::SetNextItemWidth(script == 1 ? -1.0f : 160.0f);
            if (ImGui::InputText("##leaf_name", name.data(), name.size()))
            {
                leaf[key] = std::string{name.data()};
                changed = true;
            }
            if (script == 0)
            {
                ImGui::SameLine();
                if (ImGui::BeginCombo("##registered", nullptr, ImGuiComboFlags_NoPreview))
                {
                    for (const std::string& each : registered_leaf_names(registered))
                    {
                        if (ImGui::Selectable(each.c_str(), each == leaf_name_of(leaf)))
                        {
                            leaf[key] = each;
                            changed = true;
                        }
                    }
                    ImGui::EndCombo();
                }
                const std::string current = leaf_name_of(leaf);
                const bool known = condition ? runtime::ai::has_condition(current) : runtime::ai::has_task(current);
                if (!known)
                {
                    ImGui::SameLine();
                    ImGui::TextColored(k_error_colour, "not registered");
                }
            }
            json args = leaf.value("args", json::object());
            if (edit_arguments(args))
            {
                if (args.empty())
                {
                    leaf.erase("args");
                }
                else
                {
                    leaf["args"] = std::move(args);
                }
                changed = true;
            }
            return changed;
        }

        const char* list_title(state_leaf_list list)
        {
            switch (list)
            {
            case state_leaf_list::conditions:
                return "Enter conditions";
            case state_leaf_list::tasks:
                return "Tasks";
            case state_leaf_list::evaluators:
                return "Evaluators";
            }
            return "Leaves";
        }

        // Draws the leaves of @p list with their edits; their up, down and remove buttons; and an add button.
        void draw_leaf_list(state_tree_document& document, const state_path& path, state_leaf_list list)
        {
            ImGui::PushID(static_cast<int>(list));
            ImGui::SeparatorText(list_title(list));
            const bool condition = list == state_leaf_list::conditions;
            const std::size_t count = document.leaf_count(path, list);
            for (std::size_t index = 0; index < count; ++index)
            {
                const json* current = document.leaf(path, list, index);
                if (current == nullptr)
                {
                    break;
                }
                ImGui::PushID(static_cast<int>(index));
                const std::string label = describe_leaf(*current) + "###leaf";
                const bool open = ImGui::TreeNodeEx(label.c_str(), ImGuiTreeNodeFlags_SpanAvailWidth);
                ImGui::SameLine(ImGui::GetContentRegionAvail().x - 60.0f);
                bool removed = false;
                if (ImGui::SmallButton("^") && index > 0)
                {
                    document.move_leaf(path, list, index, index - 1);
                    document.settle();
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("v") && index + 1 < count)
                {
                    document.move_leaf(path, list, index, index + 1);
                    document.settle();
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("x"))
                {
                    document.remove_leaf(path, list, index);
                    document.settle();
                    removed = true;
                }
                if (open)
                {
                    if (!removed)
                    {
                        if (const json* still = document.leaf(path, list, index))
                        {
                            json edited = *still;
                            if (edit_leaf(edited, condition))
                            {
                                document.set_leaf(path, list, index, std::move(edited));
                            }
                        }
                    }
                    ImGui::TreePop();
                }
                ImGui::PopID();
                if (removed)
                {
                    break;
                }
            }
            const char* add =
                condition ? "+ condition" : (list == state_leaf_list::evaluators ? "+ evaluator" : "+ task");
            if (ImGui::SmallButton(add))
            {
                json leaf = condition ? make_leaf(state_leaf_kind::condition, "is_set")
                                      : make_leaf(state_leaf_kind::task, "log");
                leaf["args"] = condition ? json{{"key", "target"}} : json{{"message", "hello"}};
                document.add_leaf(path, list, std::move(leaf));
                document.settle();
            }
            ImGui::PopID();
        }

        // Edits @p transition: its trigger, what the trigger needs and its target. Whether it changed.
        bool edit_transition(json& transition, const std::vector<std::string>& names)
        {
            bool changed = false;
            const std::string on = transition.value("on", std::string{"success"});
            int selected = 0;
            std::array<const char*, k_triggers.size()> labels{};
            for (std::size_t index = 0; index < k_triggers.size(); ++index)
            {
                labels[index] = assets::state_transition_trigger_name(k_triggers[index]).data();
                if (on == labels[index])
                {
                    selected = static_cast<int>(index);
                }
            }
            ImGui::SetNextItemWidth(110.0f);
            if (ImGui::Combo("##on", &selected, labels.data(), static_cast<int>(labels.size())))
            {
                transition = make_transition(k_triggers[static_cast<std::size_t>(selected)],
                                             transition.value("to", std::string{}));
                changed = true;
            }
            ImGui::SameLine();
            ImGui::TextUnformatted("to");
            ImGui::SameLine();
            ImGui::SetNextItemWidth(-1.0f);
            const std::string to = transition.value("to", std::string{});
            if (ImGui::BeginCombo("##to", to.c_str()))
            {
                for (const std::string& name : names)
                {
                    if (ImGui::Selectable(name.c_str(), name == to))
                    {
                        transition["to"] = name;
                        changed = true;
                    }
                }
                ImGui::EndCombo();
            }
            const trigger kind = k_triggers[static_cast<std::size_t>(selected)];
            if (kind == trigger::event)
            {
                json event = transition.value("event", json{""});
                if (edit_value("Event", event))
                {
                    transition["event"] = event;
                    changed = true;
                }
            }
            else if (kind == trigger::delay)
            {
                float seconds = transition.value("seconds", 0.0f);
                if (ImGui::DragFloat("Seconds", &seconds, 0.05f, 0.0f, 3600.0f, "%.2f"))
                {
                    transition["seconds"] = std::max(seconds, 0.0f);
                    changed = true;
                }
            }
            else if (kind == trigger::condition)
            {
                json condition = transition.value("condition", make_leaf(state_leaf_kind::condition, "is_set"));
                ImGui::PushID("condition");
                if (edit_leaf(condition, true))
                {
                    transition["condition"] = std::move(condition);
                    changed = true;
                }
                ImGui::PopID();
            }
            return changed;
        }
    } // namespace

    void editor_layer::open_state_tree(const std::string& path)
    {
        state_tree_panel_state& state = m_state_tree;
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
        m_show.state_tree = true;
    }

    void editor_layer::check_state_tree()
    {
        state_tree_panel_state& state = m_state_tree;
        if (state.checked_revision == state.document.revision())
        {
            return;
        }
        state.checked_revision = state.document.revision();
        const std::string label = state.document.path().empty() ? std::string{"(unsaved)"} : state.document.path();
        state.parses = state.document.parse(label, state.diagnostic).has_value();
    }

    void editor_layer::follow_state_tree()
    {
        state_tree_panel_state& state = m_state_tree;
        state.live.reset();
        if (!state.follow)
        {
            return;
        }
        runtime::node* selected = m_selection.get();
        if (selected != nullptr && selected->get_component<runtime::state_tree_component>() != nullptr)
        {
            state.node = selected->handle();
        }
        runtime::node* followed = state.node.get();
        const auto* component =
            followed != nullptr ? followed->get_component<runtime::state_tree_component>() : nullptr;
        if (component == nullptr)
        {
            return;
        }
        // In edit mode the followed node's tree opens in the panel, once per reference, unless the open tree has
        // unsaved edits.
        const std::string& reference = component->reference();
        if (!playing() && !reference.empty() && reference != state.opened_reference && !state.document.is_dirty())
        {
            std::string path = reference;
            if (const std::optional<core::guid> guid = core::guid::parse(reference))
            {
                if (const std::optional<std::string> found = m_context->asset_database().path_of(*guid))
                {
                    path = *found;
                }
            }
            state.opened_reference = reference;
            if (path != state.document.path())
            {
                open_state_tree(path);
            }
        }
        if (const runtime::ai::state_tree_instance* instance = component->instance())
        {
            state.live = read_state_tree(*instance);
            const std::string path = describe_active_path(*state.live);
            if (path != state.live_path)
            {
                state.live_path = path;
                if (state.rehearsal_frame >= 0 && !path.empty())
                {
                    LOG_INF("editor: state tree rehearsal: the panel shows the active path %s", path.c_str());
                }
            }
        }
    }

    void editor_layer::draw_state_tree_window()
    {
        state_tree_panel_state& state = m_state_tree;
        if (state.document.content().is_null())
        {
            state.document.reset();
        }
        if (!m_show.state_tree)
        {
            return;
        }
        follow_state_tree();
        check_state_tree();
        const std::string title = std::string{"State Tree"} + (state.document.is_dirty() ? " *" : "") + "###State Tree";
        ImGui::SetNextWindowSize(ImVec2{820.0f, 520.0f}, ImGuiCond_FirstUseEver);
        if (!ImGui::Begin(title.c_str(), &m_show.state_tree))
        {
            ImGui::End();
            return;
        }
        draw_state_tree_toolbar();
        const float side = 260.0f;
        if (ImGui::BeginChild("state_tree_states", ImVec2{side, 0.0f}, ImGuiChildFlags_Borders))
        {
            draw_state_tree_states();
            draw_state_tree_live();
        }
        ImGui::EndChild();
        ImGui::SameLine();
        if (ImGui::BeginChild("state_tree_inspector", ImVec2{0.0f, 0.0f}))
        {
            draw_state_tree_inspector();
            draw_state_tree_tree_settings();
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
        }
        ImGui::End();
    }

    void editor_layer::draw_state_tree_toolbar()
    {
        state_tree_panel_state& state = m_state_tree;
        state_tree_document& document = state.document;
        if (ImGui::Button("New"))
        {
            document.reset();
            state.message = "new state tree";
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(300.0f);
        ImGui::InputTextWithHint("##state_tree_path", "ai/<name>.statetree.json", state.path.data(), state.path.size());
        ImGui::SameLine();
        if (ImGui::Button("Open"))
        {
            open_state_tree(state.path.data());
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
            ImGui::SetTooltip("Open the tree of the node selected in the Hierarchy, and show its live state while the "
                              "game plays");
        }
        ImGui::TextDisabled("%s", document.path().empty() ? "(unsaved)" : document.path().c_str());
        if (!state.parses)
        {
            ImGui::TextColored(k_error_colour, "%s", state.diagnostic.message.c_str());
        }
        else if (!state.message.empty())
        {
            ImGui::TextDisabled("%s", state.message.c_str());
        }
    }

    void editor_layer::draw_state_tree_states()
    {
        state_tree_panel_state& state = m_state_tree;
        state_tree_document& document = state.document;
        ImGui::SeparatorText("States");
        const std::vector<state_path> paths = document.states();
        std::optional<state_path> remove;
        // Each state a row indented by its depth: a tree drawn flat, so a state's children stay reachable whatever
        // is open, coloured while on the live active path and red where the parser's error points.
        for (const state_path& path : paths)
        {
            const std::string name = document.state_name(path);
            ImGui::PushID(static_cast<int>(&path - paths.data()));
            ImGui::Indent(static_cast<float>(path.size()) * 14.0f);
            const bool active = state.live.has_value() &&
                                std::find(state.live->active_path.begin(), state.live->active_path.end(), name) !=
                                    state.live->active_path.end();
            const bool faulty = !state.parses && state.diagnostic.state == name;
            if (active)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, k_active_colour);
            }
            else if (faulty)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, k_error_colour);
            }
            const std::string label = name.empty() ? std::string{"(unnamed)"} : name;
            if (ImGui::Selectable(label.c_str(), document.selection() == path))
            {
                document.select(path);
            }
            if (active || faulty)
            {
                ImGui::PopStyleColor();
            }
            if (ImGui::BeginPopupContextItem())
            {
                if (ImGui::MenuItem("Add child state"))
                {
                    document.add_state(path, "state");
                    document.settle();
                }
                if (!path.empty())
                {
                    if (ImGui::MenuItem("Move up", nullptr, false, path.back() > 0))
                    {
                        document.move_state(path, path.back() - 1);
                        document.settle();
                    }
                    state_path parent = path;
                    parent.pop_back();
                    if (ImGui::MenuItem("Move down", nullptr, false, path.back() + 1 < document.child_count(parent)))
                    {
                        document.move_state(path, path.back() + 1);
                        document.settle();
                    }
                    if (ImGui::MenuItem("Delete"))
                    {
                        remove = path;
                    }
                }
                ImGui::EndPopup();
            }
            ImGui::Unindent(static_cast<float>(path.size()) * 14.0f);
            ImGui::PopID();
        }
        if (remove.has_value())
        {
            document.remove_state(*remove);
            document.settle();
        }
        if (ImGui::SmallButton("+ child"))
        {
            document.add_state(document.selection(), "state");
            document.settle();
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(document.selection().empty());
        if (ImGui::SmallButton("Delete"))
        {
            document.remove_state(document.selection());
            document.settle();
        }
        ImGui::EndDisabled();
    }

    void editor_layer::draw_state_tree_inspector()
    {
        state_tree_panel_state& state = m_state_tree;
        state_tree_document& document = state.document;
        const state_path path = document.selection();
        if (document.state(path) == nullptr)
        {
            return;
        }
        ImGui::SeparatorText("State");
        std::array<char, 128> name{};
        fill(name, document.state_name(path));
        if (ImGui::InputText("Name", name.data(), name.size(), ImGuiInputTextFlags_EnterReturnsTrue))
        {
            if (document.rename_state(path, name.data()))
            {
                document.settle();
            }
            else
            {
                state.message = "'" + std::string{name.data()} + "' is empty or another state's name";
            }
        }
        if (path.empty())
        {
            ImGui::TextDisabled("The root: entered whenever the tree runs");
        }
        else
        {
            draw_leaf_list(document, path, state_leaf_list::conditions);
        }
        draw_leaf_list(document, path, state_leaf_list::tasks);

        ImGui::SeparatorText("Transitions");
        const std::vector<std::string> names = document.state_names();
        const std::size_t count = document.transition_count(path);
        for (std::size_t index = 0; index < count; ++index)
        {
            const json* current = document.transition(path, index);
            if (current == nullptr)
            {
                break;
            }
            ImGui::PushID(static_cast<int>(index));
            const std::string label = describe_transition(*current) + "###transition";
            const bool open = ImGui::TreeNodeEx(label.c_str(), ImGuiTreeNodeFlags_SpanAvailWidth);
            ImGui::SameLine(ImGui::GetContentRegionAvail().x - 60.0f);
            bool removed = false;
            if (ImGui::SmallButton("^") && index > 0)
            {
                document.move_transition(path, index, index - 1);
                document.settle();
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("v") && index + 1 < count)
            {
                document.move_transition(path, index, index + 1);
                document.settle();
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("x"))
            {
                document.remove_transition(path, index);
                document.settle();
                removed = true;
            }
            if (open)
            {
                if (!removed)
                {
                    if (const json* still = document.transition(path, index))
                    {
                        json edited = *still;
                        if (edit_transition(edited, names))
                        {
                            document.set_transition(path, index, std::move(edited));
                        }
                    }
                }
                ImGui::TreePop();
            }
            ImGui::PopID();
            if (removed)
            {
                break;
            }
        }
        if (ImGui::SmallButton("+ transition"))
        {
            document.add_transition(path, make_transition(trigger::success, document.state_name({})));
            document.settle();
        }
    }

    void editor_layer::draw_state_tree_tree_settings()
    {
        state_tree_document& document = m_state_tree.document;
        draw_leaf_list(document, {}, state_leaf_list::evaluators);

        ImGui::SeparatorText("Blackboard defaults");
        std::optional<std::string> removed;
        if (ImGui::BeginTable("blackboard_defaults", 4, ImGuiTableFlags_SizingStretchProp))
        {
            for (const std::string& key : document.blackboard_keys())
            {
                const json* current = document.blackboard_value(key);
                if (current == nullptr)
                {
                    continue;
                }
                ImGui::PushID(key.c_str());
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                std::array<char, 128> typed{};
                fill(typed, key);
                ImGui::SetNextItemWidth(-1.0f);
                if (ImGui::InputText("##key", typed.data(), typed.size(), ImGuiInputTextFlags_EnterReturnsTrue) &&
                    document.rename_blackboard_key(key, typed.data()))
                {
                    document.settle();
                }
                ImGui::TableNextColumn();
                json value = *current;
                int kind = value_kind(value);
                ImGui::SetNextItemWidth(80.0f);
                if (ImGui::Combo("##kind", &kind, k_value_kinds.data(), static_cast<int>(k_value_kinds.size())) &&
                    kind != value_kind(value))
                {
                    document.set_blackboard_value(key, value_of_kind(kind));
                    document.settle();
                }
                ImGui::TableNextColumn();
                ImGui::SetNextItemWidth(-1.0f);
                if (edit_value("##value", value))
                {
                    document.set_blackboard_value(key, value);
                }
                ImGui::TableNextColumn();
                if (ImGui::SmallButton("x"))
                {
                    removed = key;
                }
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        if (removed.has_value())
        {
            document.remove_blackboard_key(*removed);
            document.settle();
        }
        if (ImGui::SmallButton("+ key"))
        {
            document.set_blackboard_value(unique_key(document.content().value("blackboard", json::object()), "key"),
                                          "");
            document.settle();
        }
    }

    void editor_layer::draw_state_tree_live()
    {
        state_tree_panel_state& state = m_state_tree;
        const runtime::node* followed = state.node.get();
        if (followed == nullptr)
        {
            return;
        }
        ImGui::SeparatorText("Live");
        ImGui::Text("Node: %.*s", static_cast<int>(followed->name().view().size()), followed->name().view().data());
        if (!state.live.has_value())
        {
            ImGui::TextDisabled(playing() ? "its tree is not running" : "shown while the game plays");
            return;
        }
        const state_tree_live& live = *state.live;
        ImGui::TextWrapped("Active: %s", live.active_path.empty() ? "none" : state.live_path.c_str());
        ImGui::Text("In state: %.2f s", live.state_seconds);
        ImGui::Text("Ticks: %llu, transitions: %llu",
                    static_cast<unsigned long long>(live.ticks),
                    static_cast<unsigned long long>(live.transitions));
        if (ImGui::BeginTable("live_blackboard", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg))
        {
            for (const blackboard_row& row : live.blackboard)
            {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(row.key.c_str());
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(row.text.c_str());
            }
            ImGui::EndTable();
        }
    }

    void editor_layer::rehearse_state_tree()
    {
        state_tree_panel_state& state = m_state_tree;
        if (state.rehearsal_frame < 0)
        {
            return;
        }
        ++state.rehearsal_frame;
        const std::optional<std::string> file =
            core::os::environment_variable("ALPHAENGINE_EDITOR_STATE_TREE_REHEARSAL");
        if (!file.has_value() || file->empty())
        {
            return;
        }
        state_tree_document& document = state.document;
        const auto fail = [&state](const std::string& message)
        {
            LOG_ERR("editor: the state tree rehearsal %s", message.c_str());
            state.rehearsal_frame = -1;
        };
        const auto next = [&state]
        {
            ++state.rehearsal_stage;
            state.rehearsal_stage_frame = state.rehearsal_frame;
        };
        constexpr int k_gap = 10;
        if (state.rehearsal_frame - state.rehearsal_stage_frame < k_gap && state.rehearsal_stage < 3)
        {
            return;
        }
        switch (state.rehearsal_stage)
        {
        case 0:
        {
            // A three-state tree authored from an empty one through the panel's edits, one step each: wait, a
            // delay into work; work, which sets the mode and on success goes to rest; rest, a delay back to wait.
            m_show.state_tree = true;
            state.follow = false;
            document.reset();
            std::vector<std::string> texts{document.text()};
            const auto step = [&]
            {
                document.settle();
                texts.push_back(document.text());
            };
            document.rename_state({}, "cycle");
            step();
            document.add_state({}, "wait");
            step();
            document.add_state({}, "work");
            step();
            document.add_state({}, "rest");
            step();
            document.set_blackboard_value("mode", "idle");
            step();
            json set_mode = make_leaf(state_leaf_kind::task, "set");
            set_mode["args"] = json{{"key", "mode"}, {"value", "work"}};
            document.add_leaf({1}, state_leaf_list::tasks, set_mode);
            step();
            json wait = make_transition(trigger::delay, "work");
            wait["seconds"] = 0.5;
            document.add_transition({0}, wait);
            step();
            document.add_transition({1}, make_transition(trigger::success, "rest"));
            step();
            json rest = make_transition(trigger::delay, "wait");
            rest["seconds"] = 0.5;
            document.add_transition({2}, rest);
            step();
            // Undo and redo restore each edit.
            for (std::size_t index = texts.size() - 1; index > 0; --index)
            {
                document.undo();
                if (document.text() != texts[index - 1])
                {
                    fail("did not restore the tree as it was before edit " + std::to_string(index) + " on undo");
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
            check_state_tree();
            if (!state.parses || document.states().size() != 4)
            {
                fail("authored a tree the engine does not read: " + state.diagnostic.message);
                return;
            }
            LOG_INF("editor: state tree rehearsal: authored %zu states in %zu edits, each undone and redone",
                    document.states().size() - 1,
                    texts.size() - 1);
            std::string error;
            if (!document.save_as(*file, error))
            {
                fail("could not save the tree: " + error);
                return;
            }
            if (runtime::ai::load_state_tree(*file, m_engine->asset_database.get(), &error) == nullptr)
            {
                fail("saved a tree the engine does not load: " + error);
                return;
            }
            LOG_INF("editor: state tree rehearsal: saved %s, which the engine loads", file->c_str());
            next();
            return;
        }
        case 1:
        {
            // A node of its own in the active scene, made as the Hierarchy makes one, given a state tree component
            // and then the tree, as the Inspector does (undoable edits); the scene's own nodes and their trees, which
            // its scripts may check, are left as they are.
            runtime::scene& scene = m_engine->scenes->active_scene();
            runtime::node* trash = m_edits.trash.get();
            if (trash == nullptr)
            {
                fail("has no trash to record the node's creation with");
                return;
            }
            commit_edits(true);
            runtime::node& owner = scene.create_node(core::string_id{k_rehearsal_node});
            m_edits.history.record(make_create_command(owner, *trash));
            owner.add_component(runtime::state_tree_component{});
            const property_target target = property_target::of_component(typeid(runtime::state_tree_component), "tree");
            const std::optional<runtime::field_value> before = read_property(owner, target);
            const runtime::field_value after{*file};
            if (!before.has_value() || !write_property(owner, target, after))
            {
                fail("could not give its node the tree");
                return;
            }
            note_property_edit(owner, target, *before, after);
            LOG_INF("editor: state tree rehearsal: gave a node of its own, '%s', the tree; Play", k_rehearsal_node);
            start_play();
            next();
            return;
        }
        case 2:
        {
            // The playing copy's node followed, as a selection in the Hierarchy does.
            if (!playing())
            {
                return;
            }
            const std::vector<runtime::node_handle> nodes = state_tree_nodes(*m_engine->scenes);
            const auto found = std::find_if(nodes.begin(),
                                            nodes.end(),
                                            [](const runtime::node_handle& handle)
                                            {
                                                const runtime::node* node = handle.get();
                                                return node != nullptr && node->name().view() == k_rehearsal_node;
                                            });
            if (found == nodes.end())
            {
                fail("found no copy of its node in the game");
                return;
            }
            m_selection = *found;
            state.follow = true;
            state.rehearsal_seen.clear();
            next();
            return;
        }
        case 3:
        {
            if (state.live.has_value() && !state.live->active_path.empty())
            {
                const std::string& leaf = state.live->active_path.back();
                if (state.rehearsal_seen.empty() || state.rehearsal_seen.back() != leaf)
                {
                    state.rehearsal_seen.push_back(leaf);
                }
            }
            const auto seen = [&state](const char* name) {
                return std::find(state.rehearsal_seen.begin(), state.rehearsal_seen.end(), name) !=
                       state.rehearsal_seen.end();
            };
            if (seen("wait") && seen("work") && seen("rest") && state.rehearsal_seen.size() >= 4)
            {
                std::string order;
                for (const std::string& name : state.rehearsal_seen)
                {
                    order += (order.empty() ? "" : ", ") + name;
                }
                LOG_INF("editor: state tree rehearsal: the panel showed the active state change: %s", order.c_str());
                stop_play();
                next();
                return;
            }
            if (state.rehearsal_frame - state.rehearsal_stage_frame > 600)
            {
                fail("did not see the active state change through wait, work and rest in the panel");
            }
            return;
        }
        default:
            return;
        }
    }
} // namespace editor

#endif // ALPHAENGINE_HAS_IMGUI
