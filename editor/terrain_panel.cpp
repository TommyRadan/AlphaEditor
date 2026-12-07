// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file terrain_panel.cpp
 * @brief The Terrain panel: a brush that sculpts the selected node's terrain
 *        (raise, lower, smooth, flatten) and paints its layers and holes in
 *        the viewport, each stroke one undoable command, and writing the
 *        edited maps back to their files.
 */

#ifdef ALPHAENGINE_HAS_IMGUI

#include <editor/editor_layer.hpp>

#include <imgui.h>
#include <imgui_internal.h>

#include <array>
#include <cmath>
#include <cstdlib>
#include <optional>
#include <string>

#include <core/log.hpp>
#include <core/math/math.hpp>
#include <editor/scene_files.hpp>
#include <rendering_engine/camera/camera.hpp>
#include <rendering_engine/debug_draw/debug_draw.hpp>
#include <rendering_engine/render_world.hpp>
#include <rendering_engine/renderer.hpp>
#include <runtime/components/camera_component.hpp>
#include <runtime/components/terrain_component.hpp>
#include <runtime/engine.hpp>
#include <runtime/node.hpp>
#include <runtime/scene.hpp>
#include <runtime/scene_manager.hpp>

namespace editor
{
    namespace
    {
        namespace math = core::math;

        constexpr std::array<assets::terrain_brush_mode, 6> k_modes{assets::terrain_brush_mode::raise,
                                                                    assets::terrain_brush_mode::lower,
                                                                    assets::terrain_brush_mode::smooth,
                                                                    assets::terrain_brush_mode::flatten,
                                                                    assets::terrain_brush_mode::paint,
                                                                    assets::terrain_brush_mode::hole};

        const math::vec3 k_ring_color{1.0f, 0.85f, 0.2f};
        const math::vec3 k_inner_ring_color{1.0f, 0.55f, 0.1f};
        // How far above the surface the brush's ring is drawn, so the ground does not hide it.
        constexpr float k_ring_lift = 0.15f;
        constexpr int k_ring_segments = 64;

        // The rehearsal: the frame it raises the terrain on (once the scene and its collider are up), and how
        // much the stroke raises it.
        constexpr int k_rehearsal_stroke_frame = 30;
        constexpr float k_rehearsal_raise = 2.0f;

        bool contains(const ImGuiDockNode& node, ImVec2 point)
        {
            return point.x >= node.Pos.x && point.y >= node.Pos.y && point.x < node.Pos.x + node.Size.x &&
                   point.y < node.Pos.y + node.Size.y;
        }

        std::string name_of(const runtime::node& owner)
        {
            return owner.name().empty() ? std::string{"terrain"} : std::string{owner.name().view()};
        }

        // A ring of @p radius around @p centre on the surface of @p terrain, which follows the ground.
        void draw_ring(rendering_engine::render_world& world,
                       const runtime::terrain_component& terrain,
                       const runtime::node& owner,
                       const math::vec3& centre,
                       float radius,
                       const math::vec3& color)
        {
            if (radius <= 0.0f)
            {
                return;
            }
            const auto point_at = [&](int segment)
            {
                const float angle = math::two_pi * static_cast<float>(segment) / static_cast<float>(k_ring_segments);
                const float x = centre.x + radius * std::cos(angle);
                const float y = centre.y + radius * std::sin(angle);
                const std::optional<float> ground = terrain.height_at(owner, x, y);
                return math::vec3{x, y, ground.value_or(centre.z) + k_ring_lift};
            };
            math::vec3 previous = point_at(0);
            for (int segment = 1; segment <= k_ring_segments; ++segment)
            {
                const math::vec3 next = point_at(segment);
                rendering_engine::debug_draw::line(world, previous, next, color);
                previous = next;
            }
        }
    } // namespace

    runtime::terrain_component* editor_layer::selected_terrain()
    {
        runtime::node* selected = m_selection.get();
        return selected != nullptr ? selected->get_component<runtime::terrain_component>() : nullptr;
    }

    bool editor_layer::terrain_brush_active()
    {
        return m_show.terrain && m_terrain.active && selected_terrain() != nullptr;
    }

