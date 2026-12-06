// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file material_graph_document.hpp
 * @brief The material graph editor's document: the material graph open in it
 *        (assets/material_graph.hpp, a @c .matgraph.json under the content's
 *        @c shaders/), its file, the selected node, the edits to its nodes,
 *        connections, parameter defaults and outputs with their undo history,
 *        and the generator's verdict on it, with the node or output an error
 *        names.
 *
 * The document is the graph's JSON as the engine reads it, so a field the
 * editor does not know survives an edit and a save. A node's place on the
 * canvas is kept in its @c "editor" field, which the engine leaves to the
 * tools, so a saved graph opens where it was left and the engine loads it
 * unchanged. The node types and the inputs and fields each takes
 * (@ref material_graph_node_types) are the engine's
 * (assets/material_graph.hpp).
 *
 * Device-free and ImGui-free, so the unit tests build, check, save and
 * reopen graphs with no engine; the Material Graph panel
 * (@c material_graph_panel.cpp) draws it and turns clicks and drags into its
 * calls.
 */

#pragma once

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <assets/material_graph.hpp>
#include <core/math/vec2.hpp>
#include <nlohmann/json.hpp>

namespace editor
{
    /** @brief What a node type's field holds, for the panel to edit it with. */
    enum class material_graph_field_kind
    {
        /** @brief A number, or an array of 2 to 4 (a @c constant's @c value, a @c parameter's @c default). */
        literal,
        /** @brief A name the graph declares (a @c parameter's @c name, a @c texture's @c slot). */
        name,
        /** @brief A keyword (@c USE_ALBEDO_MAP, or one of the graph's own), empty for none where it may be. */
        keyword,
        /** @brief One of a fixed set of words (a @c parameter's @c value_type, a @c texture's @c dimension). */
        choice,
    };

    /** @brief One field a node type takes. */
    struct material_graph_field
    {
        std::string_view name;
        material_graph_field_kind kind{material_graph_field_kind::literal};
        /** @brief The words a @c choice takes, the first its default. */
        std::span<const std::string_view> choices;
        /** @brief Whether the node needs it (a texture's keyword and dimension it does not). */
        bool required{true};
    };

    /** @brief One type of node: its name, the menu group it is listed in, and the inputs and fields it takes. */
    struct material_graph_node_type
    {
        std::string_view name;
        std::string_view category;
        /** @brief The inputs, in the order the panel draws them. */
        std::span<const std::string_view> inputs;
        /** @brief How many of @ref inputs the node needs; the rest it may go without. */
        std::size_t required_inputs{0};
        std::span<const material_graph_field> fields;
    };

    /** @brief Every node type a material graph has, in menu order. */
    std::span<const material_graph_node_type> material_graph_node_types();

    /** @brief The node type named @p name, or null. */
    const material_graph_node_type* find_material_graph_node_type(std::string_view name);

    /** @brief The graph's outputs, in the order the engine lists them (@c base_color, ... @c occlusion). */
    std::span<const std::string_view> material_graph_outputs();

    /**
     * @brief A node's value as an input or an output names it: the node's id,
     *        with a swizzle of 1 to 4 components after a dot (@c "albedo.rgb").
     */
    struct material_graph_reference
    {
        std::string node;
        std::string swizzle;

        /** @brief As the graph writes it: @c node, or @c node.swizzle. */
        std::string text() const;
    };

    /** @brief The reference @p text spells, or nothing when it is a literal or is not one. */
    std::optional<material_graph_reference> parse_material_graph_reference(const nlohmann::ordered_json& value);

    /**
     * @brief What the generator says of a graph: nothing wrong, or its
     *        message with the node or the output it names, if any.
     */
    struct material_graph_diagnostic
    {
        std::string message;
        /** @brief The id of the node the message names, or empty. */
        std::string node;
        /** @brief The output the message names, or empty. */
        std::string output;
    };

    /**
     * @brief The node and the output an error of
     *        @c assets::generate_material_graph names (its @c "node 'id'"
     *        and @c "the output 'name'"), with the message.
     */
    material_graph_diagnostic diagnose_material_graph_error(std::string_view error);

    /**
     * @brief One material graph being edited, with its selection and its undo
     *        history.
     *
     * Every change goes through @ref modify (or one of the edits built on
     * it), which records the graph as it was before the first change since
     * the last @ref settle; the panel settles once no widget is held, so a
     * node dragged across many frames undoes as one step, as the UI
     * designer's edits do.
     */
    class material_graph_document
    {
    public:
        /** @brief Starts an empty, unsaved graph named @p name (the template's name), with no history. */
        void reset(std::string_view name = "new_material");

        /**
         * @brief Opens the material graph @p path (read through the VFS:
         *        @c shaders/<path>.matgraph.json of the content) in place of
         *        the one open now, with no history.
         * @return false, with @p error saying why and the open graph kept,
         *         when it cannot be read or is not a material graph's JSON.
         */
        bool open(const std::string& path, std::string& error);

        /** @brief Writes the graph to its file; false, with @p error, when it has none or cannot be written. */
        bool save(std::string& error);

