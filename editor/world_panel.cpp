// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file world_panel.cpp
 * @brief The World panel: a streamed world from above (@c editor::world_map),
 *        its cells coloured by the state the world's streamer gives them,
 *        the streaming sources of the scenes' nodes with their reach, and
 *        the camera, with its reach when the world shown is streaming
 *        around it; panned with a drag and zoomed with the wheel. A source
 *        with no node (@c runtime::world_streamer::add_source) is not
 *        drawn: the streamer does not list them. Above the map, the world's
 *        data layers (@c editor::world_layers), edited in the standalone
 *        editor while nothing plays.
 */

#ifdef ALPHAENGINE_HAS_IMGUI

#include <editor/editor_layer.hpp>

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <imgui.h>

#include <assets/asset_database.hpp>
#include <assets/world_layout.hpp>
#include <core/os/os.hpp>
#include <editor/data_layers.hpp>
#include <editor/world_map.hpp>
#include <runtime/components/streaming_source_component.hpp>
#include <runtime/components/world_object_component.hpp>
#include <runtime/engine.hpp>
#include <runtime/scene.hpp>
#include <runtime/scene_manager.hpp>
#include <runtime/world_streaming.hpp>

namespace editor
{
    namespace
    {
        // The fill of a cell in @p state, the outline of a cell drawn by its HLOD.
        ImU32 cell_colour(map_cell_state state)
        {
            switch (state)
            {
            case map_cell_state::pending:
                return IM_COL32(220, 180, 60, 150);
            case map_cell_state::loaded:
                return IM_COL32(70, 120, 200, 150);
            case map_cell_state::activated:
                return IM_COL32(70, 190, 100, 170);
            case map_cell_state::failed:
                return IM_COL32(210, 60, 60, 170);
            case map_cell_state::unloaded:
                break;
            }
            return IM_COL32(90, 90, 90, 60);
        }

        constexpr ImU32 hlod_colour = IM_COL32(200, 120, 220, 255);
        constexpr ImU32 outline_colour = IM_COL32(200, 200, 200, 110);
        constexpr ImU32 selection_colour = IM_COL32(255, 255, 255, 255);
        constexpr ImU32 source_colour = IM_COL32(255, 210, 90, 220);
        constexpr ImU32 camera_colour = IM_COL32(120, 220, 255, 255);

        ImVec2 to_im(map_point point, ImVec2 origin)
        {
            return ImVec2{origin.x + static_cast<float>(point.x), origin.y + static_cast<float>(point.y)};
        }

        // The world files of the content, by path, in order; empty without a database.
        std::vector<std::string> world_files(const assets::asset_database* database)
        {
            std::vector<std::string> worlds;
            if (database != nullptr)
            {
                for (const assets::asset_record& record : database->records())
                {
                    if (record.importer == "world")
                    {
                        worlds.push_back(record.path);
                    }
                }
                std::sort(worlds.begin(), worlds.end());
            }
            return worlds;
        }

        constexpr ImVec4 warning_colour{1.0f, 0.55f, 0.4f, 1.0f};
        constexpr const char* k_removal_popup = "Remove data layer";

        // Says @p message in the colour of a warning; nothing for an empty one.
        void warn(const std::string& message)
        {
            if (!message.empty())
            {
                ImGui::PushStyleColor(ImGuiCol_Text, warning_colour);
                ImGui::TextWrapped("%s", message.c_str());
                ImGui::PopStyleColor();
            }
        }

        // The state a layer starts in, as the table names it.
        const char* state_label(assets::data_layer_state state)
        {
            switch (state)
            {
            case assets::data_layer_state::unloaded:
                return "unloaded";
            case assets::data_layer_state::loaded:
                return "loaded";
            case assets::data_layer_state::activated:
                break;
            }
            return "activated";
        }

        const char* state_tip(assets::data_layer_state state)
        {
            switch (state)
            {
            case assets::data_layer_state::unloaded:
                return "Its objects are out until the game loads the layer";
            case assets::data_layer_state::loaded:
                return "Its objects load with their cells, disabled until the game activates the layer";
            case assets::data_layer_state::activated:
                break;
            }
            return "Its objects load and run with their cells";
        }

