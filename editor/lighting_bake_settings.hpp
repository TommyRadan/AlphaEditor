// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file lighting_bake_settings.hpp
 * @brief The Lighting panel's model: the settings a bake of the open scene's
 *        lighting takes and the engine's bake options they make, and an
 *        irradiance volume's box as the transform gizmo sizes it and the
 *        probes it places.
 *
 * The bake is the engine's (runtime/lighting_bake.hpp,
 * @c runtime::lighting_bake_job): it writes the lightmaps and the volumes
 * into a directory under the content root and their references into the
 * scene file, and assigns them to the scene's components as it ends, so
 * the viewport draws the new lighting at once. An irradiance volume's box
 * (runtime/components/irradiance_volume_component.hpp) is centred on its
 * node and turned with it, its scale ignored; the gizmo manipulates it as
 * the node's matrix scaled by the box's size, and the result splits back
 * into the node's place and the box's size.
 *
 * Device-free and ImGui-free, so the unit tests check it with no engine;
 * the Lighting panel (@c lighting_panel.cpp) and the gizmo draw it.
 */

#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include <core/math/mat4.hpp>
#include <core/math/quat.hpp>
#include <core/math/vec3.hpp>
#include <runtime/lighting_bake.hpp>

namespace editor
{
    /** @brief What the Lighting panel bakes with. */
    struct lighting_bake_settings
    {
        /** @brief The side of every lightmap, in texels: a power of two. */
        uint32_t resolution{512};
        /** @brief Roughly how many texels cross one world unit of a mesh's surface. */
        float texels_per_unit{16.0f};
        /** @brief The rays traced per texel and probe direction. */
        uint32_t samples{64};
        /** @brief How many times the traced light bounces. */
        uint32_t bounces{2};
        /** @brief The seed of the trace's random sequence: the same seed bakes the same lighting. */
        uint32_t seed{1};
        /** @brief The directory under the content root the bake writes into. */
        std::string directory{"lightmaps"};
    };

    /** @brief The resolutions the panel offers: the powers of two from 64 to 4096. */
    std::vector<uint32_t> lighting_bake_resolutions();

    /**
     * @brief The engine's options for a bake with @p settings of the scene
     *        loaded from @p scene_source (its path under the content root,
     *        @c runtime::scene::source_path) under @p content_root: the
     *        lightmaps named after the scene, and their references written
     *        into the scene's file. The progress callback is left for the
     *        job, which reports its own.
     */
    runtime::lighting_bake_options make_lighting_bake_options(const lighting_bake_settings& settings,
                                                              const std::filesystem::path& content_root,
                                                              const std::filesystem::path& scene_source);

    /** @brief An irradiance volume's box: where its centre stands, how it is turned, and its size. */
    struct volume_box
    {
        core::math::vec3 center{0.0f, 0.0f, 0.0f};
        core::math::quat rotation{};
        core::math::vec3 size{1.0f, 1.0f, 1.0f};
    };

    /**
     * @brief The world matrix of the unit cube (-0.5 to 0.5 on each axis)
     *        that the box of a volume @p size across fills, at a node whose
     *        world matrix is @p node_world: the node's place and turn, its
     *        scale dropped, then @p size.
     */
    core::math::mat4 volume_box_matrix(const core::math::mat4& node_world, const core::math::vec3& size);

    /** @brief The box a matrix @ref volume_box_matrix makes (or the gizmo changed) stands for. */
    volume_box volume_box_from_matrix(const core::math::mat4& box);

    /**
     * @brief Where the probes of a volume of @p counts probes over a box
     *        @p size across stand in the world, at a node whose world
     *        matrix is @p node_world (its scale dropped), in the order of
     *        @c assets::irradiance_probe_index.
     */
    std::vector<core::math::vec3> volume_probe_positions(const core::math::mat4& node_world,
                                                         const std::array<uint32_t, 3>& counts,
                                                         const core::math::vec3& size);
} // namespace editor