    void editor_layer::draw_terrain_window()
    {
        if (!m_show.terrain)
        {
            end_terrain_stroke();
            return;
        }
        ImGui::SetNextWindowSize(ImVec2{320.0f, 0.0f}, ImGuiCond_FirstUseEver);
        if (ImGui::Begin("Terrain", &m_show.terrain))
        {
            runtime::node* selected = m_selection.get();
            runtime::terrain_component* terrain = selected_terrain();
            if (selected == nullptr || terrain == nullptr)
            {
                ImGui::TextWrapped("Select a node with a terrain to sculpt and paint it:");
                for (runtime::scene* scene : project_scenes(*m_engine->scenes, m_scene_view.scene))
                {
                    scene->each<runtime::terrain_component>(
                        [this](runtime::node& owner, runtime::terrain_component&)
                        {
                            ImGui::PushID(&owner);
                            if (ImGui::Selectable(name_of(owner).c_str()))
                            {
                                m_selection = owner.handle();
                            }
                            ImGui::PopID();
                        });
                }
            }
            else
            {
                const assets::heightmap& heights = terrain->heightmap();
                ImGui::Text("%s: %u x %u samples over %.0f m",
                            name_of(*selected).c_str(),
                            heights.resolution,
                            heights.resolution,
                            static_cast<double>(terrain->size));
                ImGui::Checkbox("Brush in the viewport", &m_terrain.active);
                if (ImGui::IsItemHovered())
                {
                    ImGui::SetTooltip("The left mouse button sculpts or paints the terrain under the mouse, in place "
                                      "of the gizmo; each stroke is one step of the history");
                }

                assets::terrain_brush& brush = m_terrain.tool.brush;
                ImGui::SeparatorText("Brush");
                for (std::size_t i = 0; i < k_modes.size(); ++i)
                {
                    if (i % 4 != 0)
                    {
                        ImGui::SameLine();
                    }
                    if (ImGui::RadioButton(terrain_brush_mode_label(k_modes[i]), brush.mode == k_modes[i]))
                    {
                        brush.mode = k_modes[i];
                    }
                }
                ImGui::DragFloat("Radius", &brush.radius, 0.1f, 0.5f, 1000.0f, "%.1f m", ImGuiSliderFlags_AlwaysClamp);
                switch (brush.mode)
                {
                case assets::terrain_brush_mode::raise:
                case assets::terrain_brush_mode::lower:
                    ImGui::DragFloat(
                        "Strength", &brush.strength, 0.01f, 0.0f, 100.0f, "%.2f m a dab", ImGuiSliderFlags_AlwaysClamp);
                    break;
                case assets::terrain_brush_mode::hole:
                    break;
                default:
                    ImGui::SliderFloat("Strength", &brush.strength, 0.0f, 1.0f, "%.2f");
                    break;
                }
                ImGui::SliderFloat("Falloff", &brush.falloff, 0.0f, 1.0f, "%.2f");
                ImGui::SliderFloat("Spacing", &m_terrain.tool.spacing, 0.05f, 1.0f, "%.2f of the radius");
                if (brush.mode == assets::terrain_brush_mode::paint)
                {
                    static constexpr std::array<const char*, 4> layers{"Layer 1", "Layer 2", "Layer 3", "Layer 4"};
                    int layer = static_cast<int>(brush.layer);
                    if (ImGui::Combo("Layer", &layer, layers.data(), static_cast<int>(layers.size())))
                    {
                        brush.layer = static_cast<uint32_t>(layer);
                    }
                    const std::string& albedo = terrain->layer_albedo_path(brush.layer);
                    ImGui::TextDisabled("%s", albedo.empty() ? "(drawn in its tint)" : albedo.c_str());
                }
                if (m_terrain.hover.has_value())
                {
                    ImGui::Text("Under the mouse: %.1f, %.1f, %.1f m",
                                static_cast<double>(m_terrain.hover->x),
                                static_cast<double>(m_terrain.hover->y),
                                static_cast<double>(m_terrain.hover->z));
                }

                ImGui::SeparatorText("Maps");
                ImGui::TextUnformatted(terrain->modified() ? "Edited since it was loaded or saved" : "As saved");
                ImGui::BeginDisabled(!terrain->modified());
                if (ImGui::Button("Save maps"))
                {
                    save_terrain_maps();
                }
                ImGui::EndDisabled();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                {
                    ImGui::SetTooltip("Writes the heightmap and the splat map back to their files; File > Save "
                                      "does too");
                }
                if (!m_terrain.status.empty())
                {
                    const ImVec4 color =
                        m_terrain.failed ? ImVec4{1.0f, 0.45f, 0.4f, 1.0f} : ImVec4{0.6f, 0.9f, 0.6f, 1.0f};
                    ImGui::PushStyleColor(ImGuiCol_Text, color);
                    ImGui::TextWrapped("%s", m_terrain.status.c_str());
                    ImGui::PopStyleColor();
                }
            }
        }
        ImGui::End();
    }

