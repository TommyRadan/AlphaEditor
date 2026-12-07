// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file terrain_editing.hpp
 * @brief The Terrain panel's model: finding the point of a terrain under the
 *        mouse, a stroke of a brush across it (the dabs applied while the
 *        button is held) and the undoable command it becomes, and writing
 *        the edited maps back to their files with the document.
 *
 * The brushes themselves are the engine's (@c assets::terrain_brush, applied
 * by @c runtime::terrain_component::apply_brush, which rebuilds the tiles and
 * the collider region a dab reaches). Device-free and ImGui-free: it compiles
 * in every configuration and the unit tests drive it on a terrain of their
 * own.
 */

#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <assets/image.hpp>
#include <assets/terrain.hpp>
#include <assets/terrain_edit.hpp>
#include <core/math/ray.hpp>
#include <core/math/vec3.hpp>
#include <editor/command_stack.hpp>
#include <runtime/node_handle.hpp>

namespace runtime
{
    struct node;
    struct scene;
    struct scene_manager;
    struct terrain_component;
} // namespace runtime

namespace editor
{
    /** @brief The Terrain panel's brush: the engine's brush and how far apart a stroke lays its dabs. */
    struct terrain_tool_settings
    {
        assets::terrain_brush brush{};

        /**
         * @brief The distance between two dabs of a stroke, as a part of the
         *        brush's radius: a dab is laid once the mouse has moved that
         *        far over the surface since the last one.
         */
        float spacing{0.25f};
    };

    /** @brief The label of @p mode in the panel and on its strokes' commands ("Raise", "Paint", ...). */
    const char* terrain_brush_mode_label(assets::terrain_brush_mode mode) noexcept;

    /**
     * @brief Where @p ray, in the world, first meets the surface of
     *        @p terrain, placed by @p owner, within @p max_distance along
     *        it (in units of the ray's direction); nothing when it misses
     *        the terrain or goes down a hole.
     *
     * It steps along the ray through the terrain's box half a heightmap cell
     * at a time and refines the crossing by bisection, so it may step over a
     * ridge thinner than half a cell seen edge on.
     */
    std::optional<core::math::vec3> pick_terrain(const runtime::terrain_component& terrain,
                                                 const runtime::node& owner,
                                                 const core::math::ray& ray,
                                                 float max_distance);

    /**
     * @brief A rectangle of a terrain's heightmap samples and one of its splat
     *        map texels with their values, row by row: what a stroke changed,
     *        as it was or as it became.
     */
    struct terrain_region
    {
        assets::terrain_rect samples;
        std::vector<uint16_t> heights;
        assets::terrain_rect texels;
        std::vector<assets::color> splat;
    };

    /**
     * @brief The values of @p heights in @p samples and of @p splat in
     *        @p texels; a texel of a splat map smaller than @p texels (or of
     *        none) reads as @c assets::terrain_even_weights, which a terrain
     *        draws where it has no splat map.
     */
    terrain_region read_terrain_region(const assets::heightmap& heights,
                                       const assets::image& splat,
                                       const assets::terrain_rect& samples,
                                       const assets::terrain_rect& texels);

    /**
     * @brief The command that writes @p after into the maps of the terrain
     *        on @p owner, and @p before back on an undo
     *        (@c runtime::terrain_component::write_maps), labelled @p label;
     *        it fails when the node or its terrain is gone, or its maps are
     *        no longer the size the regions fit.
     */
    std::unique_ptr<command>
    make_terrain_command(runtime::node& owner, std::string label, terrain_region before, terrain_region after);

    /**
     * @brief One stroke of a brush across a terrain: the dabs laid while the
     *        mouse button is held, and the rectangles of samples and texels
     *        they changed, which become one undoable command when it ends.
     */
    class terrain_stroke
    {
    public:
        /** @brief Starts a stroke on @p terrain, keeping a copy of its maps to undo it by. */
        explicit terrain_stroke(const runtime::terrain_component& terrain);

        /**
         * @brief Lays a dab of @p settings at @p centre, a point of the
         *        surface in the world, on @p terrain placed by @p owner,
         *        unless the last dab lies closer than the spacing; a
         *        flatten levels every dab at the height of the stroke's
         *        first.
         *
         * @return whether it laid a dab that changed a map.
         */
        bool dab(runtime::terrain_component& terrain,
                 const runtime::node& owner,
                 const core::math::vec3& centre,
                 const terrain_tool_settings& settings);

        /** @brief Whether a dab changed a map. */
        bool changed() const noexcept
        {
            return !m_samples.empty() || !m_texels.empty();
        }

        /** @brief The samples the dabs changed. */
        const assets::terrain_rect& samples() const noexcept
        {
            return m_samples;
        }

        /** @brief The texels the dabs changed. */
        const assets::terrain_rect& texels() const noexcept
        {
            return m_texels;
        }

        /**
         * @brief The command that undoes and redoes the stroke on @p terrain,
         *        the component on @p owner, which the dabs have applied
         *        already (@c command_stack::record), labelled @p label; null
         *        when the stroke changed nothing.
         */
        std::unique_ptr<command>
        finish(runtime::node& owner, const runtime::terrain_component& terrain, std::string label) const;

    private:
        assets::heightmap m_heights;
        assets::image m_splat;
        assets::terrain_rect m_samples;
        assets::terrain_rect m_texels;
        std::optional<core::math::vec3> m_last;
        float m_level{0.0f};
    };

    /** @brief What @ref save_terrains did. */
    struct terrain_save_report
    {
        /** @brief The terrains whose edited maps were written. */
        std::size_t saved{0};
        /** @brief Why each terrain that could not be written was not, with its node's name. */
        std::vector<std::string> errors;
    };

    /**
     * @brief Writes back the edited maps of every terrain in @p scenes'
     *        project scenes (every loaded scene but the persistent one and
     *        @p editor_scene) to their files
     *        (@c runtime::terrain_component::save, a GUID looked up in the
     *        asset database of the engine the node's scene belongs to); a
     *        terrain nothing edited is left alone.
     */
    terrain_save_report save_terrains(runtime::scene_manager& scenes, const runtime::scene* editor_scene);
} // namespace editor
