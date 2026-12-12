// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file world_map.hpp
 * @brief The World panel's model: a streamed world (@c assets::world_layout)
 *        seen from above, its grids and cells on the ground plane, each cell
 *        with the state the world's streamer gives it, the streaming sources
 *        with their reach, and the view the panel draws it through.
 *
 * The engine's up axis is +Z, so the map is the X-Y plane, a cell the
 * square its box covers there. Picking takes the cell under a point of the
 * finest grid that has one (the smallest cells, drawn over the coarser
 * ones), or of one grid when asked. Device-free and ImGui-free, so the unit
 * tests check it with no engine; the World panel (@c world_panel.cpp) draws
 * it.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <assets/world_layout.hpp>

namespace runtime
{
    struct cell_status;
} // namespace runtime

namespace editor
{
    /** @brief A point on the map: a world position's X and Y, in metres. */
    struct map_point
    {
        double x{0.0};
        double y{0.0};
    };

    /** @brief How a cell stands, as the map colours it. */
    enum class map_cell_state : std::uint8_t
    {
        unloaded,  ///< not in memory, or a world the streamer is not streaming
        pending,   ///< being read, parsed or waiting to be instantiated
        loaded,    ///< in memory, disabled
        activated, ///< in memory, running and drawn
        failed,    ///< its scene could not be read or parsed
    };

    /** @brief One grid of the world, as the map draws its cells and its sources' reach on it. */
    struct map_grid
    {
        std::string name;
        /** @brief The size of its square cells; 0 when its cells follow none. */
        double cell_size{0.0};
        /** @brief How far from a source its cells load; 0 for each source's own radius. */
        double loading_range{0.0};
        /** @brief How far from a source its loaded cells are activated; 0 for each source's own. */
        double activation_range{0.0};
    };

    /** @brief One cell of the world on the map. */
    struct map_cell
    {
        std::string name;
        /** @brief Its scene file, as the world names it; a world's cells' scenes live under that world's own name. */
        std::string scene;
        /** @brief Its grid's index in @ref world_map::grids. */
        std::size_t grid{0};
        /** @brief The corners of the square its box covers on the ground. */
        map_point min;
        map_point max;
        map_cell_state state{map_cell_state::unloaded};
        /** @brief Whether its HLOD is drawn in its place. */
        bool hlod_shown{false};
    };

    /** @brief A streaming source, as the map draws it with its reach. */
    struct map_source
    {
        std::string name;
        map_point position;
        /** @brief How far around it cells load on a grid without a loading range. */
        double radius{0.0};
        /** @brief How far around it cells are activated on a grid without an activation range; negative for all. */
        double activation_radius{-1.0};
    };

    /** @brief A streamed world seen from above; see the file comment. */
    class world_map
    {
    public:
        /** @brief An empty map: no world. */
        world_map() = default;

        /** @brief The map of @p layout: its grids, with their defaults filled in, and its cells, all unloaded. */
        explicit world_map(const assets::world_layout& layout);

        const std::vector<map_grid>& grids() const noexcept
        {
            return m_grids;
        }

        const std::vector<map_cell>& cells() const noexcept
        {
            return m_cells;
        }

        /** @brief Whether the map holds no cell. */
        bool empty() const noexcept
        {
            return m_cells.empty();
        }

        /** @brief The corners of the box around every cell; both zero for an empty map. */
        map_point bounds_min() const noexcept
        {
            return m_min;
        }

        map_point bounds_max() const noexcept
        {
            return m_max;
        }

        /**
         * @brief Takes each cell's state from @p statuses, the streamer's
         *        (@c runtime::world_streamer::cells, in the world's cell
         *        order); every cell is unloaded again when the counts differ,
         *        which is another world's.
         */
        void set_states(std::span<const runtime::cell_status> statuses);

        /**
         * @brief Whether @p layout has the map's cells, in order, by name,
         *        scene and box on the ground: whether the streamer streaming
         *        @p layout streams this world as the map holds it, so its
         *        states are the map's.
         */
        bool same_cells(const assets::world_layout& layout) const noexcept;

        /** @brief Every cell unloaded, its HLOD hidden: the world as edit mode sees it. */
        void clear_states();

        /**
         * @brief The index of the cell under @p point: on @p grid when it is
         *        given, else on the finest grid with a cell there (the one of
         *        the smallest cells, the first of equal ones);
         *        @c std::nullopt when no cell covers it.
         */
        std::optional<std::size_t> pick(map_point point, std::optional<std::size_t> grid = std::nullopt) const;

        /** @brief How far around @p source cells of @p grid load: the grid's range, else the source's radius. */
        double loading_reach(const map_source& source, std::size_t grid) const;

        /**
         * @brief How far around @p source cells of @p grid are activated: the
         *        grid's range, else the source's activation radius, else its
         *        loading reach.
         */
        double activation_reach(const map_source& source, std::size_t grid) const;

    private:
        std::vector<map_grid> m_grids;
        std::vector<map_cell> m_cells;
        map_point m_min;
        map_point m_max;
    };

    /** @brief The state @p status puts a cell in on the map. */
    map_cell_state map_state_of(const runtime::cell_status& status) noexcept;

    /** @brief The name the map shows for @p state. */
    const char* to_string(map_cell_state state) noexcept;

    /**
     * @brief How the World panel looks at the map: the map point at the
     *        middle of the canvas and its scale. North, +Y, is up on the
     *        canvas, whose +Y goes down.
     */
    struct map_view
    {
        map_point centre;
        /** @brief Canvas pixels per metre; always positive. */
        double scale{1.0};

        /** @brief Where @p point lands on a canvas of @p width by @p height pixels, from its top-left corner. */
        map_point to_canvas(map_point point, double width, double height) const noexcept;

        /** @brief The map point under the canvas point @p canvas. */
        map_point to_map(map_point canvas, double width, double height) const noexcept;

        /**
         * @brief Zooms by @p factor about the canvas point @p canvas, which
         *        stays over the same map point; the scale is held to
         *        [@ref min_scale, @ref max_scale].
         */
        void zoom_about(map_point canvas, double factor, double width, double height) noexcept;

        static constexpr double min_scale = 1.0 / 1024.0;
        static constexpr double max_scale = 256.0;
    };

    /**
     * @brief The view that shows the whole of @p map on a canvas of
     *        @p width by @p height pixels with a margin of @p margin pixels
     *        each side; a view of the origin at one pixel a metre for an
     *        empty map.
     */
    map_view fit_view(const world_map& map, double width, double height, double margin = 16.0);
} // namespace editor
