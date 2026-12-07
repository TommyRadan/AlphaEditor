// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <doctest/doctest.h>

#include <cmath>
#include <cstdint>
#include <optional>

#include <core/math/math.hpp>
#include <core/math/ray.hpp>
#include <editor/viewport_mapping.hpp>
#include <rendering_engine/camera/orthographic_camera.hpp>
#include <rendering_engine/camera/perspective_camera.hpp>
#include <rendering_engine/view.hpp>

namespace
{
    constexpr float k_pixel = 1.0e-3f;
    constexpr float k_fov = 1.0f;

    // A display of a window at (100, 50) whose drawable is 1.5 pixels per screen unit: 1920 x 1080 pixels.
    const editor::display_frame k_display{100.0f, 50.0f, 1280.0f, 720.0f, 1.5f, 1.5f};

    // A camera at the origin looking down -Z with +Y up.
    const core::math::mat4 k_view = core::math::look_at(
        core::math::vec3{0.0f, 0.0f, 0.0f}, core::math::vec3{0.0f, 0.0f, -1.0f}, core::math::vec3{0.0f, 1.0f, 0.0f});

    // The rectangle, in screen units, the renderer draws @p viewport into on @p display: the pixels
    // rendering_engine::viewport_pixels gives it of the drawable, divided back by the scale.
    editor::screen_rect renderer_rect(const rendering_engine::camera_viewport& viewport,
                                      const editor::display_frame& display)
    {
        const auto width = static_cast<std::uint32_t>(std::lround(display.width * display.framebuffer_scale_x));
        const auto height = static_cast<std::uint32_t>(std::lround(display.height * display.framebuffer_scale_y));
        const rendering_engine::view_rect pixels = rendering_engine::viewport_pixels(viewport, width, height);
        return editor::screen_rect{display.x + static_cast<float>(pixels.x) / display.framebuffer_scale_x,
                                   display.y + static_cast<float>(pixels.y) / display.framebuffer_scale_y,
                                   static_cast<float>(pixels.width) / display.framebuffer_scale_x,
                                   static_cast<float>(pixels.height) / display.framebuffer_scale_y};
    }

    // Projects @p point through a camera's view and projection onto @p rect, as the gizmo and the labels do.
    core::math::vec2 project(const rendering_engine::camera& camera,
                             float drawable_aspect,
                             const editor::screen_rect& rect,
                             const core::math::vec3& point)
    {
        const std::optional<core::math::vec2> screen =
            editor::project_to_screen(editor::projection_for_output(camera, drawable_aspect) * k_view, point, rect);
        REQUIRE(screen.has_value());
        return *screen;
    }

    // Checks that a perspective camera with @p viewport, on a drawable of @p display, puts the point on its view
    // axis on the centre of the rectangle the renderer draws it into and the points on the frustum's right and top
    // edges on that rectangle's edges, and that it draws a sphere round: equal world offsets right and up of the
    // axis land equally far from the centre on the screen.
    void check_mapping(const rendering_engine::perspective_camera& camera,
                       const rendering_engine::camera_viewport& viewport,
                       const editor::display_frame& display)
    {
        const editor::screen_rect expected = renderer_rect(viewport, display);
        const editor::screen_rect rect = editor::scene_rect(viewport, display);
        CHECK(rect.x == doctest::Approx(expected.x).epsilon(k_pixel));
        CHECK(rect.y == doctest::Approx(expected.y).epsilon(k_pixel));
        CHECK(rect.width == doctest::Approx(expected.width).epsilon(k_pixel));
        CHECK(rect.height == doctest::Approx(expected.height).epsilon(k_pixel));

        const float drawable_aspect = display.width / display.height;
        // The aspect of the image the renderer draws: the viewport's pixel rectangle.
        const float image_aspect = expected.width / expected.height;
        constexpr float depth = 10.0f;
        const float half_height = depth * std::tan(k_fov * 0.5f);
        const float half_width = half_height * image_aspect;

        const core::math::vec2 centre = project(camera, drawable_aspect, rect, core::math::vec3{0.0f, 0.0f, -depth});
        CHECK(centre.x == doctest::Approx(expected.x + expected.width * 0.5f).epsilon(k_pixel));
        CHECK(centre.y == doctest::Approx(expected.y + expected.height * 0.5f).epsilon(k_pixel));

        const core::math::vec2 right =
            project(camera, drawable_aspect, rect, core::math::vec3{half_width, 0.0f, -depth});
        CHECK(right.x == doctest::Approx(expected.x + expected.width).epsilon(k_pixel));
        CHECK(right.y == doctest::Approx(centre.y).epsilon(k_pixel));

        const core::math::vec2 top =
            project(camera, drawable_aspect, rect, core::math::vec3{0.0f, half_height, -depth});
        CHECK(top.x == doctest::Approx(centre.x).epsilon(k_pixel));
        CHECK(top.y == doctest::Approx(expected.y).epsilon(k_pixel));

        const core::math::vec2 one_right = project(camera, drawable_aspect, rect, core::math::vec3{1.0f, 0.0f, -depth});
        const core::math::vec2 one_up = project(camera, drawable_aspect, rect, core::math::vec3{0.0f, 1.0f, -depth});
        CHECK(one_right.x - centre.x == doctest::Approx(centre.y - one_up.y).epsilon(k_pixel));
    }
} // namespace

