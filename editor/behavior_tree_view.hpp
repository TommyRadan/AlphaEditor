// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file behavior_tree_view.hpp
 * @brief @ref editor::behavior_tree_view, what the Behaviour Tree panel
 *        shows: a tree's structure as rows, each node's live state read
 *        from a running instance, and the blackboard, with the edits the
 *        panel makes to it.
 *
 * The structure comes from the tree asset (assets/behavior_tree.hpp) alone,
 * so a tree opened from its file shows without a running instance; the
 * live state (each node's last status, whether it was reached on the last
 * tick, the active path, the score a utility selector gave each of its
 * children) and the blackboard's values come from a
 * @c runtime::ai::tree_instance (runtime/ai/behavior_tree.hpp), read again
 * each frame while the game runs.
 *
 * Device-free and ImGui-free: the unit tests build views from tree assets
 * and from instances ticked by hand, with no engine.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <assets/behavior_tree.hpp>
#include <runtime/ai/behavior_tree.hpp>
#include <runtime/ai/blackboard.hpp>
#include <runtime/node_handle.hpp>

namespace runtime
{
    struct scene_manager;
} // namespace runtime

namespace editor
{
    /** @brief One node of a tree as the panel lists it, in the depth-first order the tree view draws. */
    struct behavior_tree_row
    {
        /** @brief The node's index in @c assets::behavior_tree::nodes. */
        std::uint32_t node{0};
        /** @brief How deep it nests, the root at 0. */
        int depth{0};
        /** @brief The rows of its children, in order. */
        std::vector<std::size_t> children;
        /** @brief Its type as a tree file names it: @c "selector", @c "task", ... */
        std::string type;
        /** @brief Its name; empty for none. */
        std::string name;
        /**
         * @brief What else makes the node what it is: a leaf's task,
         *        condition or script and its arguments, a decorator's count or
         *        seconds, a parallel's policy; empty for the rest.
         */
        std::string detail;

        /** @brief What it answered the last time it was reached; idle when never, or without an instance. */
        runtime::ai::status status{runtime::ai::status::idle};
        /** @brief Whether it is running: reached on the last tick and answered running. */
        bool running{false};
        /** @brief Whether it was reached on the instance's last tick, so @ref status is from that tick. */
        bool reached{false};
        /** @brief Whether it is on the active path, the running nodes from the root down. */
        bool on_active_path{false};
        /** @brief The tick it was last reached on, 0 for never. */
        std::uint64_t last_tick{0};
        /**
         * @brief What scores it as a child of a utility selector, from the
         *        tree asset: its weight and its considerations' labels
         *        (@c "weight 2: hunger, distance food"); empty for a node no
         *        utility selector holds.
         */
        std::string utility;
        /**
         * @brief The score its utility selector gave it the last time it
         *        scored its children (runtime/ai/utility.hpp); negative for
         *        never, or without an instance.
         */
        float score{-1.0f};
    };

    /** @brief What a blackboard value holds, as the panel edits it. */
    enum class blackboard_kind : std::uint8_t
    {
        nothing,
        boolean,
        number,
        string,
        vector,
        node,
    };

    /** @brief The kind of @p value. */
    blackboard_kind kind_of(const runtime::ai::blackboard_value& value) noexcept;

    /** @brief The kind's name: @c "nothing", @c "boolean", @c "number", @c "string", @c "vector" or @c "node". */
    const char* kind_name(blackboard_kind kind) noexcept;

    /**
     * @brief Whether the panel edits a value of @p kind in place: a boolean,
     *        a number, a string or a vector; a node, which perception and the
     *        tree's tasks set, and nothing are shown as they are.
     */
    bool is_editable(blackboard_kind kind) noexcept;

    /** @brief The value a key of @p kind starts with: false, 0, an empty string, the zero vector, or nothing. */
    runtime::ai::blackboard_value default_value(blackboard_kind kind);

    /** @brief One key of a blackboard and its value. */
    struct blackboard_row
    {
        std::string key;
        runtime::ai::blackboard_value value;
        blackboard_kind kind{blackboard_kind::nothing};
        /** @brief The value as a tool shows it (@c runtime::ai::describe): @c true, @c 3.5, @c "text", ... */
        std::string text;
    };

