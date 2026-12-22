// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file hlod_preview.hpp
 * @brief The preview of a world cell's HLOD: built on demand from the open
 *        scene's objects as the cook builds it from the saved ones, and
 *        kept while the cell's objects stay as they were
 *        (@ref editor::hlod_preview).
 *
 * The cook sorts a world's objects into cells (assets/world_partition.hpp),
 * joins each cell's into one scene and builds its HLOD from that
 * (assets/hlod_build.hpp). The preview takes the same steps for one cell,
 * from a snapshot of the objects taken on the main thread
 * (@ref editor::hlod_source), so the job that builds it touches no scene and
 * no asset database, and needs nothing of the editor to be there when it
 * ends.
 *
 * Device-free and ImGui-free: the unit tests drive it on scenes with no
 * engine, running the jobs themselves. The World panel (@c world_panel.cpp)
 * draws what it gives.
 */

#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include <assets/hlod_build.hpp>
#include <assets/world_layout.hpp>
#include <core/guid.hpp>
#include <core/math/aabb.hpp>
#include <editor/scene_files.hpp>
#include <runtime/node_handle.hpp>

namespace assets
{
    struct asset_database;
} // namespace assets

namespace runtime
{
    struct node;
    struct scene;
} // namespace runtime

namespace editor
{
    class hidden_nodes;

    /**
     * @brief Where the files of the content are, as the asset database had
     *        them: for a job, which reads them while the database is
     *        scanned again.
     */
    struct content_files
    {
        std::filesystem::path root;
        /** @brief Each asset's path by its GUID. */
        std::unordered_map<core::guid, std::string> paths;
        /** @brief The native files of the assets not under @ref root, by path: the engine's own content. */
        std::map<std::string, std::filesystem::path> elsewhere;

        /** @brief Where the asset @p guid names is now, or @p path when there is none. */
        std::string current_path(const std::string& path, const std::string& guid) const;

        /** @brief The native file of the asset at @p path. */
        std::filesystem::path file_of(const std::string& path) const;
    };

    content_files content_files_of(const assets::asset_database& database);

    /** @brief A cell to build the HLOD of, and all it is built from. */
    struct hlod_source
    {
        std::string cell;
        /** @brief The scene of the objects, by the path the world names it by. */
        std::string scene;
        /**
         * @brief The world as edited: its grids and data layers sort the
         *        objects into cells, the cell among them. For one written
         *        cell by cell (no @c objects) the objects are the cell's.
         */
        assets::world_layout layout;
        std::vector<saved_object> objects;
        /**
         * @brief The boxes of the meshes the scene draws, by reference, so
         *        that sorting the objects loads no model.
         */
        std::map<std::string, core::math::aabb> mesh_bounds;
        content_files files;
    };

    /**
     * @brief The source of the HLOD of @p cell, a cell of the world
     *        @p layout, from the open scene of its objects, with the nodes
     *        in @p hidden shown first.
     */
    hlod_source make_hlod_source(runtime::scene& objects,
                                 hidden_nodes& hidden,
                                 assets::world_layout layout,
                                 const assets::world_cell& cell,
                                 content_files files);

    /** @brief What @ref build_hlod made of a source. */
    struct hlod_result
    {
        /** @brief None when the cook would make none either, or could not: @ref problem says why. */
        std::optional<assets::cell_hlod> hlod;
        std::string problem;
        /**
         * @brief The objects in the cell, indices into the source's: those
         *        of data layers too, which the HLOD does not show and which
         *        are out while it is drawn.
         */
        std::vector<std::size_t> members;
        /** @brief Those of @ref members that other cells hold a part of too: a streamed terrain, a foliage layer. */
        std::vector<std::size_t> shared;
        /** @brief The files read, and when each was last written; none for one that is not there. */
        std::map<std::filesystem::path, std::optional<std::filesystem::file_time_type>> files;
    };

    /**
     * @brief Builds the HLOD of @p source's cell as the cook does, with the
     *        cook's settings; for a job. Once @p cancelled is set it loads
     *        nothing more, and what it gives is of no use.
     */
    hlod_result build_hlod(const hlod_source& source, const std::atomic<bool>& cancelled);

    /** @brief What the World panel says of the HLOD shown. */
    struct hlod_summary
    {
        std::size_t triangles{0};
        /** @brief The triangles of the meshes it stands in for. */
        std::size_t source_triangles{0};
        /** @brief How many objects are hidden for it. */
        std::size_t objects{0};
        /** @brief The names of the objects hidden for it that reach into other cells. */
        std::vector<std::string> shared;
    };

