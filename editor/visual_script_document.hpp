// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file visual_script_document.hpp
 * @brief The visual script editor's document: the visual script open in it
 *        (assets/visual_script.hpp, a @c .vscript.json file), its file, the
 *        selected node, the edits to its variables, nodes, flow and data
 *        connections with their undo history, the generator's verdict with
 *        the node or variable an error names, and the record a running
 *        instance keeps of the nodes it ran, as the panel shows it.
 *
 * The document is the graph's JSON as the engine reads it, so a field the
 * editor does not know survives an edit and a save. A node's place on the
 * canvas is kept in its @c "editor" field (@c {"position": [x, y]}), which
 * the engine leaves to the tools. The node types, with their fields,
 * inputs and outputs, are the engine's (@c assets::visual_script_node_types).
 *
 * Device-free and ImGui-free, so the unit tests build, check, save and
 * reopen graphs with no engine; the Visual Script panel
 * (@c visual_script_panel.cpp) draws it and turns clicks and drags into
 * its calls.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <assets/visual_script.hpp>
#include <core/math/vec2.hpp>
#include <nlohmann/json.hpp>

namespace editor
{
    /**
     * @brief What the generator says of a graph: nothing wrong, or its
     *        message with the node or the variable it names, if any.
     */
    struct visual_script_diagnostic
    {
        std::string message;
        /** @brief The id of the node the message names, or empty. */
        std::string node;
        /** @brief The variable the message names, or empty. */
        std::string variable;
    };

    /** @brief The node and the variable an error of @c assets::generate_visual_script names, with the message. */
    visual_script_diagnostic diagnose_visual_script_error(std::string_view error);

    /**
     * @brief How recently each node of a running instance ran, from its
     *        record (@c runtime::lua_behavior::read_visual_script_trace): the
     *        step it last ran at and how many steps ago that was, newest 0.
     */
    struct visual_script_activity
    {
        std::uint64_t step{0};
        std::vector<std::pair<std::string, std::uint64_t>> nodes;

        /** @brief How many steps ago the node @p id last ran, or nothing when it has not. */
        std::optional<std::uint64_t> age(std::string_view id) const;

        /** @brief The nodes that ran since @p earlier, oldest first. */
        std::vector<std::string> since(const visual_script_activity& earlier) const;
    };

    /**
     * @brief One visual script being edited, with its selection and its
     *        undo history.
     *
     * Every change goes through @ref modify (or one of the edits built on
     * it), which records the graph as it was before the first change since
     * the last @ref settle; the panel settles once no widget is held, so a
     * node dragged across many frames undoes as one step.
     */
    class visual_script_document
    {
    public:
        /** @brief Starts an empty, unsaved graph, with no history. */
        void reset();

        /**
         * @brief Opens the visual script @p path (through the VFS) in place of
         *        the one open now, with no history.
         * @return false, with @p error saying why and the open graph kept,
         *         when it cannot be read or is not a visual script's JSON.
         */
        bool open(const std::string& path, std::string& error);

        /** @brief Writes the graph to its file; false, with @p error, when it has none or cannot be written. */
        bool save(std::string& error);

        /** @brief Writes the graph to @p path (through the VFS), ending in @c .vscript.json, and makes it its file. */
        bool save_as(const std::string& path, std::string& error);

        /** @brief The file the graph came from or was saved to; empty for a new one. */
        const std::string& path() const noexcept
        {
            return m_path;
        }

        /** @brief The graph as it is now. */
        const nlohmann::ordered_json& graph() const noexcept
        {
            return m_graph;
        }

        /** @brief The graph's JSON text, as @ref save writes it. */
        std::string text() const;

        /** @brief Whether the graph changed since it was opened or last saved. */
        bool is_dirty() const noexcept
        {
            return m_state != m_saved_state;
        }

        /** @brief A number that changes with every change to the graph, for a view to tell when to check it again. */
        std::size_t revision() const noexcept
        {
            return m_revision;
        }

        /** @brief The graph, to change: records it for undo first unless a change is already open (see @ref settle). */
        nlohmann::ordered_json& modify();

        /** @brief Ends the open change, so the next @ref modify starts a new undo step. */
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

        /** @brief Puts the graph back as it was before the last change; the selection goes if its node is gone. */
        void undo();

        /** @brief Makes the last undone change again. */
        void redo();

        // -- Variables --------------------------------------------------------

        /** @brief The variables' names, in the graph's order. */
        std::vector<std::string> variable_names() const;

        /** @brief The variable @p name, or null. */
        const nlohmann::ordered_json* variable(std::string_view name) const;

        /** @brief Adds a variable of @p type (@c bool, @c number, @c string or @c vec3) at its zero; its name, or
         * empty. */
        std::string add_variable(std::string_view type);

        /** @brief Removes the variable @p name; the nodes that name it are left for the generator to point out. */
        bool remove_variable(std::string_view name);

        /**
         * @brief Renames the variable @p name to @p to, and every node that
         *        names it.
         * @return false, with @p error, when @p to is not a name a variable
         *         may take or another variable has it.
         */
        bool rename_variable(std::string_view name, std::string_view to, std::string& error);

