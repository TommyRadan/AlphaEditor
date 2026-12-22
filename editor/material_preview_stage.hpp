// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file material_preview_stage.hpp
 * @brief The stage the Material Graph panel previews a material on: a light, and for each material shown a unit
 *        sphere with a camera of its own.
 *
 * The views of a stage share one place and one light, and differ only in the layer their sphere is on and their
 * camera renders. Whatever of the project's reaches the stage, a sun or a shadow, then reaches each alike, so their
 * pictures differ by the materials alone. The placement is device-free, so the unit tests check it.
 */

#pragma once

#include <cstdint>
#include <memory>

namespace rendering_engine
{
    class render_texture;
    struct material;
    struct mesh_asset;
} // namespace rendering_engine

namespace runtime
{
    struct node;
    struct scene;
} // namespace runtime

namespace editor
{
    /** @brief Creates a stage in @p scene, far below what a scene shows, with its light and no view yet. */
    runtime::node& make_material_preview_stage(runtime::scene& scene);

    /**
     * @brief Adds a view to @p stage: a node over a sphere of @p mesh, the unit sphere, drawn with @p material, and a
     *        camera rendering it alone into @p target.
     *
     * @p layer is the view's index, from 0, unlike that of every other view of the stage.
     */
    runtime::node& make_material_preview_view(runtime::node& stage,
                                              uint32_t layer,
                                              std::shared_ptr<rendering_engine::material> material,
                                              std::shared_ptr<rendering_engine::mesh_asset> mesh,
                                              std::shared_ptr<rendering_engine::render_texture> target);
} // namespace editor
