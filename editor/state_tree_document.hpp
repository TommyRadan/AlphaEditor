// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file state_tree_document.hpp
 * @brief The State Tree panel's model: the state tree open in it
 *        (assets/state_tree.hpp, a @c .statetree.json file), its file, the
 *        selected state, the edits to its states, their leaves and
 *        transitions, its evaluators and its blackboard's defaults with
 *        their undo history, and the parser's verdict with the state its
 *        error names; and what the panel shows of a running tree.
 *
 * The document is the tree's JSON as the engine reads it, so a field the
 * editor does not know survives an edit and a save. A state is named by
 * its path, the index of each child from the root down (the root's path
 * is empty); a leaf is a JSON object as the file holds it (a @c task,
 * @c condition or @c script with @c args), so the panel edits a leaf by
 * handing back the object it changed.
 *
 * Device-free and ImGui-free, so the unit tests build, check, save and
 * reopen trees with no engine, and read the live state of instances they
 * tick by hand; the State Tree panel (@c state_tree_panel.cpp) draws it.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <assets/state_tree.hpp>
#include <editor/behavior_tree_view.hpp>
#include <nlohmann/json.hpp>
#include <runtime/node_handle.hpp>

namespace runtime
{
    struct scene_manager;
} // namespace runtime

namespace runtime::ai
{
    struct state_tree_instance;
} // namespace runtime::ai

namespace editor
{
    /** @brief A state of a tree: the index of each child from the root down; empty for the root. */
    using state_path = std::vector<std::size_t>;

    /** @brief The leaves a state or a tree holds: a state's enter conditions or tasks, or the tree's evaluators. */
    enum class state_leaf_list : std::uint8_t
    {
        conditions,
        tasks,
        evaluators,
    };

    /** @brief The key of @p list in a file: @c "conditions", @c "tasks" or @c "evaluators". */
    const char* leaf_list_key(state_leaf_list list) noexcept;

    /** @brief What a leaf runs: a registered task, a registered condition, or a Lua script. */
    enum class state_leaf_kind : std::uint8_t
    {
        task,
        condition,
        script,
    };

    /** @brief What @p leaf, a leaf's JSON object, runs; a task when it names none of them. */
    state_leaf_kind leaf_kind_of(const nlohmann::ordered_json& leaf);

    /** @brief The registered name or the script @p leaf names; empty when it names none. */
    std::string leaf_name_of(const nlohmann::ordered_json& leaf);

    /** @brief A leaf running @p name as @p kind, without arguments. */
    nlohmann::ordered_json make_leaf(state_leaf_kind kind, std::string_view name);

    /** @brief A leaf as the panel lists it: @c "set(key=mode, value=\"attack\")", @c "script fire.lua (interval=0.5)".
     */
    std::string describe_leaf(const nlohmann::ordered_json& leaf);

    /** @brief The name of each registered task (@c kind task) or condition (@c kind condition), sorted; none for a
     * script. */
    std::vector<std::string> registered_leaf_names(state_leaf_kind kind);

    /** @brief A new transition firing on @p trigger to the state @p target, with what the trigger needs. */
    nlohmann::ordered_json make_transition(assets::state_transition_trigger trigger, std::string_view target);

    /** @brief A transition as the panel lists it: @c "after 3 s > idle", @c "on event alarm > alert". */
    std::string describe_transition(const nlohmann::ordered_json& transition);

    /** @brief What the parser says of a tree: its message, with the state it names, if any. */
    struct state_tree_diagnostic
    {
        std::string message;
        std::optional<std::string> state;
    };

    /** @brief The state an error of @c assets::parse_state_tree names (its last "the state 'name'"), with the message.
     */
    state_tree_diagnostic diagnose_state_tree_error(std::string_view error);

    /**
     * @brief One state tree being edited, with its selection and its undo
     *        history.
     *
     * Every change goes through @ref modify (or one of the edits built on
     * it), which records the tree as it was before the first change since
     * the last @ref settle; the panel settles once no widget is held, so a
     * name typed over many frames undoes as one step.
     */
    class state_tree_document
    {
    public:
        /** @brief Starts an unsaved tree of one state, @c "root", with no history. */
        void reset();

        /**
         * @brief Opens the tree @p path (through the VFS) in place of the one
         *        open now, with no history.
         * @return false, with @p error saying why and the open tree kept,
         *         when it cannot be read or is not a state tree's JSON.
         */
        bool open(const std::string& path, std::string& error);