        /** @brief Sets the type of the variable @p name, its default back to that type's zero. */
        bool set_variable_type(std::string_view name, std::string_view type);

        /** @brief Sets the default of the variable @p name; false when @p value is not of its type. */
        bool set_variable_default(std::string_view name, const nlohmann::ordered_json& value);

        // -- Nodes --------------------------------------------------------------

        /** @brief Every node's id, in the graph's order. */
        std::vector<std::string> node_ids() const;

        /** @brief The node @p id, or null. */
        const nlohmann::ordered_json* node(std::string_view id) const;

        /** @brief The type of the node @p id, or null when there is no such node or its type is unknown. */
        const assets::visual_script_node_type* node_type(std::string_view id) const;

        /** @brief Where the node @p id stands on the canvas, the origin when it says not. */
        core::math::vec2 position(std::string_view id) const;

        /** @brief An id no node has: @p base, or @p base followed by the first free number. */
        std::string unique_id(std::string_view base) const;

        /**
         * @brief Adds a node of @p type at @p position, with an id of its own
         *        and the fields it needs (an event named after its id, the
         *        first variable, a constant of 0), and selects it.
         * @return Its id, or empty (nothing added) for an unknown type.
         */
        std::string add_node(std::string_view type, const core::math::vec2& position);

        /** @brief Removes the node @p id, and every input that reads it and every flow output that runs it. */
        bool remove_node(std::string_view id);

        /** @brief Moves the node @p id on the canvas. */
        bool move_node(std::string_view id, const core::math::vec2& position);

        /**
         * @brief Renames the node @p id to @p to, and every input that reads
         *        it and every flow output that runs it.
         * @return false, with @p error, when @p to is not an identifier or
         *         another node has it.
         */
        bool rename_node(std::string_view id, std::string_view to, std::string& error);

        /** @brief Sets the field @p field of the node @p id; false when its type has no such field. */
        bool set_field(std::string_view id, std::string_view field, const nlohmann::ordered_json& value);

        // -- Connections ----------------------------------------------------------

        /**
         * @brief Runs the node @p target after the flow output @p output of
         *        the node @p id.
         * @return false (nothing changed) when either node is missing, the
         *         node has no such flow output, or @p target does not run (an
         *         event, or a node that computes a value).
         */
        bool connect_flow(std::string_view id, std::string_view output, std::string_view target);

        /** @brief Leaves the flow output @p output of the node @p id leading nowhere. */
        bool disconnect_flow(std::string_view id, std::string_view output);

        /** @brief The node the flow output @p output of the node @p id runs, or empty. */
        std::string flow_target(std::string_view id, std::string_view output) const;

        /**
         * @brief Feeds the input @p input of the node @p id from the output
         *        @p output of the node @p source: by the source's id alone for
         *        a computed value's first output, else as @c source.output.
         * @return false (nothing changed) when either node is missing, the
         *         node has no such input, @p source no such output, or the
         *         source's value depends on the node (a cycle).
         */
        bool
        connect_input(std::string_view id, std::string_view input, std::string_view source, std::string_view output);

        /** @brief Sets the input @p input of the node @p id to a literal: a boolean, a number or an array of three. */
        bool set_input_literal(std::string_view id, std::string_view input, const nlohmann::ordered_json& value);

        /** @brief Leaves the input @p input of the node @p id unset. */
        bool clear_input(std::string_view id, std::string_view input);

        /** @brief What feeds the input @p input of the node @p id: a reference, a literal, or null when unset. */
        nlohmann::ordered_json input(std::string_view id, std::string_view input) const;

        /** @brief Whether the value of @p from reads @p to through the inputs (so feeding @p to from @p from is a
         * cycle). */
        bool depends_on(std::string_view from, std::string_view to) const;

        /** @brief The selected node's id; empty for none. */
        const std::string& selection() const noexcept
        {
            return m_selection;
        }

        /** @brief Selects the node @p id, or nothing for an unknown one. */
        void select(std::string_view id);

        /**
         * @brief The program the graph generates (with @p label naming it, its
         *        path), or nothing, with the generator's error and the node or
         *        variable it names in @p diagnostic.
         */
        std::optional<assets::visual_script_program> generate(std::string_view label,
                                                              visual_script_diagnostic& diagnostic) const;

    private:
        nlohmann::ordered_json* find_node(std::string_view id);
        nlohmann::ordered_json* find_variable(std::string_view name);
        nlohmann::ordered_json& nodes();
        void changed() noexcept;

        nlohmann::ordered_json m_graph;
        std::string m_path;
        std::string m_selection;
        std::vector<nlohmann::ordered_json> m_undo;
        std::vector<nlohmann::ordered_json> m_redo;
        bool m_open_change{false};
        // Numbers the graph's states, so the dirty state survives undo back to the saved one.
        std::size_t m_state{0};
        std::size_t m_next_state{1};
        std::size_t m_saved_state{0};
        std::vector<std::size_t> m_undo_states;
        std::vector<std::size_t> m_redo_states;
        std::size_t m_revision{0};
    };

    /** @brief The default a new variable of @p type starts with: false, 0, an empty text or the zero vector. */
    nlohmann::ordered_json visual_script_zero(std::string_view type);
} // namespace editor
