// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file gizmo.cpp
 * @brief The transform gizmo: its controls in the Inspector, the W/E/R
 *        shortcuts, and the ImGuizmo manipulator over the viewport that
 *        writes the selected node's transform.
 */

#ifdef ALPHAENGINE_HAS_IMGUI

#include <editor/editor_layer.hpp>

#include <imgui.h>
#include <imgui_internal.h>
#include <ImGuizmo.h>

#include <cstddef>
#include <optional>
#include <typeinfo>

#include <core/math/math.hpp>
#include <rendering_engine/camera/camera.hpp>
#include <rendering_engine/camera/orthographic_camera.hpp>
#include <rendering_engine/render_world.hpp>
#include <rendering_engine/renderer.hpp>
#include <runtime/components/camera_component.hpp>
#include <runtime/components/irradiance_volume_component.hpp>
#include <runtime/engine.hpp>
#include <runtime/node.hpp>
#include <runtime/scene.hpp>
#include <runtime/scene_manager.hpp>

namespace editor
{
    namespace
    {
        // Splits a world (or local) matrix back into position, orientation
        // and scale, so a gizmo edit — which only ever produces a matrix —
        // can be written back onto a core::transform. Mirrors
        // runtime::physics::physics_world.cpp's own decompose(): a mirrored
        // (negative-determinant) result folds its reflection into the X
        // scale so the remaining basis is a proper rotation
        // core::math::quat_from_basis can convert; a collapsed axis has no
        // orientation to recover and is left at the identity rotation.
        core::math::trs decompose_matrix(const core::math::mat4& m)
        {
            core::math::trs pose;
            pose.translation = core::math::vec3{m.m[12], m.m[13], m.m[14]};

            const core::math::vec3 x_axis{m.m[0], m.m[1], m.m[2]};
            const core::math::vec3 y_axis{m.m[4], m.m[5], m.m[6]};
            const core::math::vec3 z_axis{m.m[8], m.m[9], m.m[10]};
            core::math::vec3 scale{core::math::length(x_axis), core::math::length(y_axis), core::math::length(z_axis)};

            constexpr float degenerate = 1.0e-8f;
            if (scale.x < degenerate || scale.y < degenerate || scale.z < degenerate)
            {
                pose.scale = scale;
                return pose;
            }

            core::math::vec3 x_unit = x_axis / scale.x;
            const core::math::vec3 y_unit = y_axis / scale.y;
            const core::math::vec3 z_unit = z_axis / scale.z;
            if (core::math::dot(core::math::cross(x_unit, y_unit), z_unit) < 0.0f)
            {
                scale.x = -scale.x;
                x_unit = -x_unit;
            }
            pose.scale = scale;
            pose.rotation = core::math::normalize(core::math::quat_from_basis(x_unit, y_unit, z_unit));
            return pose;
        }

        // True while no ImGui panel holds keyboard/mouse focus, i.e. focus
        // is on the passthrough central dock node (the game view) rather
        // than a docked tool window. Gates the W/E/R shortcuts below so
        // typing "w" into, say, the Inspector's Name field or the
        // Console's category filter does not retarget the gizmo.
        bool viewport_has_focus()
        {
            return !ImGui::IsWindowFocused(ImGuiFocusedFlags_AnyWindow);
        }
    } // namespace

    camera_rig find_active_camera(runtime::engine& engine)
    {
        camera_rig found;
        const rendering_engine::camera_proxy_handle active = engine.renderer->world().active_camera();
        if (!active.valid())
        {
            return found;
        }
        runtime::scene_manager& scenes = *engine.scenes;
        for (std::size_t i = 0; i < scenes.scene_count() && found.camera == nullptr; ++i)
        {
            scenes.scene_at(i).each<runtime::camera_component>(
                [&found, active](runtime::node& owner, const runtime::camera_component& camera)
                {
                    if (camera.proxy() == active)
                    {
                        found = camera_rig{&owner, &camera};
                    }
                });
        }
        return found;
    }

    screen_rect main_scene_rect(const rendering_engine::camera_viewport& viewport)
    {
        const ImGuiViewport* main = ImGui::GetMainViewport();
        const ImVec2 scale = ImGui::GetIO().DisplayFramebufferScale;
        return scene_rect(viewport,
                          display_frame{main->Pos.x, main->Pos.y, main->Size.x, main->Size.y, scale.x, scale.y});
    }

