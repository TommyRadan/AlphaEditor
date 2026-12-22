// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <editor/material_preview_stage.hpp>

#include <utility>

#include <core/math/vec3.hpp>
#include <rendering_engine/camera/perspective_camera.hpp>
#include <rendering_engine/lighting/point_light.hpp>
#include <rendering_engine/materials/material.hpp>
#include <rendering_engine/mesh_proxy.hpp>
#include <rendering_engine/render_texture.hpp>
#include <rendering_engine/render_world.hpp>
#include <rendering_engine/resources/mesh_asset.hpp>
#include <runtime/components/camera_component.hpp>
#include <runtime/components/light_component.hpp>
#include <runtime/components/mesh_component.hpp>
#include <runtime/node.hpp>
#include <runtime/scene.hpp>

namespace editor
{
    namespace
    {
        namespace math = core::math;

        // Far below a scene, but not as far as the thumbnails' stage: the renderer keeps heights as floats, which step
        // in about 1 mm here and in 8 mm there, where the lighting shows the steps.
        constexpr math::vec3 k_stage_position{1000.0f, 0.0f, -10000.0f};
        // The camera and the light, in the stage's frame, whose origin is the sphere's centre.
        constexpr math::vec3 k_camera_position{-1.6f, -2.6f, 1.1f};
        constexpr math::vec3 k_light_position{-2.0f, -2.5f, 2.8f};
        // The whole sphere, with a little room around it.
        constexpr float k_field_of_view = 0.7f;
        // Both reach past the sphere, not much further.
        constexpr float k_reach = 12.0f;
        // The first view's layer, below the editor's own (rendering_engine::layer_editor); the next ones count down.
        constexpr uint32_t k_first_layer = 30;
    } // namespace

    runtime::node& make_material_preview_stage(runtime::scene& scene)
    {
        runtime::node& stage = scene.create_node("Material preview stage");
        stage.transform.set_position(k_stage_position);

        runtime::node& light = scene.create_node("Material preview light", &stage);
        auto point = std::make_unique<rendering_engine::point_light>();
        point->range = k_reach;
        point->intensity = 24.0f;
        light.add_component<runtime::light_component>(runtime::light_component{std::move(point)});
        light.transform.set_position(k_light_position);
        return stage;
    }

    runtime::node& make_material_preview_view(runtime::node& stage,
                                              uint32_t layer,
                                              std::shared_ptr<rendering_engine::material> material,
                                              std::shared_ptr<rendering_engine::mesh_asset> mesh,
                                              std::shared_ptr<rendering_engine::render_texture> target)
    {
        runtime::scene& scene = *stage.scene();
        const uint32_t layer_bit = 1u << (k_first_layer - layer);
        runtime::node& view = scene.create_node("Material preview view", &stage);

        runtime::node& sphere = scene.create_node("Material preview sphere", &view);
        const runtime::mesh_component* drawn =
            sphere.add_component(runtime::mesh_component{std::move(material), std::move(mesh)});
        // A mesh component draws on the default layer; its proxy takes the view's. It casts no shadow, which would
        // fall on the other views' spheres.
        rendering_engine::render_world* world = scene.world();
        if (const rendering_engine::mesh_proxy* proxy = world != nullptr ? world->mesh(drawn->proxy()) : nullptr)
        {
            rendering_engine::mesh_description source = proxy->source;
            source.layer_mask = layer_bit;
            source.casts_shadow = false;
            world->set_mesh_source(drawn->proxy(), source);
        }

        runtime::node& camera = scene.create_node("Material preview camera", &view);
        auto lens = std::make_unique<rendering_engine::perspective_camera>(k_field_of_view, 1.0f, 0.05f, k_reach);
        lens->set_target(std::move(target));
        lens->set_culling_mask(layer_bit);
        camera.add_component<runtime::camera_component>(runtime::camera_component{std::move(lens)});
        camera.transform.set_position(k_camera_position);
        camera.transform.look_at(math::vec3{0.0f, 0.0f, 0.0f});
        return view;
    }
} // namespace editor
