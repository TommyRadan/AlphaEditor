// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <doctest/doctest.h>

#include <cmath>
#include <cstdint>
#include <optional>

#include <core/math/math.hpp>
#include <editor/material_preview_stage.hpp>
#include <editor/viewport_mapping.hpp>
#include <rendering_engine/camera/camera.hpp>
#include <rendering_engine/lighting/point_light.hpp>
#include <rendering_engine/render_proxies.hpp>
#include <rendering_engine/render_world.hpp>
#include <rendering_engine/view.hpp>
#include <runtime/components/camera_component.hpp>
#include <runtime/components/light_component.hpp>
#include <runtime/node.hpp>
#include <runtime/scene.hpp>
#include <runtime/scene_manager.hpp>

namespace
{
    // A stage with two views, as the panel makes it to compare two materials. Without a device there is nothing to
    // draw the spheres with, so their meshes are empty.
    struct stage_fixture
    {
        stage_fixture()
        {
            scenes.init();
            stage = &editor::make_material_preview_stage(scenes.persistent_scene());
            first = &editor::make_material_preview_view(*stage, 0, nullptr, nullptr, nullptr);
            second = &editor::make_material_preview_view(*stage, 1, nullptr, nullptr, nullptr);
        }

        ~stage_fixture()
        {
            scenes.quit();
        }

        stage_fixture(const stage_fixture&) = delete;
        stage_fixture& operator=(const stage_fixture&) = delete;

        rendering_engine::render_world world;
        runtime::scene_manager scenes{world};
        runtime::node* stage{nullptr};
        runtime::node* first{nullptr};
        runtime::node* second{nullptr};
    };

    // The child of @p parent called @p name.
    runtime::node& child(const runtime::node& parent, const char* name)
    {
        for (runtime::node* node : parent.children())
        {
            if (node->name() == name)
            {
                return *node;
            }
        }
        FAIL("no child called " << name);
        return *parent.children().front();
    }

    runtime::camera_component& camera_of(const runtime::node& view)
    {
        auto* camera = child(view, "Material preview camera").get_component<runtime::camera_component>();
        REQUIRE(camera != nullptr);
        REQUIRE(camera->get() != nullptr);
        return *camera;
    }

    // Where the camera of @p view stands in the world.
    core::math::dmat4 camera_pose(const runtime::node& view)
    {
        return camera_of(view).world_matrix(child(view, "Material preview camera"));
    }
} // namespace

TEST_CASE("material preview stage: the camera looks at the sphere and sees all of it")
{
    const stage_fixture fixture;
    const editor::screen_rect picture{0.0f, 0.0f, 256.0f, 256.0f};

    for (const runtime::node* view : {fixture.first, fixture.second})
    {
        // Relative to the sphere's centre, which keeps the precision so far from the origin.
        const core::math::dvec3 centre = child(*view, "Material preview sphere").world_position();
        const core::math::mat4 view_projection =
            editor::projection_for_output(*camera_of(*view).get(), 1.0f) *
            rendering_engine::view_matrix_from_world(core::math::relative_to(camera_pose(*view), centre));

        const std::optional<core::math::vec2> middle =
            editor::project_to_screen(view_projection, core::math::vec3{0.0f, 0.0f, 0.0f}, picture);
        REQUIRE(middle.has_value());
        CHECK(middle->x == doctest::Approx(128.0f).epsilon(0.001));
        CHECK(middle->y == doctest::Approx(128.0f).epsilon(0.001));

        for (int stack = 0; stack <= 32; ++stack)
        {
            for (int slice = 0; slice < 64; ++slice)
            {
                const float polar = core::math::pi * static_cast<float>(stack) / 32.0f;
                const float around = core::math::two_pi * static_cast<float>(slice) / 64.0f;
                const core::math::vec3 point{
                    std::sin(polar) * std::cos(around), std::sin(polar) * std::sin(around), std::cos(polar)};
                const std::optional<core::math::vec2> screen =
                    editor::project_to_screen(view_projection, point, picture);
                REQUIRE(screen.has_value());
                CHECK(screen->x > 0.0f);
                CHECK(screen->x < picture.width);
                CHECK(screen->y > 0.0f);
                CHECK(screen->y < picture.height);
            }
        }
    }
}

TEST_CASE("material preview stage: the light reaches the side of the sphere the camera sees")
{
    const stage_fixture fixture;
    runtime::node& node = child(*fixture.stage, "Material preview light");
    const auto* light = node.get_component<runtime::light_component>();
    REQUIRE(light != nullptr);
    const auto* point = dynamic_cast<const rendering_engine::point_light*>(light->get());
    REQUIRE(point != nullptr);

    const core::math::dvec3 centre = child(*fixture.first, "Material preview sphere").world_position();
    const core::math::vec3 to_light{node.world_position() - centre};
    const core::math::dmat4 camera = camera_pose(*fixture.first);
    const core::math::vec3 to_camera{core::math::dvec3{camera.m[12], camera.m[13], camera.m[14]} - centre};
    CHECK(core::math::length(to_light) > 1.0f);
    CHECK(core::math::length(to_light) + 1.0f < point->range);
    CHECK(core::math::dot(core::math::normalize(to_light), core::math::normalize(to_camera)) > 0.7f);
}

TEST_CASE("material preview stage: a float places a point of the sphere to a millimetre")
{
    const stage_fixture fixture;
    const auto height = static_cast<float>(fixture.stage->world_position().z);
    CHECK(std::abs(std::nextafter(height, 0.0f) - height) <= 0.001f);
}

TEST_CASE("material preview stage: two views share a place and are told apart by their layers")
{
    const stage_fixture fixture;
    CHECK(child(*fixture.first, "Material preview sphere").world_position() ==
          child(*fixture.second, "Material preview sphere").world_position());
    const core::math::dmat4 first = camera_pose(*fixture.first);
    const core::math::dmat4 second = camera_pose(*fixture.second);
    for (int element = 0; element < 16; ++element)
    {
        CHECK(first.m[element] == second.m[element]);
    }

    const uint32_t first_layers = camera_of(*fixture.first).get()->culling_mask();
    const uint32_t second_layers = camera_of(*fixture.second).get()->culling_mask();
    CHECK(first_layers != 0);
    CHECK(second_layers != 0);
    CHECK((first_layers & second_layers) == 0);
    CHECK(((first_layers | second_layers) & (rendering_engine::layer_default | rendering_engine::layer_editor)) == 0);
}
