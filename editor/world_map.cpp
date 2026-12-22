// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <editor/world_map.hpp>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <utility>

#include <core/os/os.hpp>
#include <core/vfs/vfs.hpp>
#include <runtime/world_streaming.hpp>

namespace editor
{
    namespace
    {
        map_point ground_min(const assets::world_cell& cell)
        {
            return {std::min(cell.min.x, cell.max.x), std::min(cell.min.y, cell.max.y)};
        }

        map_point ground_max(const assets::world_cell& cell)
        {
            return {std::max(cell.min.x, cell.max.x), std::max(cell.min.y, cell.max.y)};
        }
    } // namespace

    world_map::world_map(const assets::world_layout& layout)
    {
        const std::vector<assets::world_grid> grids = assets::resolved_grids(layout);
        m_grids.reserve(grids.size());
        for (const assets::world_grid& grid : grids)
        {
            m_grids.push_back(map_grid{.name = grid.name,
                                       .cell_size = grid.cell_size,
                                       .loading_range = grid.loading_range,
                                       .activation_range = grid.activation_range});
        }
        m_cells.reserve(layout.cells.size());
        bool first = true;
        for (const assets::world_cell& cell : layout.cells)
        {
            map_cell made{.name = cell.name,
                          .scene = cell.scene,
                          .grid = assets::grid_index(grids, cell).value_or(0),
                          .min = ground_min(cell),
                          .max = ground_max(cell)};
            if (first)
            {
                m_min = made.min;
                m_max = made.max;
                first = false;
            }
            m_min = {std::min(m_min.x, made.min.x), std::min(m_min.y, made.min.y)};
            m_max = {std::max(m_max.x, made.max.x), std::max(m_max.y, made.max.y)};
            m_cells.push_back(std::move(made));
        }

        // A cell's size by its grid, and its own extent, which breaks a tie.
        const auto rank = [this](std::size_t index)
        {
            const map_cell& cell = m_cells[index];
            const double extent = std::max(cell.max.x - cell.min.x, cell.max.y - cell.min.y);
            const double cell_size = m_grids[cell.grid].cell_size;
            return std::pair{cell_size > 0.0 ? cell_size : extent, extent};
        };
        m_finest_first.resize(m_cells.size());
        std::iota(m_finest_first.begin(), m_finest_first.end(), std::size_t{0});
        std::stable_sort(m_finest_first.begin(),
                         m_finest_first.end(),
                         [&rank](std::size_t a, std::size_t b) { return rank(a) < rank(b); });
    }

    void world_map::set_states(std::span<const runtime::cell_status> statuses)
    {
        if (statuses.size() != m_cells.size())
        {
            clear_states();
            return;
        }
        for (std::size_t i = 0; i < m_cells.size(); ++i)
        {
            m_cells[i].state = map_state_of(statuses[i]);
            // The streamer keeps a cell's HLOD a loaded scene while it draws it, and swaps it out as the cell comes in.
            m_cells[i].hlod_shown =
                statuses[i].hlod == runtime::cell_state::loaded && statuses[i].state != runtime::cell_state::activated;
        }
    }

    bool world_map::same_cells(const assets::world_layout& layout) const noexcept
    {
        if (layout.cells.size() != m_cells.size())
        {
            return false;
        }
        for (std::size_t i = 0; i < m_cells.size(); ++i)
        {
            const assets::world_cell& cell = layout.cells[i];
            const map_point min = ground_min(cell);
            const map_point max = ground_max(cell);
            // The names alone match between worlds cut into the same squares; the scenes tell the worlds apart, and the
            // boxes a world partitioned again after an object moved.
            if (cell.name != m_cells[i].name || cell.scene != m_cells[i].scene || min.x != m_cells[i].min.x ||
                min.y != m_cells[i].min.y || max.x != m_cells[i].max.x || max.y != m_cells[i].max.y)
            {
                return false;
            }
        }
        return true;
    }

    void world_map::clear_states()
    {
        for (map_cell& cell : m_cells)
        {
            cell.state = map_cell_state::unloaded;
            cell.hlod_shown = false;
        }
    }

    std::optional<std::size_t> world_map::pick(map_point point, std::optional<std::size_t> grid) const
    {
        const auto found = std::find_if(m_finest_first.begin(),
                                        m_finest_first.end(),
                                        [&](std::size_t index)
                                        {
                                            const map_cell& cell = m_cells[index];
                                            return (!grid.has_value() || cell.grid == *grid) && point.x >= cell.min.x &&
                                                   point.x <= cell.max.x && point.y >= cell.min.y &&
                                                   point.y <= cell.max.y;
                                        });
        return found != m_finest_first.end() ? std::optional<std::size_t>{*found} : std::nullopt;
    }