    void editor_layer::update_terrain_brush(ImGuiID dockspace_id)
    {
        m_terrain.hover.reset();
        runtime::node* owner = m_selection.get();
        runtime::terrain_component* terrain = terrain_brush_active() ? selected_terrain() : nullptr;
        const ImGuiDockNode* central = ImGui::DockBuilderGetCentralNode(dockspace_id);
        const camera_rig rig = find_active_camera(*m_engine);
        const rendering_engine::camera* cam = rig.camera != nullptr ? rig.camera->get() : nullptr;
        if (owner == nullptr || terrain == nullptr || central == nullptr || cam == nullptr)
        {
            end_terrain_stroke();
            return;
        }
        if (m_terrain.stroke.has_value() &&
            (!ImGui::IsMouseDown(ImGuiMouseButton_Left) || m_terrain.stroke_owner.get() != owner))
        {
            end_terrain_stroke();
        }

        const ImGuiIO& io = ImGui::GetIO();
        const bool over_viewport = !io.WantCaptureMouse && !m_scene_view.flying && contains(*central, io.MousePos);
        if (!over_viewport && !m_terrain.stroke.has_value())
        {
            return;
        }
        const math::mat4 view = rendering_engine::view_matrix_from_world(rig.camera->world_matrix(*rig.owner));
        const math::mat4 projection = projection_for_output(*cam, m_engine->renderer->world().drawable_aspect());
        const std::optional<math::ray> ray =
            screen_ray(projection * view, math::vec2{io.MousePos.x, io.MousePos.y}, main_scene_rect(cam->viewport()));
        if (!ray.has_value())
        {
            return;
        }
        // Far enough to reach across any terrain the camera can see.
        constexpr float k_pick_distance = 1.0e6f;
        m_terrain.hover = pick_terrain(*terrain, *owner, *ray, k_pick_distance);
        if (!m_terrain.hover.has_value())
        {
            return;
        }
        if (over_viewport && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !m_terrain.stroke.has_value())
        {
            m_terrain.stroke.emplace(*terrain);
            m_terrain.stroke_owner = owner->handle();
        }
        if (m_terrain.stroke.has_value())
        {
            m_terrain.stroke->dab(*terrain, *owner, *m_terrain.hover, m_terrain.tool);
        }
    }

    void editor_layer::end_terrain_stroke()
    {
        if (!m_terrain.stroke.has_value())
        {
            return;
        }
        runtime::node* owner = m_terrain.stroke_owner.get();
        const runtime::terrain_component* terrain =
            owner != nullptr ? owner->get_component<runtime::terrain_component>() : nullptr;
        if (owner != nullptr && terrain != nullptr)
        {
            std::string label =
                std::string{terrain_brush_mode_label(m_terrain.tool.brush.mode)} + " " + name_of(*owner);
            if (std::unique_ptr<command> stroke = m_terrain.stroke->finish(*owner, *terrain, std::move(label)))
            {
                commit_edits(true);
                m_edits.history.record(std::move(stroke));
            }
        }
        m_terrain.stroke.reset();
        m_terrain.stroke_owner.reset();
    }

    bool editor_layer::save_terrain_maps()
    {
        end_terrain_stroke();
        const terrain_save_report report = save_terrains(*m_engine->scenes, m_scene_view.scene);
        m_terrain.failed = !report.errors.empty();
        if (m_terrain.failed)
        {
            m_terrain.status.clear();
            for (const std::string& error : report.errors)
            {
                LOG_ERR("editor: cannot save a terrain's maps: %s", error.c_str());
                m_terrain.status += (m_terrain.status.empty() ? "" : "\n") + error;
            }
        }
        else if (report.saved > 0)
        {
            LOG_INF("editor: saved the maps of %zu terrain(s)", report.saved);
            m_terrain.status = "Saved the maps of " + std::to_string(report.saved) + " terrain(s)";
        }
        return !m_terrain.failed;
    }

