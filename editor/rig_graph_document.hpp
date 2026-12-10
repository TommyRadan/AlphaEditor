// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file rig_graph_document.hpp
 * @brief The Rig Graph panel's model: the rig graph open in it
 *        (runtime/animation/rig_graph.hpp, a @c .rig.json file), its file,
 *        the selected node, the edits to its inputs and nodes with their undo
 *        history, and the parser's verdict with the node or input its error
 *        names.
 *
 * The document is the rig's JSON as the engine reads it, so a field the
 * editor does not know survives an edit and a save. A node is named by its
 * index, the order the rig runs its nodes in; an input by its index among
 * the inputs. A node's field is any key of its JSON object, set to a JSON
 * value (an operand is a number, an array, or a string naming an input or
 * an earlier output, @c "$name", or a parameter of the animation graph,
 * @c "@name"), so the panel edits every kind of node, those it has no
 * widget of its own for included.
 *
 * Device-free and ImGui-free, so the unit tests build, check, save and
 * reopen rigs with no engine; the Rig Graph panel (@c rig_graph_panel.cpp)
 * draws it and previews it on the selected character.
 */

#pragma once

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>
#include <runtime/animation/rig_graph.hpp>

namespace editor
{
    /** @brief Every kind of node a rig graph runs, in the order the panel offers them. */
    const std::vector<std::string>& rig_node_types();

    /** @brief The kinds of input a rig graph takes: @c "scalar", @c "vector" and @c "point". */
    const std::vector<std::string>& rig_input_types();

    /**
     * @brief A new node of @p type with the fields it needs, at their
     *        defaults (a joint it names left empty, for the panel to pick),
     *        writing @p output where it writes one; an empty object for an
     *        unknown type.
     */
    nlohmann::ordered_json make_rig_node(std::string_view type, std::string_view output = {});

    /** @brief A node as the panel lists it: @c "look_at head > $look", @c "math sub $a $b > to_look". */
    std::string describe_rig_node(const nlohmann::ordered_json& node);

    /**
     * @brief @p value as a rig file holds a number: a whole number as an
     *        integer, any other as the shortest decimal that reads back as the
     *        float, so a dragged value writes no float noise.
     */
    nlohmann::ordered_json rig_number(float value);

    /** @brief The keys of @p type's node that hold operands (a literal, @c "$name" or @c "@name"). */
    std::vector<std::string> rig_operand_keys(std::string_view type);

    /** @brief What the parser says of a rig: its message, with the node or the input it names, if any. */
    struct rig_graph_diagnostic
    {
        std::string message;
        std::optional<std::size_t> node;
        std::optional<std::string> input;
    };

    /** @brief The node (by its index) or the input (by its name) an error of @c parse_rig_graph names. */
    rig_graph_diagnostic diagnose_rig_graph_error(std::string_view error);

    /** @brief An operand that reads a slot no input or earlier node writes: where it is and the name it reads. */
    struct rig_dangling_operand
    {
        std::size_t node{0};
        std::string key;
        std::string name;
    };

    /**
     * @brief The text a panel edits a JSON field as, kept while the panel
     *        types into it and filled again from the field whenever it is
     *        another field or the document changed under it (an undo, a
     *        rename, another rig opened, a node moved into its place).
     */
    struct rig_json_field_text
    {
        std::string key;
        std::size_t revision{static_cast<std::size_t>(-1)};
        std::string text;

        /**
         * @brief Fills @ref text from @p value unless it already holds the
         *        field @p field_key at the document's @p document_revision;
         *        whether it filled it.
         */
        bool sync(const std::string& field_key, std::size_t document_revision, const nlohmann::ordered_json& value);
    };

    /**
     * @brief One rig graph being edited, with its selection and its undo
     *        history.
     *
     * Every change goes through @ref modify (or one of the edits built on
     * it), which records the rig as it was before the first change since the
     * last @ref settle; the panel settles once no widget is held, so a value
     * dragged over many frames undoes as one step.
     */
    class rig_graph_document
    {
    public:
        /** @brief Starts an unsaved rig with no inputs and no nodes, and no history. */
        void reset();

        /**
         * @brief Opens the rig @p path (through the VFS) in place of the one
         *        open now, with no history.
         * @return false, with @p error saying why and the open rig kept, when
         *         it cannot be read or is not a rig graph's JSON (an object
         *         with a list of nodes).
         */
        bool open(const std::string& path, std::string& error);

        /** @brief Writes the rig to its file; false, with @p error, when it has none or the write fails. */
        bool save(std::string& error);

        /** @brief Writes the rig to @p path (through the VFS, a @c .rig.json), which becomes its file. */
        bool save_as(const std::string& path, std::string& error);

        /** @brief Its file; empty while unsaved. */
        const std::string& path() const noexcept
        {
            return m_path;
        }

        /** @brief The rig's JSON. */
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

        /** @brief The JSON to change, the rig recorded first unless a change is open (see the class notes). */
        nlohmann::ordered_json& modify();

        /** @brief Closes the open change, so the next one is a step of its own. */
        void settle() noexcept;

        /** @brief Whether a change is open: made since the last @ref settle, a value still being dragged or typed. */
        bool is_changing() const noexcept
        {
            return m_open_change;
        }

