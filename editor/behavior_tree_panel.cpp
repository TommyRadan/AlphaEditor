// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file behavior_tree_panel.cpp
 * @brief The Behaviour Tree panel: the selected node's behaviour tree as a
 *        tree view, each node coloured by its last status with the active
 *        path highlighted while the game runs, and its blackboard, edited
 *        while the game runs; or a tree asset opened from the Assets panel,
 *        its structure without an instance. The view it draws is built by
 *        behavior_tree_view.hpp.
 */

#ifdef ALPHAENGINE_HAS_IMGUI

#include <editor/editor_layer.hpp>

#include <array>
#include <cstddef>
#include <cstdio>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include <imgui.h>

#include <assets/asset_database.hpp>
#include <core/log.hpp>
#include <core/math/vec3.hpp>
#include <runtime/ai/behavior_tree.hpp>
#include <runtime/ai/blackboard.hpp>
#include <runtime/components/behavior_tree_component.hpp>
#include <runtime/engine.hpp>
#include <runtime/node.hpp>
#include <runtime/scene.hpp>
#include <runtime/scene_manager.hpp>

namespace editor
{
    namespace
    {
        // The kinds a new blackboard key may take, as the Add Key combo lists them.
        constexpr std::array<blackboard_kind, 4> k_new_key_kinds{
            blackboard_kind::boolean, blackboard_kind::number, blackboard_kind::string, blackboard_kind::vector};

        // The background of a row on the active path.
        constexpr ImU32 k_active_path_colour = IM_COL32(70, 105, 170, 110);

        // A node's colour by its last status; a status from an earlier tick than the last is dimmed, so what the
        // last tick reached stands out.
        ImVec4 status_colour(runtime::ai::status status, bool current)
        {
            ImVec4 colour{0.55f, 0.55f, 0.55f, 1.0f};
            switch (status)
            {
            case runtime::ai::status::idle:
                break;
            case runtime::ai::status::running:
                colour = ImVec4{1.0f, 0.78f, 0.25f, 1.0f};
                break;
            case runtime::ai::status::success:
                colour = ImVec4{0.4f, 0.86f, 0.4f, 1.0f};
                break;
            case runtime::ai::status::failure:
                colour = ImVec4{0.95f, 0.42f, 0.42f, 1.0f};
                break;
            }
            if (!current)
            {
                colour.w = 0.45f;
            }
            return colour;
        }

        runtime::behavior_tree_component* tree_component(runtime::node* node)
        {
            return node != nullptr ? node->get_component<runtime::behavior_tree_component>() : nullptr;
        }

        const char* name_of(const runtime::node& node)
        {
            return node.name().empty() ? "(unnamed)" : node.name().c_str();
        }

        // A string value's field, written back when the edit is committed (Enter or focus leaving it), as the
        // Inspector's text fields are.
        bool edit_string(std::string& text)
        {
            std::array<char, 256> buffer{};
            std::snprintf(buffer.data(), buffer.size(), "%s", text.c_str());
            ImGui::InputText("##value", buffer.data(), buffer.size());
            if (ImGui::IsItemDeactivatedAfterEdit())
            {
                text = buffer.data();
                return true;
            }
            return false;
        }

        // An editor for @p value, of an editable kind; true when the user changed it.
        bool edit_value(runtime::ai::blackboard_value& value)
        {
            if (bool* flag = std::get_if<bool>(&value))
            {
                return ImGui::Checkbox("##value", flag);
            }
            if (double* number = std::get_if<double>(&value))
            {
                return ImGui::DragScalar("##value", ImGuiDataType_Double, number, 0.05f);
            }
            if (std::string* text = std::get_if<std::string>(&value))
            {
                return edit_string(*text);
            }
            if (core::math::vec3* vector = std::get_if<core::math::vec3>(&value))
            {
                return ImGui::DragFloat3("##value", vector->data(), 0.05f);
            }
            return false;
        }
    } // namespace

