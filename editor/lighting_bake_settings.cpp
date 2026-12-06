// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <editor/lighting_bake_settings.hpp>

#include <cmath>

#include <assets/irradiance_volume.hpp>
#include <core/math/math.hpp>

namespace editor
{
    namespace
    {
        // A matrix column's direction, or @p fallback when it has collapsed.
        core::math::vec3 unit_column(const core::math::mat4& m, int column, const core::math::vec3& fallback)
        {
            const core::math::vec3 axis{m.m[column * 4], m.m[column * 4 + 1], m.m[column * 4 + 2]};
            const float length = core::math::length(axis);
            return length > 1.0e-8f ? axis / length : fallback;
        }

        // The node's place and turn, its scale dropped, as a volume's box takes them.
        core::math::mat4 unscaled(const core::math::mat4& node_world)
        {
            const core::math::vec3 x = unit_column(node_world, 0, core::math::vec3{1.0f, 0.0f, 0.0f});
            const core::math::vec3 y = unit_column(node_world, 1, core::math::vec3{0.0f, 1.0f, 0.0f});
            const core::math::vec3 z = unit_column(node_world, 2, core::math::vec3{0.0f, 0.0f, 1.0f});
            core::math::mat4 result = node_world;
            const float columns[3][3] = {{x.x, x.y, x.z}, {y.x, y.y, y.z}, {z.x, z.y, z.z}};
            for (int column = 0; column < 3; ++column)
            {
                for (int row = 0; row < 3; ++row)
                {
                    result.m[column * 4 + row] = columns[column][row];
                }
            }
            return result;
        }
    } // namespace

    std::vector<uint32_t> lighting_bake_resolutions()
    {
        std::vector<uint32_t> resolutions;
        for (uint32_t side = 64; side <= 4096; side *= 2)
        {
            resolutions.push_back(side);
        }
        return resolutions;
    }

    runtime::lighting_bake_options make_lighting_bake_options(const lighting_bake_settings& settings,
                                                              const std::filesystem::path& content_root,
                                                              const std::filesystem::path& scene_source)
    {
        runtime::lighting_bake_options options;
        options.directory = settings.directory;
        options.resolution = settings.resolution;
        options.texels_per_unit = settings.texels_per_unit;
        options.trace.samples = settings.samples;
        options.trace.bounces = settings.bounces;
        options.trace.seed = settings.seed;
        options.scene_file = content_root / scene_source;
        return options;
    }

    core::math::mat4 volume_box_matrix(const core::math::mat4& node_world, const core::math::vec3& size)
    {
        return unscaled(node_world) * core::math::scale(size);
    }

    volume_box volume_box_from_matrix(const core::math::mat4& box)
    {
        volume_box result;
        result.center = core::math::vec3{box.m[12], box.m[13], box.m[14]};
        const core::math::vec3 x_axis{box.m[0], box.m[1], box.m[2]};
        const core::math::vec3 y_axis{box.m[4], box.m[5], box.m[6]};
        const core::math::vec3 z_axis{box.m[8], box.m[9], box.m[10]};
        result.size =
            core::math::vec3{core::math::length(x_axis), core::math::length(y_axis), core::math::length(z_axis)};
        core::math::vec3 x = unit_column(box, 0, core::math::vec3{1.0f, 0.0f, 0.0f});
        const core::math::vec3 y = unit_column(box, 1, core::math::vec3{0.0f, 1.0f, 0.0f});
        const core::math::vec3 z = unit_column(box, 2, core::math::vec3{0.0f, 0.0f, 1.0f});
        // A box has no handedness: a mirrored matrix is the same box turned the other way about x.
        if (core::math::dot(core::math::cross(x, y), z) < 0.0f)
        {
            x = -x;
        }
        result.rotation = core::math::normalize(core::math::quat_from_basis(x, y, z));
        return result;
    }

    std::vector<core::math::vec3> volume_probe_positions(const core::math::mat4& node_world,
                                                         const std::array<uint32_t, 3>& counts,
                                                         const core::math::vec3& size)
    {
        const core::math::mat4 place = unscaled(node_world);
        const uint32_t total = counts[0] * counts[1] * counts[2];
        std::vector<core::math::vec3> positions;
        positions.reserve(total);
        for (uint32_t index = 0; index < total; ++index)
        {
            const core::math::vec3 local = assets::irradiance_probe_position(counts, size, index);
            const core::math::vec4 world = place * core::math::vec4{local.x, local.y, local.z, 1.0f};
            positions.emplace_back(world.x, world.y, world.z);
        }
        return positions;
    }
} // namespace editor