        /** @brief Writes the tree to its file; false, with @p error, when it has none or the write fails. */
        bool save(std::string& error);

        /** @brief Writes the tree to @p path (through the VFS), which becomes its file. */
        bool save_as(const std::string& path, std::string& error);

        /** @brief Its file; empty while unsaved. */
        const std::string& path() const noexcept
        {
            return m_path;
        }

        /** @brief The tree's JSON. */
        const nlohmann::ordered_json& content() const noexcept
        {
            return m_json;
        }

        /** @brief The text a save writes. */
        std::string text() const;

        /** @brief Whether it differs from its file (or, unsaved, from where it started). */
        bool is_dirty() const noexcept
        {
            return m_state != m_saved_state;
        }

        /** @brief Counts the changes, undo and redo included: what a view compares to know it is stale. */
        std::size_t revision() const noexcept
        {
            return m_revision;
        }

        /** @brief The JSON to change, the tree recorded first unless a change is open (see the class notes). */
        nlohmann::ordered_json& modify();

        /** @brief Closes the open change, so the next one is a step of its own. */
        void settle() noexcept
        {
            m_open_change = false;
        }

        bool can_undo() const noexcept
        {
            return !m_undo.empty();
        }

        bool can_redo() const noexcept
        {
            return !m_redo.empty();
        }

        /** @brief Puts the tree back as it was before the last step. */
        void undo();

        /** @brief Makes the last step undone again. */
        void redo();

        // States.

        /** @brief Every state, depth first, the root first. */
        std::vector<state_path> states() const;

        /** @brief The state at @p path; null when there is none. */
        const nlohmann::ordered_json* state(const state_path& path) const;

        /** @brief The name of the state at @p path; empty when there is none, or it has none. */
        std::string state_name(const state_path& path) const;

        /** @brief The number of children of the state at @p path. */
        std::size_t child_count(const state_path& path) const;

        /** @brief The path of the state named @p name; none when no state has it. */
        std::optional<state_path> find_state(std::string_view name) const;

        /** @brief Every state's name, depth first: the targets a transition offers. */
        std::vector<std::string> state_names() const;

        /** @brief @p base, or @p base with the first number from 2 that makes it a name no state has. */
        std::string unique_state_name(std::string_view base) const;

        /**
         * @brief Adds a state of a name no other state has (@p name, made
         *        unique) as the last child of the state at @p parent, and
         *        selects it; its path, or none when @p parent is no state.
         */
        std::optional<state_path> add_state(const state_path& parent, std::string_view name);

        /**
         * @brief Removes the state at @p path, not the root, with its
         *        descendants and every transition into any of them; false when
         *        there is no such state.
         */
        bool remove_state(const state_path& path);

        /**
         * @brief Renames the state at @p path to @p name, and every
         *        transition into it; false, changing nothing, for an empty
         *        name, one another state has, or the name it has.
         */
        bool rename_state(const state_path& path, std::string_view name);

        /** @brief Moves the state at @p path to @p index among its siblings; its new path, or none. */
        std::optional<state_path> move_state(const state_path& path, std::size_t index);

        // Leaves: a state's conditions and tasks (at @p path), or the tree's evaluators (@p path ignored).

        /** @brief The number of leaves in @p list. */
        std::size_t leaf_count(const state_path& path, state_leaf_list list) const;

        /** @brief The leaf @p index of @p list; null when there is none. */
        const nlohmann::ordered_json* leaf(const state_path& path, state_leaf_list list, std::size_t index) const;

        /** @brief Appends @p leaf to @p list; its index, or none when there is no such state. */
        std::optional<std::size_t> add_leaf(const state_path& path, state_leaf_list list, nlohmann::ordered_json leaf);

        /** @brief Puts @p leaf in place of the leaf @p index of @p list; false when there is none or it is the same. */
        bool set_leaf(const state_path& path, state_leaf_list list, std::size_t index, nlohmann::ordered_json leaf);

        /** @brief Removes the leaf @p index of @p list, and the list once empty; false when there is none. */
        bool remove_leaf(const state_path& path, state_leaf_list list, std::size_t index);

        /** @brief Moves the leaf @p index of @p list to @p to; false when either is out of range or they are one. */
        bool move_leaf(const state_path& path, state_leaf_list list, std::size_t index, std::size_t to);