    void editor_layer::open_behavior_tree_asset(const std::string& path)
    {
        behavior_tree_panel_state& state = m_behavior_tree;
        std::string error;
        if (std::optional<assets::behavior_tree> tree = read_behavior_tree(path, error))
        {
            state.asset_path = path;
            state.asset_view = make_view(*tree);
            state.message.clear();
        }
        else
        {
            state.message = error;
        }
        m_show.behavior_tree = true;
        state.focus = true;
    }

    void editor_layer::update_behavior_tree_view()
    {
        behavior_tree_panel_state& state = m_behavior_tree;
        runtime::node* node = m_selection.get();
        const runtime::behavior_tree_component* component = tree_component(node);
        state.node = node != nullptr ? node->handle() : runtime::node_handle{};
        state.has_view = component != nullptr && component->instance() != nullptr;
        if (!state.has_view)
        {
            return;
        }
        state.view = make_view(*component->instance());

        if (state.rehearsal_frame >= 0 && playing())
        {
            if (state.logged_node != state.node)
            {
                LOG_INF("editor: behaviour tree rehearsal: following '%s'", name_of(*node));
                state.logged_node = state.node;
                state.logged = behavior_tree_view{};
            }
            for (const std::string& line : describe_changes(state.logged, state.view))
            {
                LOG_INF("editor: behaviour tree rehearsal: %s: %s", name_of(*node), line.c_str());
            }
            state.logged = state.view;
        }
    }

    void editor_layer::rehearse_behavior_tree()
    {
        behavior_tree_panel_state& state = m_behavior_tree;
        if (state.rehearsal_frame < 0)
        {
            return;
        }
        ++state.rehearsal_frame;
        if (state.rehearsal_frame == 10)
        {
            // A tree file first, as the Assets panel opens one: its structure, without an instance.
            for (const assets::asset_record& record : m_context->asset_database().records())
            {
                if (record.importer == "behavior_tree")
                {
                    open_behavior_tree_asset(record.path);
                    LOG_INF("editor: behaviour tree rehearsal: opened %s: %zu nodes",
                            record.path.c_str(),
                            state.asset_view.rows.size());
                    break;
                }
            }
        }
        if (state.rehearsal_frame == 30)
        {
            LOG_INF("editor: behaviour tree rehearsal: Play");
            state.asset_path.clear();
            m_show.behavior_tree = true;
            state.focus = true;
            start_play();
        }
        if (state.rehearsal_frame > 30 && playing() && m_selection.get() == nullptr)
        {
            const std::vector<runtime::node_handle> nodes = behavior_tree_nodes(*m_engine->scenes);
            if (!nodes.empty())
            {
                m_selection = nodes.front();
            }
        }
    }

    void editor_layer::draw_behavior_tree_row(const behavior_tree_view& view, std::size_t index)
    {
        const behavior_tree_row& row = view.rows[index];
        ImGui::TableNextRow();
        if (row.on_active_path)
        {
            ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, k_active_path_colour);
        }
        ImGui::TableNextColumn();
        ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_OpenOnArrow |
                                   ImGuiTreeNodeFlags_OpenOnDoubleClick | ImGuiTreeNodeFlags_SpanFullWidth;
        if (row.children.empty())
        {
            flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
        }
        // Without an instance every node is idle, drawn as one the last tick reached so the structure reads
        // plainly.
        ImGui::PushStyleColor(ImGuiCol_Text, status_colour(row.status, row.reached || !view.live));
        // Named by the node's index, as two nodes may share a label; popped after TreePop, so the children nest
        // under the tree node's own id.
        ImGui::PushID(static_cast<int>(row.node));
        const bool open = ImGui::TreeNodeEx("node", flags, "%s", label_of(row).c_str());
        ImGui::PopStyleColor();
        if (!row.name.empty())
        {
            ImGui::SameLine();
            ImGui::TextDisabled("%s", row.type.c_str());
        }