        // A table of data layers at the cursor, @p rows of them, which scrolls past eight.
        bool begin_layer_table(int columns, std::size_t rows)
        {
            const bool scrolls = rows > 8;
            const float row = ImGui::GetFrameHeight() + 2.0f * ImGui::GetStyle().CellPadding.y;
            const ImVec2 size{0.0f, scrolls ? 9.0f * row : 0.0f};
            const ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
                                          ImGuiTableFlags_SizingFixedFit | (scrolls ? ImGuiTableFlags_ScrollY : 0);
            return ImGui::BeginTable("##data_layers", columns, flags, size);
        }

        // The data layers @p listed, as they are.
        void show_layers(const std::vector<assets::world_data_layer>& listed)
        {
            if (listed.empty() || !ImGui::CollapsingHeader("Data layers", ImGuiTreeNodeFlags_DefaultOpen) ||
                !begin_layer_table(3, listed.size()))
            {
                return;
            }
            ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("Initially");
            ImGui::TableSetupColumn("Editing");
            ImGui::TableHeadersRow();
            for (const assets::world_data_layer& layer : listed)
            {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(layer.name.c_str());
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(state_label(layer.initial_state));
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(layer.editor_only ? "yes" : "no");
            }
            ImGui::EndTable();
        }
    } // namespace

    runtime::scene* editor_layer::objects_scene_of(const world_layers& layers) const
    {
        if (m_engine->asset_database == nullptr)
        {
            return nullptr;
        }
        return open_objects_scene(
            *m_engine->scenes, m_scene_view.scene, m_engine->asset_database->root(), layers.objects());
    }

    void editor_layer::update_hidden_nodes()
    {
        std::vector<runtime::node*> hidden;
        // Play shows what the game does, and a bake lights the scene as it is saved.
        if (!playing() && m_lighting.job == nullptr)
        {
            for (const auto& [path, layers] : m_world.layers)
            {
                const runtime::scene* objects = layers->any_hidden() ? objects_scene_of(*layers) : nullptr;
                if (objects != nullptr)
                {
                    const std::vector<runtime::node*> found = objects_to_hide(*objects, *layers);
                    hidden.insert(hidden.end(), found.begin(), found.end());
                }
            }
            // One in a hidden layer too is hidden until both let it go.
            const std::vector<runtime::node*> stood_in_for = m_hlod.preview.objects_to_hide();
            hidden.insert(hidden.end(), stood_in_for.begin(), stood_in_for.end());
            // A node the sequence preview poses has the flag the sequence gives it.
            std::erase_if(hidden,
                          [this](const runtime::node* node)
                          {
                              return std::any_of(m_sequencer.saved.begin(),
                                                 m_sequencer.saved.end(),
                                                 [node](const sequencer_state::saved_pose& posed)
                                                 { return posed.node == node->handle(); });
                          });
        }
        if (!hidden.empty() || !m_hidden_nodes.empty())
        {
            m_hidden_nodes.hide(hidden);
        }
    }

    void editor_layer::draw_world_layers(const assets::world_layout* streamed)
    {
        world_panel_state& state = m_world;
        const assets::asset_database* database = m_engine->asset_database.get();
        // The engine's own worlds, and any world seen from the overlay of a running game, are for looking at.
        const bool editable = m_mode == editor_mode::standalone && database != nullptr && !state.path.empty() &&
                              !state.path.starts_with("engine:");
        if (!editable)
        {
            const std::optional<assets::world_layout>& held = state.file.layout();
            const assets::world_layout* shown = state.path.empty() ? streamed : held.has_value() ? &*held : nullptr;
            if (shown != nullptr)
            {
                show_layers(shown->data_layers);
            }
            return;
        }

        // Held through the frame: opening the objects scene forgets the layers of the scenes it closes.
        std::shared_ptr<world_layers>& held = state.layers[state.path];
        if (held == nullptr)
        {
            held = std::make_shared<world_layers>(state.path);
        }
        const std::shared_ptr<world_layers> layers = held;
        layers->refresh();
        const std::string header = "Data layers (" + std::to_string(layers->layers().size()) + ")" +
                                   (layers->modified() ? " *" : "") + "###data_layers";
        if (!ImGui::CollapsingHeader(header.c_str(), ImGuiTreeNodeFlags_DefaultOpen))
        {
            return;
        }
        if (!layers->problem().empty())
        {
            ImGui::TextWrapped("%s", layers->problem().c_str());
        }

        runtime::scene* objects = objects_scene_of(*layers);
        ImGui::PushID("data_layers");
        ImGui::BeginDisabled(playing() || !layers->problem().empty());
        std::unique_ptr<command> edit = draw_layer_table(layers, objects);
        if (std::unique_ptr<command> noted = draw_layer_notes(layers, objects); noted != nullptr)
        {
            edit = std::move(noted);
        }
        if (std::unique_ptr<command> removed = draw_layer_removal(layers, objects); removed != nullptr)
        {
            edit = std::move(removed);
        }
        ImGui::EndDisabled();
        if (edit != nullptr)
        {
            state.layers_message.clear();
            execute(std::move(edit));
        }
        warn(state.layers_message);
        warn(layers->notice());
        // The objects are edited in their own scene, which the world only names.
        if (!layers->objects().empty() && objects_scene_of(*layers) == nullptr)
        {
            ImGui::TextWrapped("Layers are shown, hidden and filled in the scene of the world's objects.");
            ImGui::BeginDisabled(playing());
            if (ImGui::SmallButton(("Open " + layers->objects()).c_str()))
            {
                request(document_state::pending_action::open_scene,
                        core::os::path_to_utf8(database->root() / core::os::utf8_path(layers->objects())));
            }
            ImGui::EndDisabled();
        }
        else if (layers->objects().empty() && !layers->layers().empty())
        {
            ImGui::TextWrapped(
                "The world is written cell by cell: the objects of a layer are the scenes its cells name "
                "for it, so they are neither shown, hidden nor counted here.");
        }
        ImGui::PopID();
    }