        /**
         * @brief Writes the graph to @p path (through the VFS) and makes it
         *        the graph's file; @p path ends in @c .matgraph.json.
         */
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

        /**
         * @brief A number that changes with every change to the graph (an
         *        edit, an undo, a redo, an open), for a view to tell when to
         *        check or preview it again.
         */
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

        /** @brief The template's name, the graph's @c name. */
        std::string name() const;

        /** @brief Sets the template's name; false when it is not an identifier. */
        bool set_name(std::string_view name);

        /** @brief Every node's id, in the graph's order. */
        std::vector<std::string> node_ids() const;

        /** @brief The node @p id, or null. */
        const nlohmann::ordered_json* node(std::string_view id) const;

        /** @brief The node @p id's type, or empty when there is no such node. */
        std::string node_type(std::string_view id) const;

        /** @brief Where the node @p id stands on the canvas (its @c "editor" field), the origin when it says not. */
        core::math::vec2 position(std::string_view id) const;

        /** @brief An id no node has: @p base, or @p base followed by the first free number. */
        std::string unique_id(std::string_view base) const;

        /**
         * @brief Adds a node of @p type at @p position, with an id of its own
         *        (@ref unique_id of the type's name), with the fields it needs
         *        at their defaults (a parameter's or a slot's name the node's
         *        id, a @c float parameter of 0, a constant of 0), and selects
         *        it.
         * @return Its id, or empty (nothing added) for an unknown type.
         */
        std::string add_node(std::string_view type, const core::math::vec2& position);

        /**
         * @brief Removes the node @p id, and every input and output that
         *        names it (the inputs and outputs go without it).
         */
        bool remove_node(std::string_view id);

        /** @brief Moves the node @p id on the canvas. */
        bool move_node(std::string_view id, const core::math::vec2& position);

        /**
         * @brief Renames the node @p id to @p to, and every reference to it.
         * @return false, with @p error, when @p to is not an identifier or
         *         another node has it.
         */
        bool rename_node(std::string_view id, std::string_view to, std::string& error);

        /** @brief Sets the field @p field of the node @p id to @p value; false when there is no such node or field. */
        bool set_field(std::string_view id, std::string_view field, const nlohmann::ordered_json& value);

        /** @brief Removes the field @p field of the node @p id (an optional one, such as a slot's keyword). */
        bool clear_field(std::string_view id, std::string_view field);

        /**
         * @brief Feeds the input @p input of the node @p id from @p source
         *        (a node's value, swizzled or not).
         * @return false (nothing changed) when either node is missing, the
         *         node's type has no such input, or the source is the node
         *         itself or depends on it (a cycle).
         */
        bool connect(std::string_view id, std::string_view input, const material_graph_reference& source);

        /** @brief Sets the input @p input of the node @p id to a literal (a number, or an array of 2 to 4). */
        bool set_input_literal(std::string_view id, std::string_view input, const nlohmann::ordered_json& value);

        /** @brief Leaves the input @p input of the node @p id unset. */
        bool clear_input(std::string_view id, std::string_view input);

        /** @brief What feeds the input @p input of the node @p id: a reference, a literal, or null when unset. */
        nlohmann::ordered_json input(std::string_view id, std::string_view input) const;

        /** @brief Drives the output @p output from @p source; false when there is no such output or node. */
        bool connect_output(std::string_view output, const material_graph_reference& source);

        /** @brief Sets the output @p output to a literal; false when there is no such output. */
        bool set_output_literal(std::string_view output, const nlohmann::ordered_json& value);

        /** @brief Leaves the output @p output at its default. */
        bool clear_output(std::string_view output);

        /** @brief What drives the output @p output: a reference, a literal, or null when it keeps its default. */
        nlohmann::ordered_json output(std::string_view output) const;

        /** @brief Whether @p from's value reaches @p to through the inputs (so feeding @p from from @p to is a cycle).
         */
        bool depends_on(std::string_view from, std::string_view to) const;

        /** @brief The selected node's id; empty for none. */
        const std::string& selection() const noexcept
        {
            return m_selection;
        }

        /** @brief Selects the node @p id, or nothing for an unknown one. */
        void select(std::string_view id);

        /**
         * @brief The shader the graph generates (with @p label naming it in
         *        the source, its path), or nothing, with the generator's
         *        error and the node or output it names in @p diagnostic.
         */
        std::optional<assets::material_graph_shader> generate(std::string_view label,
                                                              material_graph_diagnostic& diagnostic) const;

    private:
        nlohmann::ordered_json* find_node(std::string_view id);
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

    /**
     * @brief Builds, in @p document, through its edits, the graph that
     *        reproduces the standard material — base colour, metalness,
     *        roughness, occlusion, normal and emissive, each with its map
     *        behind the standard material's keyword — for the editor's
     *        rehearsal and its tests: the graph a user would build from an
     *        empty one, whose generated shader is that of the engine's
     *        reference graph (the consumer native game's
     *        @c standard.matgraph.json).
     */
    void build_standard_material_graph(material_graph_document& document);
} // namespace editor
