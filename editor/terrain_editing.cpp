// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <editor/terrain_editing.hpp>

#include <algorithm>
#include <cmath>
#include <span>
#include <utility>

#include <core/math/mat4.hpp>
#include <core/math/math.hpp>
#include <editor/scene_files.hpp>
#include <runtime/components/terrain_component.hpp>
#include <runtime/engine_services.hpp>
#include <runtime/node.hpp>
#include <runtime/scene.hpp>
#include <runtime/scene_manager.hpp>

namespace editor
{
    namespace
    {
        namespace math = core::math;

        math::vec3 transform_point(const math::mat4& m, const math::vec3& p)
        {
            const math::vec4 placed = m * math::vec4{p.x, p.y, p.z, 1.0f};
            return math::vec3{placed.x, placed.y, placed.z};
        }

        math::vec3 transform_direction(const math::mat4& m, const math::vec3& d)
        {
            const math::vec4 placed = m * math::vec4{d.x, d.y, d.z, 0.0f};
            return math::vec3{placed.x, placed.y, placed.z};
        }

        // The part [t_min, t_max] of the ray origin + t * direction inside the
        // box [low, high]; false when it misses the box.
        bool clip_to_box(const math::vec3& origin,
                         const math::vec3& direction,
                         const math::vec3& low,
                         const math::vec3& high,
                         float& t_min,
                         float& t_max)
        {
            const float o[3] = {origin.x, origin.y, origin.z};
            const float d[3] = {direction.x, direction.y, direction.z};
            const float lo[3] = {low.x, low.y, low.z};
            const float hi[3] = {high.x, high.y, high.z};
            for (int axis = 0; axis < 3; ++axis)
            {
                if (std::fabs(d[axis]) < 1.0e-12f)
                {
                    if (o[axis] < lo[axis] || o[axis] > hi[axis])
                    {
                        return false;
                    }
                    continue;
                }
                float near_t = (lo[axis] - o[axis]) / d[axis];
                float far_t = (hi[axis] - o[axis]) / d[axis];
                if (near_t > far_t)
                {
                    std::swap(near_t, far_t);
                }
                t_min = std::max(t_min, near_t);
                t_max = std::min(t_max, far_t);
                if (t_min > t_max)
                {
                    return false;
                }
            }
            return true;
        }

        std::size_t area(const assets::terrain_rect& rect)
        {
            return rect.empty() ? std::size_t{0}
                                : static_cast<std::size_t>(rect.max_x - rect.min_x) * (rect.max_y - rect.min_y);
        }

        std::string name_of(const runtime::node& owner)
        {
            return owner.name().empty() ? std::string{"terrain"} : std::string{owner.name().view()};
        }

        class terrain_command final : public command
        {
        public:
            terrain_command(runtime::node& owner, std::string label, terrain_region before, terrain_region after)
                : m_owner{owner.handle()}, m_label{std::move(label)}, m_before{std::move(before)},
                  m_after{std::move(after)}
            {
            }

            std::string label() const override
            {
                return m_label;
            }

            bool apply() override
            {
                return write(m_after);
            }

            bool revert() override
            {
                return write(m_before);
            }

        private:
            bool write(const terrain_region& region)
            {
                runtime::node* owner = m_owner.get();
                auto* terrain = owner != nullptr ? owner->get_component<runtime::terrain_component>() : nullptr;
                return terrain != nullptr &&
                       terrain->write_maps(region.samples, region.heights, region.texels, region.splat);
            }

            runtime::node_handle m_owner;
            std::string m_label;
            terrain_region m_before;
            terrain_region m_after;
        };
    } // namespace

    const char* terrain_brush_mode_label(assets::terrain_brush_mode mode) noexcept
    {
        switch (mode)
        {
        case assets::terrain_brush_mode::raise:
            return "Raise";
        case assets::terrain_brush_mode::lower:
            return "Lower";
        case assets::terrain_brush_mode::smooth:
            return "Smooth";
        case assets::terrain_brush_mode::flatten:
            return "Flatten";
        case assets::terrain_brush_mode::paint:
            return "Paint";
        case assets::terrain_brush_mode::hole:
            return "Hole";
        }
        return "Brush";
    }