    std::optional<std::size_t> world_map::find_cell(std::string_view name) const
    {
        const auto found =
            std::find_if(m_cells.begin(), m_cells.end(), [name](const map_cell& cell) { return cell.name == name; });
        return found != m_cells.end()
                   ? std::optional<std::size_t>{static_cast<std::size_t>(std::distance(m_cells.begin(), found))}
                   : std::nullopt;
    }

    double world_map::loading_reach(const map_source& source, std::size_t grid) const
    {
        if (grid < m_grids.size() && m_grids[grid].loading_range > 0.0)
        {
            return m_grids[grid].loading_range;
        }
        return source.radius;
    }

    double world_map::activation_reach(const map_source& source, std::size_t grid) const
    {
        if (grid < m_grids.size() && m_grids[grid].activation_range > 0.0)
        {
            return m_grids[grid].activation_range;
        }
        if (source.activation_radius >= 0.0)
        {
            return std::min(source.activation_radius, loading_reach(source, grid));
        }
        return loading_reach(source, grid);
    }

    std::optional<map_source> camera_source(const assets::world_streaming_settings& settings, map_point position)
    {
        if (settings.camera_radius <= 0.0f)
        {
            return std::nullopt;
        }
        return map_source{.name = "camera",
                          .position = position,
                          .radius = settings.camera_radius,
                          .activation_radius = settings.camera_activation_radius};
    }

    bool world_file::refresh(const std::string& path)
    {
        const std::filesystem::path file = core::os::utf8_path(path);
        // Taken before the read, so a write while the file is read has it read again.
        const std::optional<std::filesystem::file_time_type> written = core::default_vfs().last_write_time(file);
        if (m_path == path && m_written == written)
        {
            return false;
        }
        m_path = path;
        m_written = written;
        m_layout.reset();
        m_problem.clear();
        std::string text;
        std::string problem;
        if (!core::default_vfs().read_text_file(file, text, &problem))
        {
            m_problem = path + " cannot be read: " + problem;
            return true;
        }
        m_layout = assets::parse_world_layout(text, &problem);
        if (!m_layout)
        {
            m_problem = path + " is not a world: " + problem;
        }
        return true;
    }

    map_cell_state map_state_of(const runtime::cell_status& status) noexcept
    {
        switch (status.state)
        {
        case runtime::cell_state::reading:
        case runtime::cell_state::parsing:
        case runtime::cell_state::ready:
            return map_cell_state::pending;
        case runtime::cell_state::loaded:
            return map_cell_state::loaded;
        case runtime::cell_state::activated:
            return map_cell_state::activated;
        case runtime::cell_state::failed:
            return map_cell_state::failed;
        case runtime::cell_state::unloaded:
            break;
        }
        return map_cell_state::unloaded;
    }

    const char* to_string(map_cell_state state) noexcept
    {
        switch (state)
        {
        case map_cell_state::pending:
            return "loading";
        case map_cell_state::loaded:
            return "loaded";
        case map_cell_state::activated:
            return "activated";
        case map_cell_state::failed:
            return "failed";
        case map_cell_state::unloaded:
            break;
        }
        return "unloaded";
    }

    map_point map_view::to_canvas(map_point point, double width, double height) const noexcept
    {
        return {width * 0.5 + (point.x - centre.x) * scale, height * 0.5 - (point.y - centre.y) * scale};
    }

    map_point map_view::to_map(map_point canvas, double width, double height) const noexcept
    {
        return {centre.x + (canvas.x - width * 0.5) / scale, centre.y - (canvas.y - height * 0.5) / scale};
    }

    void map_view::zoom_about(map_point canvas, double factor, double width, double height) noexcept
    {
        const map_point anchor = to_map(canvas, width, height);
        scale = std::clamp(scale * factor, min_scale, max_scale);
        // Put the anchor back under the canvas point.
        centre.x = anchor.x - (canvas.x - width * 0.5) / scale;
        centre.y = anchor.y + (canvas.y - height * 0.5) / scale;
    }

    map_view fit_view(const world_map& map, double width, double height, double margin)
    {
        map_view view;
        if (map.empty())
        {
            return view;
        }
        const map_point min = map.bounds_min();
        const map_point max = map.bounds_max();
        view.centre = {(min.x + max.x) * 0.5, (min.y + max.y) * 0.5};
        const double span_x = std::max(max.x - min.x, 1e-3);
        const double span_y = std::max(max.y - min.y, 1e-3);
        const double usable_x = std::max(width - 2.0 * margin, 1.0);
        const double usable_y = std::max(height - 2.0 * margin, 1.0);
        view.scale =
            std::clamp(std::min(usable_x / span_x, usable_y / span_y), map_view::min_scale, map_view::max_scale);
        return view;
    }
} // namespace editor
