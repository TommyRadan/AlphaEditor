// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <editor/viewport_mapping.hpp>

#include <cmath>
#include <cstdint>

#include <core/math/math.hpp>
#include <rendering_engine/camera/camera.hpp>
#include <rendering_engine/camera/perspective_camera.hpp>
#include <rendering_engine/view.hpp>

namespace editor
{
    namespace
    {
        // The drawable's extent along one axis: the display's in screen units times the pixels per unit.
        std::uint32_t drawable_pixels(float extent, float scale)
        {
            const float pixels = std::round(extent * scale);
            return pixels > 0.0f ? static_cast<std::uint32_t>(pixels) : 0u;
        }
    } // namespace

    screen_rect scene_rect(const rendering_engine::camera_viewport& viewport, const display_frame& display)
    {
        const float scale_x = display.framebuffer_scale_x > 0.0f ? display.framebuffer_scale_x : 1.0f;
        const float scale_y = display.framebuffer_scale_y > 0.0f ? display.framebuffer_scale_y : 1.0f;
        const rendering_engine::view_rect pixels = rendering_engine::viewport_pixels(
            viewport, drawable_pixels(display.width, scale_x), drawable_pixels(display.height, scale_y));
        return screen_rect{display.x + static_cast<float>(pixels.x) / scale_x,
                           display.y + static_cast<float>(pixels.y) / scale_y,
                           static_cast<float>(pixels.width) / scale_x,
                           static_cast<float>(pixels.height) / scale_y};
    }

    std::optional<core::math::vec2>
    project_to_screen(const core::math::mat4& view_projection, const core::math::vec3& point, const screen_rect& rect)
    {
        const core::math::vec4 clip = view_projection * core::math::vec4{point.x, point.y, point.z, 1.0f};
        if (clip.w <= 0.0f || clip.z > clip.w)
        {
            return std::nullopt;
        }
        const float x = clip.x / clip.w;
        const float y = clip.y / clip.w;
        return core::math::vec2{rect.x + (x * 0.5f + 0.5f) * rect.width, rect.y + (0.5f - y * 0.5f) * rect.height};
    }

    std::optional<core::math::ray>
    screen_ray(const core::math::mat4& view_projection, const core::math::vec2& point, const screen_rect& rect)
    {
        if (rect.width <= 0.0f || rect.height <= 0.0f)
        {
            return std::nullopt;
        }
        const float x = (point.x - rect.x) / rect.width * 2.0f - 1.0f;
        const float y = 1.0f - (point.y - rect.y) / rect.height * 2.0f;
        const core::math::mat4 inverse = core::math::inverse(view_projection);
        const core::math::vec4 near_point = inverse * core::math::vec4{x, y, 0.0f, 1.0f};
        const core::math::vec4 far_point = inverse * core::math::vec4{x, y, 1.0f, 1.0f};
        if (std::fabs(near_point.w) < 1.0e-12f || std::fabs(far_point.w) < 1.0e-12f)
        {
            return std::nullopt;
        }
        const core::math::vec3 origin{
            near_point.x / near_point.w, near_point.y / near_point.w, near_point.z / near_point.w};
        const core::math::vec3 end{far_point.x / far_point.w, far_point.y / far_point.w, far_point.z / far_point.w};
        const core::math::vec3 direction = end - origin;
        const float length = core::math::length(direction);
        if (!(length > 0.0f) || !std::isfinite(length))
        {
            return std::nullopt;
        }
        return core::math::ray{origin, direction / length};
    }

    core::math::mat4 projection_for_output(const rendering_engine::camera& camera, float drawable_aspect)
    {
        const auto* perspective = dynamic_cast<const rendering_engine::perspective_camera*>(&camera);
        if (perspective == nullptr || (camera.target() == nullptr && drawable_aspect <= 0.0f))
        {
            return camera.get_projection_matrix();
        }
        const float aspect = camera.output_aspect(drawable_aspect);
        if (aspect <= 0.0f || aspect == perspective->get_aspect_ratio())
        {
            return camera.get_projection_matrix();
        }
        return core::math::perspective(
            perspective->get_field_of_view(), aspect, perspective->get_near_clip(), perspective->get_far_clip());
    }
} // namespace editor