    std::unique_ptr<command> editor_layer::draw_layer_table(const std::shared_ptr<world_layers>& layers,
                                                            runtime::scene* objects)
    {
        world_panel_state& state = m_world;
        std::unique_ptr<command> edit;
        if (layers->layers().empty() || !begin_layer_table(7, layers->layers().size()))
        {
            return edit;
        }
        const std::map<std::string, std::size_t> counts =
            objects != nullptr ? count_layer_objects(*objects) : std::map<std::string, std::size_t>{};
        // The object the selection is of, when it is one of this world's.
        runtime::node* selected = m_selection.get();
        runtime::node* object = selected != nullptr && selected->scene() == objects ? object_of(*selected) : nullptr;
        const std::string refused = object != nullptr ? membership_problem(*object) : std::string{};
        const auto* placed = object != nullptr ? object->get_component<runtime::world_object_component>() : nullptr;

        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Show");
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Initially", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 7.0f);
        ImGui::TableSetupColumn("Editing");
        ImGui::TableSetupColumn("Objects");
        ImGui::TableSetupColumn("Selected");
        ImGui::TableSetupColumn("");
        ImGui::TableHeadersRow();
        for (const layer_entry& each : layers->layers())
        {
            const assets::world_data_layer& layer = each.layer;
            ImGui::PushID(static_cast<int>(each.id));
            ImGui::TableNextRow();

            ImGui::TableNextColumn();
            bool shown = !each.hidden;
            ImGui::BeginDisabled(objects == nullptr);
            if (ImGui::Checkbox("##shown", &shown))
            {
                layers->set_hidden(each.id, !shown);
            }
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Shows the layer's objects in the viewport. It is for you alone: a hidden object is\n"
                                  "saved, played and streamed as ever.");
            }

