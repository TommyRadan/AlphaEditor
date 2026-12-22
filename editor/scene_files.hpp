// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file scene_files.hpp
 * @brief The scenes the editor edits and the files they save to: which
 *        loaded scenes belong to the project, saving them, converting one
 *        between one file and one file per object, and opening or starting
 *        a scene in their place.
 *
 * Device-free and ImGui-free: the unit tests save, open and reload scenes
 * with no engine.
 */

#pragma once

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <assets/scene_objects.hpp>
#include <core/guid.hpp>
#include <runtime/node_handle.hpp>
#include <runtime/scene_serializer.hpp>

namespace assets
{
    struct asset_database;
} // namespace assets

namespace runtime
{
    struct node;
    struct scene;
    struct scene_manager;
} // namespace runtime

namespace editor
{
    /**
     * @brief The loaded scenes the editor saves: every one but the
     *        persistent scene (what the game modules build in code, which is
     *        not a scene file) and @p editor_scene (the editor's own), in
     *        load order.
     */
    std::vector<runtime::scene*> project_scenes(runtime::scene_manager& scenes, const runtime::scene* editor_scene);

    /** @brief What @ref save_project_scenes did. */
    struct save_report
    {
        /** @brief The files written, as given to the VFS. */
        std::vector<std::filesystem::path> saved;
        /** @brief The scenes that could not be written (the error is logged). */
        std::size_t failed{0};
    };

    /**
     * @brief Saves every scene @ref project_scenes lists to the file it was
     *        loaded from, or to @c scenes/<name>.scene.json under the content
     *        root (@c runtime::default_scene_path), and makes that file the
     *        scene's source.
     *
     * Each scene is written in its own form (@c runtime::save_scene): a
     * scene of one file per object rewrites only the object files whose
     * text changed and deletes those of the objects removed, so a save
     * touches no file of an object nobody edited. The scenes in @p held are
     * left as their files are.
     */
    save_report save_project_scenes(runtime::scene_manager& scenes,
                                    const runtime::scene* editor_scene,
                                    const std::vector<const runtime::scene*>& held = {});

    /**
     * @brief Saves @p scene to @p path, in its own form as
     *        @ref save_project_scenes does, and makes it the scene's source,
     *        so the next save writes there too; false, with the error logged,
     *        when it cannot be written.
     */
    bool save_scene_as(runtime::scene& scene, const std::filesystem::path& path);

    /** @brief What a save writes of a top-level node of a scene, with its subtree: a snapshot, good without it. */
    struct saved_object
    {
        runtime::node_handle object;
        /** @brief Its own GUID or, for a node that has none until it is saved, a new one. */
        core::guid id;
        /** @brief A scene of it alone (@c runtime::save_subtree), as text. */
        std::string text;
    };

    /** @brief The top-level nodes of @p scene as a save writes them, in order: all but the transient ones. */
    std::vector<saved_object> saved_objects_of(runtime::scene& scene);

    /**
     * @brief The object file (assets/scene_objects.hpp) that holds an object
     *        saved as @p text under @p id, the @p order th of its scene.
     */
    assets::scene_object_source object_file_of(const core::guid& id, std::string_view text, std::size_t order);

    /** @brief A top-level node of a scene and the object file it saves to. */
    struct object_file
    {
        runtime::node* object{nullptr};
        assets::scene_object_source file;
    };

    /**
     * @brief The object files (assets/scene_objects.hpp) that hold @p scene
     *        saved as one file per object, in order, without writing any: one
     *        for each top-level node but the transient ones, under its own
     *        GUID or, for a node that has none until it is saved, a new one.
     */
    std::vector<object_file> object_files_of(runtime::scene& scene);

    /**
     * @brief @p path as the content under @p content_root names it: from the
     *        root, with forward slashes. A relative path is taken to be one
     *        already; empty for an absolute one outside the root.
     */
    std::string content_name_of(const std::filesystem::path& content_root, const std::filesystem::path& path);

    /**
     * @brief Partitions every world of @p database's content edited as one
     *        whose objects scene is among @p saved (paths as the content
     *        names them, or absolute paths under its root), writing its
     *        cells and the world file again
     *        (assets/world_partition.hpp), so the world streams what was
     *        just saved; returns the worlds partitioned, by path. Why a
     *        world could not be is logged and, for the user to read, added
     *        to @p problems when it is not null: until it is put right the
     *        world streams what was saved before. The worlds in @p done, by
     *        path, are left out.
     */
    std::vector<std::string> partition_worlds_of(const assets::asset_database& database,
                                                 const std::vector<std::filesystem::path>& saved,
                                                 const std::vector<std::string>& done = {},
                                                 std::vector<std::string>* problems = nullptr);

    /**
     * @brief @c assets::partition_world_file of the world @p world, a path
     *        as the content under @p content_root names it; false, with why
     *        in @p error, also when a file system error it does not expect
     *        ends it early.
     */
    bool partition_world(const std::filesystem::path& content_root, const std::string& world, std::string& error);

    /**
     * @brief Saves @p scene to the file it saves to (as
     *        @ref save_project_scenes names it) in the form @p layout, which
     *        becomes the scene's, and makes that file the scene's source:
     *        split, the scene file and one object file per top-level node
     *        in the directory beside it; whole, one file holding every node,
     *        with the object files deleted and their directory too once it
     *        is empty (@c runtime::save_scene, runtime/scene_serializer.hpp).
     * @return The scene file written, or @c std::nullopt (with the error
     *         logged) when it cannot be written.
     */
    std::optional<std::filesystem::path>
    convert_scene(runtime::scene_manager& scenes, runtime::scene& scene, runtime::scene_layout layout);

    /**
     * @brief Opens the scene file @p path as the active scene in place of the
     *        project scenes loaded now (@ref project_scenes), which are
     *        unloaded; the persistent scene and @p editor_scene stay.
     * @return The scene, or @c nullptr (with the error logged, and nothing
     *         unloaded) when the file cannot be loaded.
     */
    runtime::scene*
    open_scene(runtime::scene_manager& scenes, const std::filesystem::path& path, const runtime::scene* editor_scene);

    /**
     * @brief Starts an empty scene named @p name as the active scene in place
     *        of the project scenes loaded now, as @ref open_scene does; it
     *        saves to @c scenes/<name>.scene.json until saved elsewhere.
     */
    runtime::scene&
    new_scene(runtime::scene_manager& scenes, const std::string& name, const runtime::scene* editor_scene);
} // namespace editor