    /**
     * @brief One cell's HLOD, from the asking for it until it is turned off
     *        or the cell's objects change.
     *
     * @ref build takes the snapshot and hands the building to a job;
     * @ref update, called each frame, takes the result and drops the
     * preview, built or building, once the objects it is of are no longer
     * as they were. It shows no HLOD whose cell changed while it was
     * building.
     *
     * The job shares nothing with the preview but its source, which no one
     * writes, and its result, which the preview reads once the job says it
     * is done. One that is no longer wanted (@ref turn_off, or the end of the
     * preview) is told so and left to end by itself.
     */
    class hlod_preview
    {
    public:
        enum class stage : std::uint8_t
        {
            off,
            building,
            shown, ///< the cell's objects are hidden for its HLOD
        };

        /** @brief Runs a job some time, on some thread: @c core::job_pool::dispatch. */
        using dispatcher = std::function<void(std::function<void()>)>;

        hlod_preview() = default;
        ~hlod_preview();

        hlod_preview(const hlod_preview&) = delete;
        hlod_preview& operator=(const hlod_preview&) = delete;
        hlod_preview(hlod_preview&&) = delete;
        hlod_preview& operator=(hlod_preview&&) = delete;

        /**
         * @brief Builds the HLOD of @p source, a cell of the world @p world
         *        whose objects are in @p objects, in place of any before.
         *        @p revision is @ref update's.
         */
        void build(std::string world,
                   const runtime::scene& objects,
                   hlod_source source,
                   std::uint64_t revision,
                   const dispatcher& dispatch);

        /**
         * @brief Takes the job's result, and drops the preview when the
         *        cell is no longer what it was built from.
         *
         * The objects are read again only when @p revision, the number of
         * the state the edits are in (@c command_stack::state), is not the
         * one they were last read at, and the files the HLOD was built from
         * looked at then and once a second. @p objects is the open scene
         * @ref scene, @c nullptr once it is closed, and @p layout the world
         * as it is now, @c nullptr where that is not known.
         */
        void update(runtime::scene* objects,
                    const assets::world_layout* layout,
                    std::uint64_t revision,
                    hidden_nodes& hidden);

        /** @brief Ends the preview, @p why for the person editing: empty when they asked for it. */
        void turn_off(std::string why = {});

        stage state() const noexcept
        {
            return m_stage;
        }

        /** @brief The world previewed, by path; empty when off. */
        const std::string& world() const noexcept
        {
            return m_world;
        }

        /** @brief The name of the cell previewed; empty when off. */
        const std::string& cell() const noexcept
        {
            return m_cell;
        }

        /** @brief The scene of the cell's objects, by path; empty when off. */
        const std::string& scene() const noexcept
        {
            return m_scene_path;
        }

        /** @brief Why the last preview ended by itself, or none was made; empty otherwise. */
        const std::string& message() const noexcept
        {
            return m_message;
        }

        /** @brief How long the HLOD has been building. */
        double seconds() const;

        /** @brief The HLOD shown, given once: whoever draws it takes it. */
        std::optional<assets::cell_hlod> take_hlod();

        /** @brief The objects to hide while the HLOD is shown; none otherwise. */
        std::vector<runtime::node*> objects_to_hide() const;

        /** @brief What to say of the HLOD shown. */
        const hlod_summary& summary() const noexcept
        {
            return m_summary;
        }

    private:
        struct job;

        // Shows the HLOD the job built.
        void show();
        // Whether the objects of the cell are no longer those the job was given.
        bool cell_changed(runtime::scene& objects, const assets::world_layout& layout, hidden_nodes& hidden) const;
        // Whether a file the job read was written, made or removed since.
        bool files_changed() const;

        stage m_stage{stage::off};
        std::string m_world;
        std::string m_cell;
        std::string m_scene_path;
        std::string m_message;
        std::shared_ptr<job> m_job;
        // The scene of the objects, to compare alone: it may be gone.
        const runtime::scene* m_scene{nullptr};
        std::uint64_t m_revision{0};
        std::chrono::steady_clock::time_point m_started;
        std::chrono::steady_clock::time_point m_looked;
        hlod_summary m_summary;
    };
} // namespace editor