        ImGui::TableNextColumn();
        if (!view.live)
        {
            ImGui::TextDisabled("-");
        }
        else if (row.last_tick == 0)
        {
            ImGui::TextDisabled("%s", runtime::ai::status_name(row.status).data());
        }
        else
        {
            ImGui::TextColored(
                status_colour(row.status, row.reached), "%s", runtime::ai::status_name(row.status).data());
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Last reached on tick %llu%s",
                                  static_cast<unsigned long long>(row.last_tick),
                                  row.reached ? ", the last one" : "");
            }
        }

        if (view.live && row.score >= 0.0f)
        {
            // The score its utility selector gave it, beside the status.
            ImGui::SameLine();
            ImGui::TextDisabled("%.2f", static_cast<double>(row.score));
        }

        ImGui::TableNextColumn();
        ImGui::TextUnformatted(row.detail.c_str());
        if (!row.utility.empty())
        {
            if (!row.detail.empty())
            {
                ImGui::SameLine();
            }
            ImGui::TextDisabled("%s", row.utility.c_str());
        }

        if (open && !row.children.empty())
        {
            for (const std::size_t child : row.children)
            {
                draw_behavior_tree_row(view, child);
            }
            ImGui::TreePop();
        }
        ImGui::PopID();
    }

    void editor_layer::draw_behavior_tree_rows(const behavior_tree_view& view)
    {
        if (view.rows.empty())
        {
            ImGui::TextDisabled("The tree is empty.");
            return;
        }
        constexpr ImGuiTableFlags flags =
            ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable;
        if (ImGui::BeginTable("##tree", 3, flags))
        {
            ImGui::TableSetupColumn("Node", ImGuiTableColumnFlags_WidthStretch, 2.0f);
            ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 4.5f);
            ImGui::TableSetupColumn("Detail", ImGuiTableColumnFlags_WidthStretch, 3.0f);
            ImGui::TableHeadersRow();
            draw_behavior_tree_row(view, 0);
            ImGui::EndTable();
        }
    }

    void editor_layer::draw_behavior_tree_blackboard(const behavior_tree_view& view, runtime::ai::blackboard* board)
    {
        behavior_tree_panel_state& state = m_behavior_tree;
        ImGui::SeparatorText("Blackboard");
        std::string erase;
        if (view.blackboard.empty())
        {
            ImGui::TextDisabled("No keys.");
        }
        else if (ImGui::BeginTable("##blackboard", board != nullptr ? 3 : 2, ImGuiTableFlags_RowBg))
        {
            ImGui::TableSetupColumn("Key", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 8.0f);
            ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);
            if (board != nullptr)
            {
                ImGui::TableSetupColumn("##erase", ImGuiTableColumnFlags_WidthFixed);
            }
            for (const blackboard_row& row : view.blackboard)
            {
                ImGui::PushID(row.key.c_str());
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(row.key.c_str());
                ImGui::TableNextColumn();
                if (board != nullptr && is_editable(row.kind))
                {
                    runtime::ai::blackboard_value value = row.value;
                    ImGui::SetNextItemWidth(-1.0f);
                    if (edit_value(value))
                    {
                        write_blackboard(*board, row.key, std::move(value));
                    }
                }
                else
                {
                    ImGui::TextUnformatted(row.text.c_str());
                }
                if (ImGui::IsItemHovered())
                {
                    ImGui::SetTooltip("%s", kind_name(row.kind));
                }
                if (board != nullptr)
                {
                    ImGui::TableNextColumn();
                    if (ImGui::SmallButton("x"))
                    {
                        erase = row.key;
                    }
                    if (ImGui::IsItemHovered())
                    {
                        ImGui::SetTooltip("Erase '%s'", row.key.c_str());
                    }
                }
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        if (board == nullptr)
        {
            ImGui::TextDisabled(view.live ? "Editable while the game runs." : "The values the tree starts with.");
            return;
        }
        if (!erase.empty())
        {
            board->erase(erase);
        }

        // A new key, holding its kind's default until it is edited.
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8.0f);
        ImGui::InputTextWithHint("##new key", "new key", state.new_key.data(), state.new_key.size());
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6.0f);
        if (ImGui::BeginCombo("##new kind", kind_name(k_new_key_kinds[static_cast<std::size_t>(state.new_kind)])))
        {
            for (std::size_t index = 0; index < k_new_key_kinds.size(); ++index)
            {
                if (ImGui::Selectable(kind_name(k_new_key_kinds[index]),
                                      index == static_cast<std::size_t>(state.new_kind)))
                {
                    state.new_kind = static_cast<int>(index);
                }
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Add key"))
        {
            const std::string key = state.new_key.data();
            if (add_blackboard_key(*board, key, k_new_key_kinds[static_cast<std::size_t>(state.new_kind)]))
            {
                state.new_key[0] = '\0';
                state.message.clear();
            }
            else
            {
                state.message = key.empty() ? "a new key needs a name" : "the blackboard holds '" + key + "' already";
            }
        }
    }

    void editor_layer::draw_behavior_tree_window()
    {
        if (!m_show.behavior_tree)
        {
            return;
        }
        // Read every frame the panel is open, docked behind another tab or not, so what it logs follows the tree.
        update_behavior_tree_view();
        behavior_tree_panel_state& state = m_behavior_tree;

        ImGui::SetNextWindowSize(ImVec2{680.0f, 600.0f}, ImGuiCond_FirstUseEver);
        if (state.focus)
        {
            ImGui::SetNextWindowFocus();
            state.focus = false;
        }
        if (!ImGui::Begin("Behaviour Tree###Behaviour Tree", &m_show.behavior_tree))
        {
            ImGui::End();
            return;
        }

        if (!state.asset_path.empty())
        {
            ImGui::Text("Asset %s", state.asset_path.c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton("Follow the selection"))
            {
                state.asset_path.clear();
                state.asset_view = behavior_tree_view{};
            }
            ImGui::TextDisabled("No running instance: the tree as its file describes it.");
            if (!state.asset_path.empty())
            {
                draw_behavior_tree_rows(state.asset_view);
                draw_behavior_tree_blackboard(state.asset_view, nullptr);
            }
        }
        else if (runtime::node* node = state.node.get(); !state.has_view || tree_component(node) == nullptr)
        {
            ImGui::TextWrapped(
                "Select a node with a behaviour tree, or open a .btree.json file from the Assets panel.");
            const std::vector<runtime::node_handle> nodes = behavior_tree_nodes(*m_engine->scenes);
            if (!nodes.empty())
            {
                ImGui::SeparatorText("Nodes with a behaviour tree");
            }
            for (const runtime::node_handle& handle : nodes)
            {
                const runtime::node* each = handle.get();
                if (each == nullptr)
                {
                    continue;
                }
                ImGui::PushID(each);
                const core::string_id scene =
                    each->scene() != nullptr ? m_engine->scenes->name_of(*each->scene()) : core::string_id{};
                if (ImGui::Selectable(name_of(*each)))
                {
                    m_selection = handle;
                }
                ImGui::SameLine();
                ImGui::TextDisabled("%s", scene.c_str());
                ImGui::PopID();
            }
        }
        else
        {
            runtime::behavior_tree_component* component = tree_component(node);
            const behavior_tree_view& view = state.view;
            const bool runs = m_context->get_play_mode() != runtime::play_mode::edit;
            ImGui::TextUnformatted(name_of(*node));
            ImGui::SameLine();
            ImGui::TextDisabled(
                "%s", component->reference().empty() ? "a tree made in code" : component->reference().c_str());
            if (!component->enabled())
            {
                ImGui::SameLine();
                ImGui::TextDisabled("(disabled)");
            }
            if (runs)
            {
                ImGui::Text("Tick %llu, %.1f s, root %s",
                            static_cast<unsigned long long>(view.ticks),
                            view.elapsed_seconds,
                            runtime::ai::status_name(view.root_status).data());
            }
            else
            {
                ImGui::TextDisabled("Edit mode: the tree runs once the game plays.");
            }
            draw_behavior_tree_rows(view);
            draw_behavior_tree_blackboard(view, runs ? component->board() : nullptr);
        }
        if (!state.message.empty())
        {
            ImGui::TextWrapped("%s", state.message.c_str());
        }
        ImGui::End();
    }
} // namespace editor

#endif // ALPHAENGINE_HAS_IMGUI