    std::optional<math::vec3> pick_terrain(const runtime::terrain_component& terrain,
                                           const runtime::node& owner,
                                           const math::ray& ray,
                                           float max_distance)
    {
        const assets::terrain_heightfield field = terrain.heightfield();
        if (!field.valid() || max_distance <= 0.0f)
        {
            return std::nullopt;
        }
        // In the terrain's space the ray keeps its parameter: a point at t in
        // the world is the point at t here.
        const math::mat4 world = owner.world_matrix();
        const math::mat4 to_local = math::inverse(world);
        const math::vec3 origin = transform_point(to_local, ray.origin);
        const math::vec3 direction = transform_direction(to_local, ray.direction);
        const float half = field.size * 0.5f;
        const float low = std::min(0.0f, field.height_scale);
        const float high = std::max(0.0f, field.height_scale);
        float t_min = 0.0f;
        float t_max = max_distance;
        if (!clip_to_box(origin, direction, math::vec3{-half, -half, low}, math::vec3{half, half, high}, t_min, t_max))
        {
            return std::nullopt;
        }

        const auto below = [&](float t)
        {
            const math::vec3 p = origin + direction * t;
            return p.z <= field.height(p.x, p.y);
        };
        if (below(t_min))
        {
            // The ray starts under the surface: no crossing to find.
            return std::nullopt;
        }
        // Half a cell along the ground per step.
        const float length = math::length(direction);
        const float step = length > 0.0f ? field.spacing() * 0.5f / length : t_max - t_min;
        const auto steps = static_cast<uint64_t>(std::ceil((t_max - t_min) / std::max(step, 1.0e-6f)));
        float previous = t_min;
        for (uint64_t i = 1; i <= steps; ++i)
        {
            const float t = std::min(t_min + static_cast<float>(i) * step, t_max);
            if (!below(t))
            {
                previous = t;
                continue;
            }
            float above = previous;
            float under = t;
            for (int halving = 0; halving < 24; ++halving)
            {
                const float middle = (above + under) * 0.5f;
                (below(middle) ? under : above) = middle;
            }
            const math::vec3 local = origin + direction * under;
            if (terrain.is_hole(local.x, local.y))
            {
                return std::nullopt;
            }
            return transform_point(world, math::vec3{local.x, local.y, field.height(local.x, local.y)});
        }
        return std::nullopt;
    }

    terrain_region read_terrain_region(const assets::heightmap& heights,
                                       const assets::image& splat,
                                       const assets::terrain_rect& samples,
                                       const assets::terrain_rect& texels)
    {
        terrain_region region;
        region.samples = samples;
        region.texels = texels;
        region.heights.reserve(area(samples));
        for (uint32_t row = samples.min_y; row < samples.max_y && !samples.empty(); ++row)
        {
            for (uint32_t column = samples.min_x; column < samples.max_x; ++column)
            {
                region.heights.push_back(heights.at(column, row));
            }
        }
        region.splat.reserve(area(texels));
        const bool has_splat = splat.get_pixels() != nullptr;
        for (uint32_t y = texels.min_y; y < texels.max_y && !texels.empty(); ++y)
        {
            for (uint32_t x = texels.min_x; x < texels.max_x; ++x)
            {
                const bool inside = has_splat && x < splat.get_width() && y < splat.get_height();
                region.splat.push_back(inside ? splat.get_pixel(x, y) : assets::terrain_even_weights);
            }
        }
        return region;
    }

    std::unique_ptr<command>
    make_terrain_command(runtime::node& owner, std::string label, terrain_region before, terrain_region after)
    {
        return std::make_unique<terrain_command>(owner, std::move(label), std::move(before), std::move(after));
    }

    terrain_stroke::terrain_stroke(const runtime::terrain_component& terrain)
        : m_heights{terrain.heightmap()}, m_splat{terrain.splat_map()}
    {
    }

    bool terrain_stroke::dab(runtime::terrain_component& terrain,
                             const runtime::node& owner,
                             const math::vec3& centre,
                             const terrain_tool_settings& settings)
    {
        if (m_last.has_value())
        {
            const float spacing = std::max(settings.spacing, 0.0f) * settings.brush.radius;
            if (math::length(centre - *m_last) < spacing)
            {
                return false;
            }
        }
        else
        {
            m_level = centre.z;
        }
        m_last = centre;
        math::vec3 at = centre;
        if (settings.brush.mode == assets::terrain_brush_mode::flatten)
        {
            at.z = m_level;
        }
        const assets::terrain_edit edit = terrain.apply_brush(owner, at, settings.brush);
        m_samples.merge(edit.samples);
        m_texels.merge(edit.texels);
        return edit.changed();
    }

    std::unique_ptr<command>
    terrain_stroke::finish(runtime::node& owner, const runtime::terrain_component& terrain, std::string label) const
    {
        if (!changed())
        {
            return nullptr;
        }
        terrain_region before = read_terrain_region(m_heights, m_splat, m_samples, m_texels);
        terrain_region after = read_terrain_region(terrain.heightmap(), terrain.splat_map(), m_samples, m_texels);
        return make_terrain_command(owner, std::move(label), std::move(before), std::move(after));
    }

    terrain_save_report save_terrains(runtime::scene_manager& scenes, const runtime::scene* editor_scene)
    {
        terrain_save_report report;
        for (runtime::scene* scene : project_scenes(scenes, editor_scene))
        {
            scene->each<runtime::terrain_component>(
                [&report](runtime::node& owner, runtime::terrain_component& terrain)
                {
                    if (!terrain.modified())
                    {
                        return;
                    }
                    std::string error;
                    if (terrain.save(runtime::services_of(owner), &error))
                    {
                        ++report.saved;
                    }
                    else
                    {
                        report.errors.push_back(name_of(owner) + ": " + error);
                    }
                });
        }
        return report;
    }
} // namespace editor