    // Mode toggle and optional snapping for the transform gizmo
    // drawn over the viewport by draw_gizmo. The W/E/R shortcuts
    // (handle_gizmo_shortcuts) change the same m_gizmo.operation, so
    // the radio buttons here always reflect whichever one fired last.
    void editor_layer::draw_gizmo_controls()
    {
        ImGui::SeparatorText("Gizmo");
        if (ImGui::RadioButton("Translate (W)", m_gizmo.operation == ImGuizmo::TRANSLATE))
        {
            m_gizmo.operation = ImGuizmo::TRANSLATE;
        }
        if (ImGui::RadioButton("Rotate (E)", m_gizmo.operation == ImGuizmo::ROTATE))
        {
            m_gizmo.operation = ImGuizmo::ROTATE;
        }
        if (ImGui::RadioButton("Scale (R)", m_gizmo.operation == ImGuizmo::SCALE))
        {
            m_gizmo.operation = ImGuizmo::SCALE;
        }
        // An irradiance volume's box is sized by its faces: the node moves with the face dragged, so the
        // opposite face stays where it is.
        const runtime::node* selected = m_selection.get();
        if (selected != nullptr && selected->has_component<runtime::irradiance_volume_component>())
        {
            if (ImGui::RadioButton("Volume box (B)", m_gizmo.operation == ImGuizmo::BOUNDS))
            {
                m_gizmo.operation = ImGuizmo::BOUNDS;
            }
        }

        // ImGuizmo always manipulates SCALE in local space regardless of
        // this setting, so the toggle is hidden while it would do nothing,
        // as it is for a volume's box, which is turned with its node.
        if (m_gizmo.operation != ImGuizmo::SCALE && m_gizmo.operation != ImGuizmo::BOUNDS)
        {
            if (ImGui::RadioButton("Local##gizmo_space", m_gizmo.mode == ImGuizmo::LOCAL))
            {
                m_gizmo.mode = ImGuizmo::LOCAL;
            }
            ImGui::SameLine();
            if (ImGui::RadioButton("World##gizmo_space", m_gizmo.mode == ImGuizmo::WORLD))
            {
                m_gizmo.mode = ImGuizmo::WORLD;
            }
        }

        ImGui::Checkbox("Snap##gizmo", &m_gizmo.snap_enabled);
        switch (m_gizmo.operation)
        {
        case ImGuizmo::ROTATE:
            ImGui::DragFloat("Snap degrees##gizmo", &m_gizmo.snap_rotate_degrees, 1.0f, 0.0f, 180.0f);
            break;
        case ImGuizmo::SCALE:
            ImGui::DragFloat("Snap scale##gizmo", &m_gizmo.snap_scale, 0.01f, 0.01f, 10.0f);
            break;
        default:
            ImGui::DragFloat("Snap step##gizmo", &m_gizmo.snap_translate, 0.05f, 0.01f, 100.0f);
            break;
        }
    }