            ImGui::TableNextColumn();
            std::array<char, 128> name{};
            std::snprintf(name.data(), name.size(), "%s", layer.name.c_str());
            ImGui::SetNextItemWidth(-FLT_MIN);
            ImGui::InputText("##name", name.data(), name.size());
            if (ImGui::IsItemDeactivatedAfterEdit() && layer.name != name.data())
            {
                state.layers_message = layers->name_problem(name.data(), each.id);
                if (state.layers_message.empty())
                {
                    state.layers_message =
                        closed_scene_problem(*layers, each.id, objects, m_engine->asset_database->root());
                }
                if (state.layers_message.empty())
                {
                    edit = make_rename_layer_command(layers, each.id, name.data(), objects);
                }
            }
            if (ImGui::IsItemHovered() && !ImGui::IsItemActive())
            {
                ImGui::SetTooltip(
                    "A new name follows into the world's objects and cells, but not into the scripts that\n"
                    "load or activate the layer by its name");
            }

            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::BeginCombo("##initial_state", state_label(layer.initial_state)))
            {
                for (const assets::data_layer_state choice : {assets::data_layer_state::unloaded,
                                                              assets::data_layer_state::loaded,
                                                              assets::data_layer_state::activated})
                {
                    if (ImGui::Selectable(state_label(choice), choice == layer.initial_state) &&
                        choice != layer.initial_state)
                    {
                        edit = make_layer_state_command(layers, each.id, choice);
                    }
                    if (ImGui::IsItemHovered())
                    {
                        ImGui::SetTooltip("%s", state_tip(choice));
                    }
                }
                ImGui::EndCombo();
            }

            ImGui::TableNextColumn();
            bool editor_only = layer.editor_only;
            if (ImGui::Checkbox("##editor_only", &editor_only))
            {
                edit = make_layer_editor_only_command(layers, each.id, editor_only);
            }
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("For editing alone (a blockout, notes): the cook leaves its objects out");
            }

            ImGui::TableNextColumn();
            const auto count = counts.find(layer.name);
            if (objects != nullptr)
            {
                ImGui::Text("%zu", count != counts.end() ? count->second : std::size_t{0});
            }
            else
            {
                ImGui::TextDisabled("-");
            }

            ImGui::TableNextColumn();
            bool in = placed != nullptr && lists_layer(placed->data_layers, layer.name);
            // One that is in a layer it should not be can still be taken out.
            ImGui::BeginDisabled(object == nullptr || (!refused.empty() && !in));
            if (ImGui::Checkbox("##selection", &in) && object != nullptr)
            {
                edit = make_layer_membership_command(*object, layer.name, in);
            }
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            {
                ImGui::SetTooltip("%s",
                                  object == nullptr  ? "Select an object of the world to put it in the layer"
                                  : !refused.empty() ? refused.c_str()
                                                     : "Whether the selected object is in the layer. One of several\n"
                                                       "layers is in the game only while all of them are.");
            }

            ImGui::TableNextColumn();
            if (ImGui::SmallButton("Remove"))
            {
                state.layers_message = layers->removal_problem(each.id);
                if (state.layers_message.empty())
                {
                    state.layers_message =
                        closed_scene_problem(*layers, each.id, objects, m_engine->asset_database->root());
                }
                if (state.layers_message.empty() && count != counts.end())
                {
                    state.removing = each.id;
                }
                else if (state.layers_message.empty())
                {
                    edit = make_remove_layer_command(layers, each.id, objects);
                }
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
        return edit;
    }

    std::unique_ptr<command> editor_layer::draw_layer_notes(const std::shared_ptr<world_layers>& layers,
                                                            runtime::scene* objects)
    {
        world_panel_state& state = m_world;
        std::unique_ptr<command> edit;
        // Objects in a layer the world has not keep it from being partitioned: nothing of them may go unseen.
        if (objects != nullptr)
        {
            for (const auto& [name, count] : count_layer_objects(*objects))
            {
                if (layers->find(name) != nullptr)
                {
                    continue;
                }
                ImGui::PushID(name.c_str());
                ImGui::AlignTextToFramePadding();
                ImGui::TextColored(warning_colour,
                                   "%zu %s in '%s', which the world has not:",
                                   count,
                                   count == 1 ? "object is" : "objects are",
                                   name.c_str());
                ImGui::SameLine();
                if (ImGui::SmallButton("Add the layer"))
                {
                    state.layers_message = layers->name_problem(name);
                    if (state.layers_message.empty())
                    {
                        edit = make_add_layer_command(layers, assets::world_data_layer{.name = name});
                    }
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("Take them out"))
                {
                    edit = make_clear_layer_command(*objects, name);
                }
                if (ImGui::IsItemHovered())
                {
                    ImGui::SetTooltip("The world cannot be partitioned while they are in it");
                }
                ImGui::PopID();
            }
        }

        ImGui::SetNextItemWidth(200.0f);
        const bool entered = ImGui::InputTextWithHint("##new_layer",
                                                      "name of a new layer",
                                                      state.new_layer.data(),
                                                      state.new_layer.size(),
                                                      ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SameLine();
        ImGui::BeginDisabled(state.new_layer[0] == '\0');
        const bool pressed = ImGui::Button("Add layer");
        ImGui::EndDisabled();
        if ((entered || pressed) && state.new_layer[0] != '\0')
        {
            state.layers_message = layers->name_problem(state.new_layer.data());
            if (state.layers_message.empty())
            {
                edit = make_add_layer_command(layers, assets::world_data_layer{.name = state.new_layer.data()});
                state.new_layer[0] = '\0';
            }
        }
        return edit;
    }

    std::unique_ptr<command> editor_layer::draw_layer_removal(const std::shared_ptr<world_layers>& layers,
                                                              runtime::scene* objects)
    {
        world_panel_state& state = m_world;
        std::unique_ptr<command> edit;
        if (state.removing != 0 && !ImGui::IsPopupOpen(k_removal_popup))
        {
            ImGui::OpenPopup(k_removal_popup);
        }
        if (!ImGui::BeginPopupModal(k_removal_popup, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
        {
            return edit;
        }
        const layer_entry* entry = layers->find(state.removing);
        if (entry != nullptr && objects != nullptr)
        {
            const std::map<std::string, std::size_t> counts = count_layer_objects(*objects);
            const auto count = counts.find(entry->layer.name);
            ImGui::Text("Objects in '%s': %zu. They stay in the world, out of the layer.",
                        entry->layer.name.c_str(),
                        count != counts.end() ? count->second : std::size_t{0});
            ImGui::TextUnformatted(entry->layer.editor_only
                                       ? "Those in no other layer are in the game from then on: the cook leaves out "
                                         "only what is for editing alone."
                                       : "Those in no other layer are in whenever their cell is.");
            if (ImGui::Button("Remove"))
            {
                edit = make_remove_layer_command(layers, entry->id, objects);
            }
            ImGui::SameLine();
        }
        if (ImGui::Button("Cancel") || edit != nullptr || entry == nullptr)
        {
            state.removing = 0;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
        return edit;
    }

    void editor_layer::draw_world_window()
    {
        if (!m_show.world)
        {
            return;
        }
        ImGui::SetNextWindowSize(ImVec2{600.0f, 560.0f}, ImGuiCond_FirstUseEver);
        if (!ImGui::Begin("World", &m_show.world))
        {
            ImGui::End();
            return;
        }
        world_panel_state& state = m_world;
        for (const std::string& problem : state.save_problems)
        {
            warn(problem);
        }
        const runtime::world_streamer* streamer = m_engine->world.get();
        const assets::world_layout* streamed =
            streamer != nullptr && streamer->has_world() ? streamer->layout() : nullptr;

        // The world shown: the one the streamer streams, or a world file of the content. Until a world is chosen, a
        // world file stands in while none is streaming, as in edit mode, and gives way to the world streaming once one
        // is.
        const assets::asset_database* database = m_engine->asset_database.get();
        if (!state.chosen && streamed == nullptr && state.path.empty())
        {
            const std::vector<std::string> worlds = world_files(database);
            if (!worlds.empty())
            {
                state.path = worlds.front();
            }
        }
        else if (!state.chosen && streamed != nullptr && !state.path.empty())
        {
            state.path.clear();
            state.file = world_file{};
        }
        const std::string streamed_label = "(the world streaming)";
        const std::string& shown = state.path.empty() ? streamed_label : state.path;
        if (ImGui::BeginCombo("World", shown.c_str()))
        {
            if (ImGui::Selectable(streamed_label.c_str(), state.path.empty()))
            {
                state.path.clear();
                state.file = world_file{};
                state.chosen = true;
            }
            for (const std::string& path : world_files(database))
            {
                if (ImGui::Selectable(path.c_str(), state.path == path))
                {
                    if (path != m_hlod.preview.world())
                    {
                        m_hlod.preview.turn_off();
                    }
                    state.path = path;
                    state.file = world_file{};
                    state.chosen = true;
                }
            }
            ImGui::EndCombo();
        }

        // The map, made again when the world shown changes, and whether that world is the one streaming, so its cells'
        // states are the map's.
        bool live = streamed != nullptr && state.map.same_cells(*streamed);
        if (state.path.empty())
        {
            if (streamed == nullptr)
            {
                state.map = world_map{};
                state.message = "No world is streaming. Choose a world file above.";
            }
            else if (!live || state.map.empty())
            {
                state.map = world_map{*streamed};
                live = true;
                state.fit = true;
                state.message.clear();
                state.selected.reset();
                state.grid.reset();
            }
        }
        else if (const bool held = state.file.layout().has_value(); state.file.refresh(state.path))
        {
            // The file held already and read again, partitioned anew by a save say, keeps the view and the selected
            // cell.
            const std::string selected =
                held && state.selected ? state.map.cells()[*state.selected].name : std::string{};
            state.map = state.file.layout() ? world_map{*state.file.layout()} : world_map{};
            state.message = state.file.problem();
            state.selected = state.map.find_cell(selected);
            state.fit = state.fit || !held;
            live = streamed != nullptr && state.map.same_cells(*streamed);
        }
        if (live)
        {
            state.map.set_states(streamer->cells());
        }
        else
        {
            state.map.clear_states();
        }
        if (state.grid.has_value() && *state.grid >= state.map.grids().size())
        {
            state.grid.reset();
        }

        if (!state.message.empty())
        {
            ImGui::TextWrapped("%s", state.message.c_str());
        }
        draw_world_layers(streamed);
        if (state.map.empty())
        {
            ImGui::End();
            return;
        }

        const char* grid_label = state.grid ? state.map.grids()[*state.grid].name.c_str() : "all grids";
        ImGui::SetNextItemWidth(160.0f);
        if (ImGui::BeginCombo("Grid", grid_label))
        {
            if (ImGui::Selectable("all grids", !state.grid.has_value()))
            {
                state.grid.reset();
            }
            for (std::size_t i = 0; i < state.map.grids().size(); ++i)
            {
                if (ImGui::Selectable(state.map.grids()[i].name.c_str(), state.grid == i))
                {
                    state.grid = i;
                }
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        if (ImGui::Button("Fit"))
        {
            state.fit = true;
        }
        ImGui::SameLine();
        ImGui::TextDisabled("%zu cells", state.map.cells().size());
        draw_hlod_preview();

        // The canvas: the rest of the window but a line for the cell under the pointer or selected.
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const ImVec2 available = ImGui::GetContentRegionAvail();
        const ImVec2 size{std::max(available.x, 64.0f),
                          std::max(available.y - ImGui::GetTextLineHeightWithSpacing(), 64.0f)};
        const double width = size.x;
        const double height = size.y;
        if (state.fit)
        {
            state.view = fit_view(state.map, width, height);
            state.fit = false;
        }
        ImGui::InvisibleButton(
            "world_map_canvas", size, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
        const bool hovered = ImGui::IsItemHovered();
        const ImGuiIO& io = ImGui::GetIO();
        const map_point pointer{io.MousePos.x - origin.x, io.MousePos.y - origin.y};
        if (hovered && io.MouseWheel != 0.0f)
        {
            state.view.zoom_about(pointer, std::pow(1.2, static_cast<double>(io.MouseWheel)), width, height);
        }
        if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Right))
        {
            state.view.centre.x -= io.MouseDelta.x / state.view.scale;
            state.view.centre.y += io.MouseDelta.y / state.view.scale;
        }
        const map_point under = state.view.to_map(pointer, width, height);
        const std::optional<std::size_t> hovered_cell =
            hovered ? state.map.pick(under, state.grid) : std::optional<std::size_t>{};
        if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            state.selected = hovered_cell;
        }

        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->PushClipRect(origin, ImVec2{origin.x + size.x, origin.y + size.y}, true);
        draw->AddRectFilled(origin, ImVec2{origin.x + size.x, origin.y + size.y}, IM_COL32(25, 25, 28, 255));

        // The canvas's +Y is down, the map's up: a cell's top-left is its min X and max Y.
        const auto corners = [&](const map_cell& cell)
        {
            return std::pair{to_im(state.view.to_canvas({cell.min.x, cell.max.y}, width, height), origin),
                             to_im(state.view.to_canvas({cell.max.x, cell.min.y}, width, height), origin)};
        };
        // The coarsest first, so the finer cells are drawn over them and the cell a click picks is on top.
        const auto each_shown = [&](const auto& visit)
        {
            const std::vector<std::size_t>& finest_first = state.map.finest_first();
            for (auto index = finest_first.rbegin(); index != finest_first.rend(); ++index)
            {
                const map_cell& cell = state.map.cells()[*index];
                if (!state.grid.has_value() || cell.grid == *state.grid)
                {
                    visit(*index, cell);
                }
            }
        };
        each_shown(
            [&](std::size_t, const map_cell& cell)
            {
                const auto [a, b] = corners(cell);
                draw->AddRectFilled(a, b, cell_colour(cell.state));
            });
        // Whether @p cell is drawn by its HLOD, by the streamer or as the preview.
        const auto drawn_by_hlod = [&](const map_cell& cell)
        {
            const hlod_preview& preview = m_hlod.preview;
            return cell.hlod_shown || (!playing() && preview.state() == hlod_preview::stage::shown &&
                                       preview.world() == state.path && preview.cell() == cell.name);
        };
        // The outlines over every fill, so a finer cell hides none, then the selection's and the pointer's over those.
        each_shown(
            [&](std::size_t, const map_cell& cell)
            {
                const auto [a, b] = corners(cell);
                const bool hlod = drawn_by_hlod(cell);
                draw->AddRect(a, b, hlod ? hlod_colour : outline_colour, 0.0f, 0, hlod ? 2.0f : 1.0f);
            });
        for (const std::optional<std::size_t>& marked : {state.selected, hovered_cell})
        {
            if (marked && (!state.grid.has_value() || state.map.cells()[*marked].grid == *state.grid))
            {
                const auto [a, b] = corners(state.map.cells()[*marked]);
                draw->AddRect(a, b, selection_colour, 0.0f, 0, 2.0f);
            }
        }

        // How far around a source cells load and are activated on the grid shown.
        const auto draw_reach = [&](const map_source& source, ImU32 colour)
        {
            const std::size_t grid = state.grid.value_or(0);
            const ImVec2 at = to_im(state.view.to_canvas(source.position, width, height), origin);
            draw->AddCircle(
                at, static_cast<float>(state.map.loading_reach(source, grid) * state.view.scale), colour, 64, 1.5f);
            draw->AddCircle(
                at, static_cast<float>(state.map.activation_reach(source, grid) * state.view.scale), colour, 64, 1.0f);
        };

        // The streaming sources of the nodes, the active ones of every loaded scene, as the streamer gathers them.
        runtime::scene_manager& scenes = *m_engine->scenes;
        for (std::size_t i = 0; i < scenes.scene_count(); ++i)
        {
            scenes.scene_at(i).each_visited<runtime::streaming_source_component>(
                [&](runtime::node& owner, runtime::streaming_source_component& source)
                {
                    const core::math::dvec3 position = owner.world_position();
                    const map_source shown{.name = std::string{owner.name().c_str()},
                                           .position = {position.x, position.y},
                                           .radius = source.radius,
                                           .activation_radius = source.activation_radius};
                    draw_reach(shown, source_colour);
                    draw->AddCircleFilled(
                        to_im(state.view.to_canvas(shown.position, width, height), origin), 4.0f, source_colour);
                });
        }

        // The camera the scene is seen through, the editor's own, else the game's, with its reach when the world shown
        // is streaming around it.
        const runtime::node* camera = m_scene_view.camera.get();
        if (camera == nullptr || playing())
        {
            camera = find_active_camera(*m_engine).owner;
        }
        if (camera != nullptr)
        {
            const core::math::dvec3 position = camera->world_position();
            if (live)
            {
                if (const std::optional<map_source> source =
                        camera_source(streamed->streaming, {position.x, position.y}))
                {
                    draw_reach(*source, camera_colour);
                }
            }
            const ImVec2 at = to_im(state.view.to_canvas({position.x, position.y}, width, height), origin);
            draw->AddTriangleFilled(ImVec2{at.x, at.y - 7.0f},
                                    ImVec2{at.x - 5.0f, at.y + 5.0f},
                                    ImVec2{at.x + 5.0f, at.y + 5.0f},
                                    camera_colour);
        }
        draw->PopClipRect();

        // The cell under the pointer, else the one selected.
        const std::optional<std::size_t> described = hovered_cell ? hovered_cell : state.selected;
        if (described.has_value() && *described < state.map.cells().size())
        {
            const map_cell& cell = state.map.cells()[*described];
            ImGui::Text("%s  (%s)  %s%s",
                        cell.name.c_str(),
                        state.map.grids()[cell.grid].name.c_str(),
                        to_string(cell.state),
                        drawn_by_hlod(cell) ? ", HLOD shown" : "");
        }
        else
        {
            ImGui::TextDisabled("(%.1f, %.1f)  right-drag pans, the wheel zooms", under.x, under.y);
        }
        ImGui::End();
    }
} // namespace editor

#endif
