// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file scatter_bake.hpp
 * @brief The Inspector's bake of a scatter component's placements
 *        (runtime/components/scatter_component.hpp): the file a bake writes,
 *        the bake itself and the edits that point the component at the file
 *        or back at its rule, as commands of the history.
 *
 * A scatter component evaluates its placement rule over the terrain live,
 * which is the preview the editor shows while the rule, the mask or the
 * terrain change. Baking writes the copies drawn now to
 * `<scene name>.<node name>.scatter` beside the scene's file, through the
 * VFS, and points the component's `baked` field at it, so the scene saves
 * the reference and a shipped level places its copies as they were
 * authored; clearing the bake empties the field, and the rule is evaluated
 * again. Both edits are property commands of the field, so they undo and
 * redo with the rest of the history (an undone bake leaves its file on
 * disk, as an undone save does).
 *
 * Device-free and ImGui-free, so the unit tests check it with no engine;
 * the Inspector (@c inspector_panel.cpp) draws it and has the asset
 * database scan the written file.
 */

#pragma once

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

#include <editor/command_stack.hpp>

namespace runtime
{
    struct node;
    struct scatter_component;
} // namespace runtime

namespace editor
{
    /**
     * @brief The VFS path a bake of the scatter component on the node
     *        @p node_name of the scene @p scene_name writes: the file
     *        `<scene name>.<node name>.scatter` in the directory of
     *        @p scene_file, the scene's file under the content root.
     *
     * A character of either name that would not stand in a file name
     * (a separator, a dot, a space, ...) becomes `_`, and an empty name
     * `scene` or `scatter`.
     */
    std::string
    scatter_bake_path(const std::filesystem::path& scene_file, std::string_view scene_name, std::string_view node_name);

    /** @brief What @ref bake_scatter did. */
    struct scatter_bake_result
    {
        /** @brief The edit that points the component at the written file, to execute; null when the bake failed. */
        std::unique_ptr<command> edit;
        /** @brief Why the bake failed; empty when it succeeded. */
        std::string error;
    };

    /**
     * @brief Writes the placements the scatter component of @p owner draws
     *        now to the file @p path names through the VFS, and makes the
     *        command that sets its `baked` field from the reference it had
     *        to @p path ("Bake <node>"), which the caller executes.
     *
     * The component is left as it was, drawing its rule or its earlier
     * bake, until the command is applied.
     */
    scatter_bake_result bake_scatter(runtime::node& owner, const std::string& path);

    /**
     * @brief The command that empties the `baked` field of the scatter
     *        component of @p owner ("Clear bake of <node>"), so it evaluates
     *        its rule again; null when the node has no scatter component or
     *        it draws no baked placements.
     */
    std::unique_ptr<command> make_clear_scatter_bake_command(runtime::node& owner);

    /**
     * @brief What @p scatter draws, as the Inspector states it: the baked
     *        file it draws its copies from, or that it evaluates its rule
     *        live.
     */
    std::string describe_scatter_state(const runtime::scatter_component& scatter);
} // namespace editor