    // W/E/R cycle the gizmo between translate / rotate / scale, matching
    // the Inspector's radio buttons (draw_gizmo_controls). Checked every
    // frame regardless of whether a node is selected, same as the
    // Inspector toggle.
    void editor_layer::handle_gizmo_shortcuts()
    {
        if (!viewport_has_focus() || m_scene_view.flying)
        {
            return;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_W))
        {
            m_gizmo.operation = ImGuizmo::TRANSLATE;
        }
        else if (ImGui::IsKeyPressed(ImGuiKey_E))
        {
            m_gizmo.operation = ImGuizmo::ROTATE;
        }
        else if (ImGui::IsKeyPressed(ImGuiKey_R))
        {
            m_gizmo.operation = ImGuizmo::SCALE;
        }
        else if (ImGui::IsKeyPressed(ImGuiKey_B))
        {
            m_gizmo.operation = ImGuizmo::BOUNDS;
        }
    }

    // Translate / rotate / scale gizmo on the Hierarchy's current
    // selection, shown while @p dockspace_id's central node (the
    // passthrough game view) is there. It is drawn exactly as the scene
    // is: over the rectangle the active camera renders into
    // (main_scene_rect: its viewport of the whole frame, which the panels
    // partly cover, not the central node), with the camera's view and its
    // unjittered projection at the aspect the frame renders at.
    // ImGuizmo works in floats, so it is handed the camera and the node
    // relative to the camera's eye, where a float is precise wherever in
    // the world the camera is, and the result is moved back by the eye in
    // doubles. ImGuizmo::Manipulate always works in that frame —
    // m_gizmo.mode only orients the translate/rotate handles, and it
    // ignores the mode entirely for scale — so the manipulated result
    // is converted back to the node's local transform by undoing its
    // parent's world matrix (a root node's local and world already
    // agree). A node whose pose is driven by physics or an animator is
    // simply overwritten again next frame, same as any other manual
    // edit to its transform.
    void editor_layer::draw_gizmo(ImGuiID dockspace_id)
    {
        runtime::node* selected = m_selection.get();
        if (selected == nullptr)
        {
            return;
        }
        const ImGuiDockNode* central = ImGui::DockBuilderGetCentralNode(dockspace_id);
        // The gizmo is built before this frame's render extraction, so it
        // takes the rendering camera's pose from its node rather than from
        // the proxy the last frame left.
        const camera_rig rig = find_active_camera(*m_engine);
        const rendering_engine::camera* cam = rig.camera != nullptr ? rig.camera->get() : nullptr;
        if (central == nullptr || cam == nullptr)
        {
            return;
        }

        ImGuizmo::SetOrthographic(dynamic_cast<const rendering_engine::orthographic_camera*>(cam) != nullptr);
        ImGuizmo::SetDrawlist(ImGui::GetForegroundDrawList());
        const screen_rect rect = main_scene_rect(cam->viewport());
        ImGuizmo::SetRect(rect.x, rect.y, rect.width, rect.height);

        runtime::node& node = *selected;
        const core::math::dmat4 camera_world = rig.camera->world_matrix(*rig.owner);
        const core::math::dvec3 eye = core::math::get_translation(camera_world);
        core::math::mat4 world = core::math::relative_to(node.world_matrix(), eye);
        const core::math::mat4 view =
            rendering_engine::view_matrix_from_world(core::math::relative_to(camera_world, eye));
        const core::math::mat4 projection = projection_for_output(*cam, m_engine->renderer->world().drawable_aspect());
        if (m_gizmo.operation == ImGuizmo::BOUNDS)
        {
            // The box mode sizes an irradiance volume; on a node without one it does nothing.
            draw_volume_gizmo(node, eye, view, projection);
            return;
        }

        float snap[3] = {m_gizmo.snap_translate, m_gizmo.snap_translate, m_gizmo.snap_translate};
        if (m_gizmo.operation == ImGuizmo::ROTATE)
        {
            snap[0] = snap[1] = snap[2] = m_gizmo.snap_rotate_degrees;
        }
        else if (m_gizmo.operation == ImGuizmo::SCALE)
        {
            snap[0] = snap[1] = snap[2] = m_gizmo.snap_scale;
        }

        ImGuizmo::Manipulate(view.data(),
                             projection.data(),
                             m_gizmo.operation,
                             m_gizmo.mode,
                             world.data(),
                             nullptr,
                             m_gizmo.snap_enabled ? snap : nullptr);

        if (!ImGuizmo::IsUsing())
        {
            return;
        }

        note_pose_edit(node, pose_of(node));
        runtime::node* parent = node.parent();
        const core::math::dmat4 moved = core::math::translate(eye) * core::math::dmat4{world};
        const core::math::dmat4 local = parent != nullptr ? core::math::inverse(parent->world_matrix()) * moved : moved;
        const core::math::dvec3 position = core::math::get_translation(local);
        const core::math::trs pose = decompose_matrix(core::math::relative_to(local, position));
        node.transform.set_position(position);
        node.transform.set_quaternion(pose.rotation);
        node.transform.set_scale(pose.scale);
    }

    // The box of the selected node's irradiance volume as a unit cube the
    // gizmo's bounds handles resize: the cube placed by the node's world
    // matrix (its scale dropped, as the volume drops it) and scaled by the
    // box's size. A drag changes the cube's scale and centre; the scale is
    // the box's new size, written to the component's "size" field, and the
    // centre the node's new place, its parent's world matrix undone. Both
    // are noted as edits in progress, which become one command once the
    // drag ends.
    void editor_layer::draw_volume_gizmo(runtime::node& node,
                                         const core::math::dvec3& eye,
                                         const core::math::mat4& view,
                                         const core::math::mat4& projection)
    {
        runtime::irradiance_volume_component* volume = node.get_component<runtime::irradiance_volume_component>();
        if (volume == nullptr)
        {
            return;
        }
        const core::math::vec3 size_before = volume->size();
        core::math::mat4 box = volume_box_matrix(core::math::relative_to(node.world_matrix(), eye), size_before);
        static constexpr float unit_cube[6] = {-0.5f, -0.5f, -0.5f, 0.5f, 0.5f, 0.5f};
        const float snap[3] = {m_gizmo.snap_translate, m_gizmo.snap_translate, m_gizmo.snap_translate};
        ImGuizmo::Manipulate(view.data(),
                             projection.data(),
                             ImGuizmo::BOUNDS,
                             ImGuizmo::LOCAL,
                             box.data(),
                             nullptr,
                             nullptr,
                             unit_cube,
                             m_gizmo.snap_enabled ? snap : nullptr);
        if (!ImGuizmo::IsUsing())
        {
            return;
        }

        const volume_box moved = volume_box_from_matrix(box);
        note_pose_edit(node, pose_of(node));
        runtime::node* parent = node.parent();
        core::math::dvec3 center = eye + moved.center;
        if (parent != nullptr)
        {
            center = core::math::transform_point(core::math::inverse(parent->world_matrix()), center);
        }
        node.transform.set_position(center);

        const property_target size_field =
            property_target::of_component(typeid(runtime::irradiance_volume_component), "size");
        const std::optional<runtime::field_value> before = read_property(node, size_field);
        const runtime::field_value after{moved.size};
        if (before.has_value() && write_property(node, size_field, after))
        {
            note_property_edit(node, size_field, *before, after);
        }
    }
} // namespace editor

#endif // ALPHAENGINE_HAS_IMGUI