        // Transitions of the state at @p path.

        std::size_t transition_count(const state_path& path) const;

        /** @brief The transition @p index; null when there is none. */
        const nlohmann::ordered_json* transition(const state_path& path, std::size_t index) const;

        /** @brief Appends @p transition; its index, or none when there is no such state. */
        std::optional<std::size_t> add_transition(const state_path& path, nlohmann::ordered_json transition);

        /** @brief Puts @p transition in place of the transition @p index; false when there is none or it is the same.
         */
        bool set_transition(const state_path& path, std::size_t index, nlohmann::ordered_json transition);

        /** @brief Removes the transition @p index, and the list once empty; false when there is none. */
        bool remove_transition(const state_path& path, std::size_t index);

        /** @brief Moves the transition @p index to @p to, the order they are checked in. */
        bool move_transition(const state_path& path, std::size_t index, std::size_t to);

        // The blackboard's defaults.

        /** @brief The keys in the file's order. */
        std::vector<std::string> blackboard_keys() const;

        /** @brief The default of @p key; null when there is none. */
        const nlohmann::ordered_json* blackboard_value(std::string_view key) const;

        /**
         * @brief Sets @p key's default to @p value (a boolean, a number, a
         *        string or an array of three numbers), adding the key; false
         *        for an empty key, a value of another form or the value it has.
         */
        bool set_blackboard_value(std::string_view key, nlohmann::ordered_json value);

        /** @brief Renames @p key to @p to, keeping its place; false for an empty name, one taken, or no such key. */
        bool rename_blackboard_key(std::string_view key, std::string_view to);

        /** @brief Removes @p key, and the blackboard once empty; false when there is none. */
        bool remove_blackboard_key(std::string_view key);

        // The selection.

        /** @brief The selected state; the root when nothing else is. */
        const state_path& selection() const noexcept
        {
            return m_selection;
        }

        /** @brief Selects @p path, or the root when it is no state. */
        void select(const state_path& path);

        /**
         * @brief The tree as the engine reads it (@c assets::parse_state_tree,
         *        @p label naming it), or nothing, with the parser's error and
         *        the state it names in @p diagnostic.
         */
        std::optional<assets::state_tree> parse(std::string_view label, state_tree_diagnostic& diagnostic) const;

    private:
        nlohmann::ordered_json* find_state_for_edit(const state_path& path);
        nlohmann::ordered_json* find_list_for_edit(const state_path& path, const char* key);
        const nlohmann::ordered_json* find_list(const state_path& path, const char* key) const;
        void changed() noexcept;

        nlohmann::ordered_json m_json;
        std::string m_path;
        state_path m_selection;
        std::vector<nlohmann::ordered_json> m_undo;
        std::vector<nlohmann::ordered_json> m_redo;
        bool m_open_change{false};
        // Numbers the tree's states, so the dirty state survives undo back to the saved one.
        std::size_t m_state{0};
        std::size_t m_next_state{1};
        std::size_t m_saved_state{0};
        std::vector<std::size_t> m_undo_states;
        std::vector<std::size_t> m_redo_states;
        std::size_t m_revision{0};
    };

    /** @brief What the panel shows of a running state tree (@c runtime::ai::state_tree_instance). */
    struct state_tree_live
    {
        /** @brief The active states' names from the root down; empty when none is active. */
        std::vector<std::string> active_path;
        /** @brief Seconds of game time the active leaf state has been active. */
        double state_seconds{0.0};
        /** @brief The instance's ticks and the transitions it took. */
        std::uint64_t ticks{0};
        std::uint64_t transitions{0};
        /** @brief The blackboard's keys in key order. */
        std::vector<blackboard_row> blackboard;
    };

    /** @brief Reads @p instance's live state. */
    state_tree_live read_state_tree(const runtime::ai::state_tree_instance& instance);

    /** @brief @p live's active path by name from the root down, joined by @c " > "; empty for none. */
    std::string describe_active_path(const state_tree_live& live);

    /**
     * @brief Every effectively active node of an enabled scene of @p scenes
     *        carrying a state tree component, scene by scene, as the panel
     *        offers them to pick from (as @ref behavior_tree_nodes does).
     */
    std::vector<runtime::node_handle> state_tree_nodes(runtime::scene_manager& scenes);
} // namespace editor
