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
 *        drawn: the streamer does not list them.
 */

#ifdef ALPHAENGINE_HAS_IMGUI

#include <editor/editor_layer.hpp>

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <imgui.h>

#include <assets/asset_database.hpp>
#include <assets/world_layout.hpp>
#include <editor/world_map.hpp>
#include <runtime/components/streaming_source_component.hpp>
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
    } // namespace

    void editor_layer::draw_world_window()
    {
        if (!m_show.world)
        {
            return;
        }
        ImGui::SetNextWindowSize(ImVec2{520.0f, 480.0f}, ImGuiCond_FirstUseEver);
        if (!ImGui::Begin("World", &m_show.world))
        {
            ImGui::End();
            return;
        }
        world_panel_state& state = m_world;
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
        // The outlines over every fill, so a finer cell hides none, then the selection's and the pointer's over those.
        each_shown(
            [&](std::size_t, const map_cell& cell)
            {
                const auto [a, b] = corners(cell);
                draw->AddRect(
                    a, b, cell.hlod_shown ? hlod_colour : outline_colour, 0.0f, 0, cell.hlod_shown ? 2.0f : 1.0f);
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
                        cell.hlod_shown ? ", HLOD shown" : "");
        }
        else
        {
            ImGui::TextDisabled("(%.1f, %.1f)  right-drag pans, the wheel zooms", under.x, under.y);
        }
        ImGui::End();
    }
} // namespace editor

#endif