TEST_CASE("viewport mapping: a camera of the whole frame maps onto the whole display")
{
    const rendering_engine::camera_viewport whole{};
    const editor::screen_rect rect = editor::scene_rect(whole, k_display);
    CHECK(rect.x == doctest::Approx(100.0f));
    CHECK(rect.y == doctest::Approx(50.0f));
    CHECK(rect.width == doctest::Approx(1280.0f));
    CHECK(rect.height == doctest::Approx(720.0f));

    rendering_engine::perspective_camera camera{k_fov, whole.width / whole.height * k_display.width / k_display.height};
    check_mapping(camera, whole, k_display);
}

TEST_CASE("viewport mapping: a camera with a viewport of part of the frame maps onto that part")
{
    const rendering_engine::camera_viewport viewport{0.25f, 0.5f, 0.5f, 0.5f};
    rendering_engine::perspective_camera camera{k_fov, 1.0f};
    camera.set_viewport(viewport);
    camera.set_aspect_ratio(camera.output_aspect(k_display.width / k_display.height));
    check_mapping(camera, viewport, k_display);

    // The rectangle is the viewport's, not the display's: a gizmo mapped onto the whole display would put the
    // view axis at the display's centre, where this camera draws a point off its own centre.
    const editor::screen_rect rect = editor::scene_rect(viewport, k_display);
    CHECK(rect.x == doctest::Approx(100.0f + 320.0f));
    CHECK(rect.y == doctest::Approx(50.0f + 360.0f));
    CHECK(rect.width == doctest::Approx(640.0f));
    CHECK(rect.height == doctest::Approx(360.0f));
}

TEST_CASE("viewport mapping: after a resize the mapping follows the new frame before the camera's aspect does")
{
    rendering_engine::perspective_camera camera{k_fov, k_display.width / k_display.height};
    check_mapping(camera, rendering_engine::camera_viewport{}, k_display);

    // A narrow window: the render extraction has not handed the camera the new aspect yet, and the frame still
    // draws round spheres at it.
    const editor::display_frame narrow{0.0f, 0.0f, 400.0f, 900.0f, 1.0f, 1.0f};
    check_mapping(camera, rendering_engine::camera_viewport{}, narrow);
    CHECK(camera.get_aspect_ratio() == doctest::Approx(k_display.width / k_display.height));

    // A narrow viewport of a wide window.
    const rendering_engine::camera_viewport strip{0.0f, 0.0f, 0.2f, 1.0f};
    camera.set_viewport(strip);
    check_mapping(camera, strip, k_display);
}

TEST_CASE("viewport mapping: a point behind the camera or past its far plane has no place on the screen")
{
    rendering_engine::perspective_camera camera{k_fov, 1.0f, 0.1f, 100.0f};
    const editor::screen_rect rect{0.0f, 0.0f, 100.0f, 100.0f};
    const core::math::mat4 view_projection = camera.get_projection_matrix() * k_view;
    CHECK_FALSE(editor::project_to_screen(view_projection, core::math::vec3{0.0f, 0.0f, 5.0f}, rect).has_value());
    CHECK_FALSE(editor::project_to_screen(view_projection, core::math::vec3{0.0f, 0.0f, -500.0f}, rect).has_value());
    CHECK(editor::project_to_screen(view_projection, core::math::vec3{0.0f, 0.0f, -5.0f}, rect).has_value());
}

TEST_CASE("viewport mapping: an orthographic camera keeps its own projection")
{
    const rendering_engine::orthographic_camera camera;
    CHECK(editor::projection_for_output(camera, 3.0f) == camera.get_projection_matrix());
}

TEST_CASE("viewport mapping: the ray through a screen point runs from the camera through what the point shows")
{
    rendering_engine::perspective_camera camera{k_fov, 16.0f / 9.0f, 0.1f, 100.0f};
    const editor::screen_rect rect{100.0f, 50.0f, 1280.0f, 720.0f};
    const core::math::mat4 view_projection = camera.get_projection_matrix() * k_view;

    // The centre looks down the view axis.
    const std::optional<core::math::ray> centre =
        editor::screen_ray(view_projection, core::math::vec2{100.0f + 640.0f, 50.0f + 360.0f}, rect);
    REQUIRE(centre.has_value());
    CHECK(centre->direction.z == doctest::Approx(-1.0f));
    CHECK(std::fabs(centre->origin.x) < k_pixel);
    CHECK(centre->origin.z == doctest::Approx(-0.1f));

    // The ray through where a point lands passes through the point.
    const core::math::vec3 point{3.0f, -1.5f, -20.0f};
    const std::optional<core::math::vec2> screen = editor::project_to_screen(view_projection, point, rect);
    REQUIRE(screen.has_value());
    const std::optional<core::math::ray> ray = editor::screen_ray(view_projection, *screen, rect);
    REQUIRE(ray.has_value());
    CHECK(core::math::length(ray->direction) == doctest::Approx(1.0f));
    const float along = core::math::dot(point - ray->origin, ray->direction);
    const core::math::vec3 closest = ray->origin + ray->direction * along;
    CHECK(core::math::length(closest - point) < 1.0e-3f);

    CHECK_FALSE(
        editor::screen_ray(view_projection, *screen, editor::screen_rect{0.0f, 0.0f, 0.0f, 720.0f}).has_value());
}