    // The brush's ring where it stands on the terrain, drawn with the other debug visualisations, after the
    // render extraction: its radius, and inside it the edge of the part it edits at full strength.
    void editor_layer::draw_terrain_brush()
    {
        runtime::node* owner = m_selection.get();
        const runtime::terrain_component* terrain = selected_terrain();
        if (!m_terrain.hover.has_value() || owner == nullptr || terrain == nullptr || !terrain_brush_active())
        {
            return;
        }
        rendering_engine::render_world& world = m_engine->renderer->world();
        const assets::terrain_brush& brush = m_terrain.tool.brush;
        draw_ring(world, *terrain, *owner, *m_terrain.hover, brush.radius, k_ring_color);
        if (brush.falloff > 0.0f && brush.falloff < 1.0f)
        {
            draw_ring(
                world, *terrain, *owner, *m_terrain.hover, brush.radius * (1.0f - brush.falloff), k_inner_ring_color);
        }
    }

    void editor_layer::rehearse_terrain()
    {
        if (m_terrain.rehearsal_frame < 0)
        {
            return;
        }
        const int frame = m_terrain.rehearsal_frame++;
        if (frame != k_rehearsal_stroke_frame)
        {
            return;
        }
        m_terrain.rehearsal_frame = -1;

        // The first terrain of the project's scenes, raised at its centre under a ray straight down.
        runtime::node* owner = nullptr;
        for (runtime::scene* scene : project_scenes(*m_engine->scenes, m_scene_view.scene))
        {
            scene->each<runtime::terrain_component>(
                [&owner](runtime::node& found, runtime::terrain_component&)
                {
                    if (owner == nullptr)
                    {
                        owner = &found;
                    }
                });
        }
        runtime::terrain_component* terrain =
            owner != nullptr ? owner->get_component<runtime::terrain_component>() : nullptr;
        if (owner == nullptr || terrain == nullptr)
        {
            LOG_ERR("editor: the terrain rehearsal found no terrain in the project's scenes");
            return;
        }
        m_selection = owner->handle();
        m_show.terrain = true;
        const math::vec3 origin = owner->world_position();
        // A point off the centre, clear of a hole a sample game may cut there.
        const float x = origin.x - terrain->size * 0.125f;
        const float y = origin.y + terrain->size * 0.125f;
        const std::optional<math::vec3> hit = pick_terrain(
            *terrain, *owner, math::ray{math::vec3{x, y, origin.z + 1.0e5f}, math::vec3{0.0f, 0.0f, -1.0f}}, 2.0e5f);
        if (!hit.has_value())
        {
            LOG_ERR("editor: the terrain rehearsal's ray missed the terrain");
            return;
        }
        const auto height = [&]() { return terrain->height_at(*owner, x, y).value_or(0.0f); };
        const float before = height();
        terrain_tool_settings settings;
        settings.brush.mode = assets::terrain_brush_mode::raise;
        settings.brush.radius = terrain->size / 64.0f;
        settings.brush.strength = k_rehearsal_raise;
        terrain_stroke stroke{*terrain};
        stroke.dab(*terrain, *owner, *hit, settings);
        std::unique_ptr<command> edit = stroke.finish(*owner, *terrain, "Raise " + name_of(*owner));
        const float raised = height();
        if (edit == nullptr || std::fabs(raised - (before + k_rehearsal_raise)) > 0.05f)
        {
            LOG_ERR("editor: the terrain rehearsal's stroke raised the ground from %.2f m to %.2f m, not by %.2f m",
                    static_cast<double>(before),
                    static_cast<double>(raised),
                    static_cast<double>(k_rehearsal_raise));
            return;
        }
        commit_edits(true);
        m_edits.history.record(std::move(edit));
        const bool undone = m_edits.history.undo();
        const float after_undo = height();
        const bool redone = m_edits.history.redo();
        const float after_redo = height();
        if (!undone || !redone || std::fabs(after_undo - before) > 0.01f || std::fabs(after_redo - raised) > 0.01f)
        {
            LOG_ERR("editor: the terrain rehearsal's undo left the ground at %.2f m and its redo at %.2f m, not at "
                    "%.2f m and %.2f m",
                    static_cast<double>(after_undo),
                    static_cast<double>(after_redo),
                    static_cast<double>(before),
                    static_cast<double>(raised));
            return;
        }
        LOG_INF("editor: the terrain rehearsal raised %s from %.2f m to %.2f m, undid and redid the stroke",
                name_of(*owner).c_str(),
                static_cast<double>(before),
                static_cast<double>(raised));
        // Undone again, so the run leaves the terrain as it loaded it.
        m_edits.history.undo();
    }
} // namespace editor

#endif // ALPHAENGINE_HAS_IMGUI