    /**
     * @brief What the panel shows of one tree: its rows, and, read from an
     *        instance, each node's live state and the blackboard; without an
     *        instance, the blackboard the tree starts from.
     */
    struct behavior_tree_view
    {
        /** @brief Every node reached from the root, depth first, the root first; empty for an empty tree. */
        std::vector<behavior_tree_row> rows;
        /** @brief The row of each node, indexed as @c assets::behavior_tree::nodes; @ref no_row for a node not listed.
         */
        std::vector<std::size_t> row_of_node;
        /** @brief The blackboard's keys in key order: the instance's, or the tree's defaults without one. */
        std::vector<blackboard_row> blackboard;
        /** @brief Whether the live state was read from an instance. */
        bool live{false};
        /** @brief The instance's ticks so far. */
        std::uint64_t ticks{0};
        /** @brief Seconds of game time the instance has ticked. */
        double elapsed_seconds{0.0};
        /** @brief What the root answered on the last tick. */
        runtime::ai::status root_status{runtime::ai::status::idle};
        /** @brief The rows of the active path, from the root down; empty when nothing runs. */
        std::vector<std::size_t> active_path;

        /** @brief @ref row_of_node's value for a node the view does not list. */
        static constexpr std::size_t no_row = static_cast<std::size_t>(-1);
    };

    /**
     * @brief The view of @p tree's structure, every node idle, with the
     *        blackboard the tree starts from. A child index out of range, not
     *        after its parent or of a node listed already is left out, so a
     *        malformed tree built in code still makes a view.
     */
    behavior_tree_view make_view(const assets::behavior_tree& tree);

    /**
     * @brief Reads @p instance's live state into @p view, which
     *        @ref make_view built from the tree @p instance runs: each node's
     *        last status, whether it was reached on the last tick, the active
     *        path, the ticks, and the blackboard's keys and values.
     */
    void read_instance(behavior_tree_view& view, const runtime::ai::tree_instance& instance);

    /** @brief The view of the tree @p instance runs, with its live state (@ref make_view, then @ref read_instance). */
    behavior_tree_view make_view(const runtime::ai::tree_instance& instance);

    /** @brief The label of @p row as the panel and its log name it: its name, or its type without one. */
    const std::string& label_of(const behavior_tree_row& row) noexcept;

    /** @brief @p view's active path by its nodes' labels, from the root down, joined by @c " > "; empty for none. */
    std::string describe_active_path(const behavior_tree_view& view);

    /**
     * @brief What changed from @p before to @p after, two views of one tree,
     *        as lines a log shows: the active path when it changed
     *        (@c "active path: guard > patrol > walk"), and each blackboard key
     *        that was set (@c "mode = \"patrol\""), erased (@c "target erased")
     *        or changed to a value that is neither a number nor a vector (a
     *        number's or a vector's change, a position followed say, is left
     *        out, as one per frame would bury the rest).
     */
    std::vector<std::string> describe_changes(const behavior_tree_view& before, const behavior_tree_view& after);

    /**
     * @brief Writes @p value under @p key of @p board, as the panel's edit
     *        of a value does; false, writing nothing, for an empty key or a
     *        value the key already holds, so an edit that changes nothing
     *        leaves the blackboard's version as it is.
     */
    bool write_blackboard(runtime::ai::blackboard& board, std::string_view key, runtime::ai::blackboard_value value);

    /**
     * @brief Adds @p key to @p board holding the @ref default_value of
     *        @p kind; false, adding nothing, for an empty key or one the
     *        blackboard holds already.
     */
    bool add_blackboard_key(runtime::ai::blackboard& board, std::string_view key, blackboard_kind kind);

    /**
     * @brief Reads the behaviour tree file @p path (a VFS path, as the
     *        Assets panel names an asset) for the panel to show without an
     *        instance; @c std::nullopt, with @p error set, when it cannot be
     *        read or is not a behaviour tree.
     */
    std::optional<assets::behavior_tree> read_behavior_tree(const std::string& path, std::string& error);

    /**
     * @brief Every effectively active node of an enabled scene of @p scenes
     *        carrying a behaviour tree component, scene by scene, as the panel
     *        offers them to pick from: while the standalone editor plays, the
     *        nodes of the copies that play, not of the edited scenes, and never
     *        a deleted node waiting in the editor's trash.
     */
    std::vector<runtime::node_handle> behavior_tree_nodes(runtime::scene_manager& scenes);
} // namespace editor