        bool can_undo() const noexcept
        {
            return !m_undo.empty();
        }

        bool can_redo() const noexcept
        {
            return !m_redo.empty();
        }

        /** @brief Puts the rig back as it was before the last step. */
        void undo();

        /** @brief Makes the last step undone again. */
        void redo();

        // Inputs.

        std::size_t input_count() const;

        /** @brief The input @p index (an object with its @c name, @c type and @c default); null when there is none. */
        const nlohmann::ordered_json* input(std::size_t index) const;

        /** @brief The index of the input named @p name; none when no input has it. */
        std::optional<std::size_t> find_input(std::string_view name) const;

        /**
         * @brief Appends an input of @p type named @p name, made unique among
         *        the inputs and outputs; its index, or none for an unknown type.
         */
        std::optional<std::size_t> add_input(std::string_view name, std::string_view type);

        /** @brief Removes the input @p index, and the list once empty; false when there is none. */
        bool remove_input(std::size_t index);

        /**
         * @brief Renames the input @p index to @p name, and every operand
         *        naming it (@c "$name", effectors' included); false, changing
         *        nothing, for an empty name, one another input or output has,
         *        or the name it has.
         */
        bool rename_input(std::size_t index, std::string_view name);

        /**
         * @brief Renames the output of the node @p index to @p name, and every
         *        operand of the nodes after it that reads it, as @ref rename_input
         *        does; false, changing nothing, for a node with no output, an
         *        empty name, one another input or output has, or the name it has.
         */
        bool rename_output(std::size_t index, std::string_view name);

        /** @brief Gives the input @p index the type @p type, dropping a default of the other kind. */
        bool set_input_type(std::size_t index, std::string_view type);

        /** @brief Sets the input @p index's default (a number, or three numbers); a null value removes it. */
        bool set_input_default(std::size_t index, nlohmann::ordered_json value);

        // Nodes, in the order the rig runs them.

        std::size_t node_count() const;

        /** @brief The node @p index; null when there is none. */
        const nlohmann::ordered_json* node(std::size_t index) const;

        /**
         * @brief Inserts a new node of @p type (@ref make_rig_node, writing an
         *        output of a name no input or output has where it writes one)
         *        at @p index (the end when past it), and selects it; its index,
         *        or none for an unknown type.
         */
        std::optional<std::size_t> add_node(std::string_view type, std::size_t index = static_cast<std::size_t>(-1));

        /** @brief Removes the node @p index; false when there is none. */
        bool remove_node(std::size_t index);

        /**
         * @brief Moves the node @p index to @p to, the selection staying on the
         *        node it named (the moved one, or one the move shifts); false
         *        when either is out of range.
         */
        bool move_node(std::size_t index, std::size_t to);

        /**
         * @brief Sets the field @p key of the node @p index to @p value, or
         *        removes it for a null value; false when there is no such node,
         *        for its @c type, or when nothing changes.
         */
        bool set_node_field(std::size_t index, std::string_view key, nlohmann::ordered_json value);

        /** @brief The names an operand of the node @p index may take as @c "$name": the inputs and the outputs before
         * it. */
        std::vector<std::string> slots_before(std::size_t index) const;

        /** @brief Every name of an input or a node's output, in the order the rig declares them. */
        std::vector<std::string> slot_names() const;

        /**
         * @brief Every operand, effectors' included, that reads @c "$name"
         *        where no input or node before it writes @p name (left by a
         *        removed input or node, or a node moved above the one it
         *        reads), in node order.
         */
        std::vector<rig_dangling_operand> dangling_operands() const;

        /** @brief @p base, or @p base with the first number from 2 that makes it a name no input or output has. */
        std::string unique_slot_name(std::string_view base) const;

        // The selection.

        /** @brief The selected node; none when no node is. */
        std::optional<std::size_t> selection() const noexcept
        {
            return m_selection;
        }

        /** @brief Selects the node @p index, or nothing when there is none. */
        void select(std::optional<std::size_t> index);

        /**
         * @brief The rig as the engine reads it (@c runtime::animation::parse_rig_graph),
         *        or null, with the parser's error and what it names in @p diagnostic.
         */
        std::shared_ptr<const runtime::animation::rig_graph> parse(rig_graph_diagnostic& diagnostic) const;

    private:
        nlohmann::ordered_json* nodes_for_edit();
        void changed() noexcept;

        nlohmann::ordered_json m_json;
        std::string m_path;
        std::optional<std::size_t> m_selection;
        std::vector<nlohmann::ordered_json> m_undo;
        std::vector<nlohmann::ordered_json> m_redo;
        bool m_open_change{false};
        // Numbers the rig's states, so the dirty state survives undo back to the saved one.
        std::size_t m_state{0};
        std::size_t m_next_state{1};
        std::size_t m_saved_state{0};
        std::vector<std::size_t> m_undo_states;
        std::vector<std::size_t> m_redo_states;
        // The selection before and after each history entry's step, so an undo selects the node it was on before
        // and a redo the node it was on after.
        struct selections
        {
            std::optional<std::size_t> before;
            std::optional<std::size_t> after;
        };
        std::vector<selections> m_undo_selections;
        std::vector<selections> m_redo_selections;
        std::size_t m_revision{0};
    };
} // namespace editor
