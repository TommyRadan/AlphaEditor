// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file viewport_mapping.hpp
 * @brief Where the scene a camera renders lands on the screen, in the coordinates the editor draws in, and where a
 *        world point lands in it: the one mapping the transform gizmo, the debug labels and every other
 *        world-to-screen helper of the editor share with the renderer.
 *
 * The renderer draws a camera into the rectangle its viewport covers of the drawable
 * (@c rendering_engine::viewport_pixels), with the camera's unjittered projection, whose clip space is Y-up with
 * depth in [0, 1]. The editor draws in ImGui's coordinates, the drawable's pixels divided by the framebuffer scale
 * and offset by the main viewport's position; the dockspace's central node is only the part of that rectangle the
 * panels leave uncovered, not where the scene is mapped. Device-free, so the unit tests check it against the
 * renderer's own viewport mapping.
 */

#pragma once

#include <optional>

#include <core/math/mat4.hpp>
#include <core/math/ray.hpp>
#include <core/math/vec2.hpp>
#include <core/math/vec3.hpp>
#include <rendering_engine/render_proxies.hpp>

namespace rendering_engine
{
    struct camera;
}

namespace editor
{
    /** @brief An axis-aligned rectangle in the editor's screen coordinates (ImGui's), from its top-left corner. */
    struct screen_rect
    {
        float x{0.0f};
        float y{0.0f};
        float width{0.0f};
        float height{0.0f};
    };

    /**
     * @brief The display the scene is rendered to: the main viewport's position and size in the editor's screen
     *        coordinates, and the drawable's pixels per screen unit (ImGui's display framebuffer scale).
     */
    struct display_frame
    {
        float x{0.0f};
        float y{0.0f};
        float width{0.0f};
        float height{0.0f};
        float framebuffer_scale_x{1.0f};
        float framebuffer_scale_y{1.0f};
    };

    /**
     * @brief The rectangle of @p display a camera with @p viewport renders into, in the editor's screen coordinates:
     *        the pixels @c rendering_engine::viewport_pixels gives the viewport of the drawable, converted back by the
     *        framebuffer scale.
     */
    screen_rect scene_rect(const rendering_engine::camera_viewport& viewport, const display_frame& display);

    /**
     * @brief Where @p point lands in @p rect, the rectangle a camera with @p view_projection renders into (Y-up clip
     *        space, depth in [0, 1]), or nothing when it lies behind the camera or past its far plane.
     */
    std::optional<core::math::vec2>
    project_to_screen(const core::math::mat4& view_projection, const core::math::vec3& point, const screen_rect& rect);

    /**
     * @brief The ray through the screen point @p point of @p rect, the
     *        rectangle a camera with @p view_projection renders into, from
     *        its near plane away from the camera, its direction of unit
     *        length: what the point shows lies along it. Nothing for an
     *        empty rectangle or a projection with no inverse.
     */
    std::optional<core::math::ray>
    screen_ray(const core::math::mat4& view_projection, const core::math::vec2& point, const screen_rect& rect);

    /**
     * @brief The projection @p camera renders the next frame with, for a drawable of aspect @p drawable_aspect: its
     *        own, or for a perspective camera whose aspect has not yet followed the drawable (the frame a window or a
     *        viewport changes shape, before the render extraction hands the camera its new aspect), the same lens at
     *        the aspect its output takes (@c camera::output_aspect). Unjittered.
     */
    core::math::mat4 projection_for_output(const rendering_engine::camera& camera, float drawable_aspect);
} // namespace editor
