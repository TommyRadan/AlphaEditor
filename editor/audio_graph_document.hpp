// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file audio_graph_document.hpp
 * @brief The audio graph editor's document: the procedural sound open in it
 *        (assets/audio_graph.hpp, a @c .audiograph.json of the content), its
 *        file, the selected node, the edits to its nodes, connections,
 *        constants and settings with their undo history, and the compile's
 *        verdict on it, with the node an error names.
 *
 * The document is the graph's JSON as the engine reads it, so a field the
 * editor does not know survives an edit and a save. A node's place on the
 * canvas is kept in its @c "editor" field, which the engine leaves to the
 * tools, so a saved graph opens where it was left and the engine loads it
 * unchanged. The node types, with the inputs (and their defaults), the
 * outputs and the settings each takes (@ref audio_graph_node_types), are
 * the engine's (assets/audio_graph.hpp).
 *
 * Device-free and ImGui-free, so the unit tests build, check, save and
 * reopen graphs with no engine; the Audio Graph panel
 * (@c audio_graph_panel.cpp) draws it, turns clicks and drags into its calls
 * and auditions it through the engine's mixer.
 */

#pragma once

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <assets/audio_graph.hpp>
#include <core/audio/audio_graph_voice.hpp>
#include <core/math/vec2.hpp>
#include <nlohmann/json.hpp>

namespace editor
{
    /** @brief An input of a node type: its name and the value it takes when left out. */
    struct audio_graph_input_spec
    {
        std::string_view name;
        float fallback{0.0f};
    };

    /** @brief What a node type's setting holds, for the panel to edit it with. */
    enum class audio_graph_setting_kind
    {
        /** @brief A parameter's or a trigger's name, which the game sets or fires it by. */
        name,
        /** @brief A clip, by VFS path or GUID. */
        clip,
        /** @brief A number (a parameter's @c default, @c min and @c max, a delay's @c max_time). */
        number,
        /** @brief true or false (a clip's @c loop and @c autoplay). */
        flag,
    };

    /** @brief One setting a node type takes, a field of the node beside its inputs. */
    struct audio_graph_setting
    {
        std::string_view name;
        audio_graph_setting_kind kind{audio_graph_setting_kind::number};
    };

    /**
     * @brief One type of node: its name, the menu group it is listed in, its
     *        inputs, its outputs (one, @c out, but a clip's @c left and
     *        @c right and the output's none) and its settings.
     */
    struct audio_graph_node_type
    {
        std::string_view name;
        std::string_view category;
        std::span<const audio_graph_input_spec> inputs;
        std::span<const std::string_view> outputs;
        std::span<const audio_graph_setting> settings;
    };

    /** @brief Every node type an audio graph has, in menu order. */
    std::span<const audio_graph_node_type> audio_graph_node_types();

    /** @brief The node type named @p name, or null. */
    const audio_graph_node_type* find_audio_graph_node_type(std::string_view name);

    /** @brief A node's output as an input names it: the node's id, and the output for a node of more than one. */
    struct audio_graph_source
    {
        std::string node;
        /** @brief Empty for the node's only output. */
        std::string output;
    };

    /** @brief The source an input's value @p value reads, or nothing for a constant or a value that is not one. */
    std::optional<audio_graph_source> parse_audio_graph_source(const nlohmann::ordered_json& value);

    /** @brief What the compile says of a graph: nothing wrong, or its message with the node it names, if any. */
    struct audio_graph_diagnostic
    {
        std::string message;
        /** @brief The id of the node the message names, or empty. */
        std::string node;
    };

    /**
     * @brief The node an error of @c assets::parse_audio_graph or
     *        @c assets::compile_audio_graph names (its @c "the node 'id'",
     *        @c "the nodes 'id'" or @c "the output 'id'"), with the message.
     */
    audio_graph_diagnostic diagnose_audio_graph_error(std::string_view error);

    /** @brief A parameter the graph offers the game, as its node declares it, for the audition's slider. */
    struct audio_graph_parameter_info
    {
        std::string name;
        float initial{0.0f};
        float min{0.0f};
        float max{1.0f};
    };

    /**
     * @brief One audio graph being edited, with its selection and its undo
     *        history.
     *
     * Every change goes through @ref modify (or one of the edits built on
     * it), which records the graph as it was before the first change since
     * the last @ref settle; the panel settles once no widget is held, so a
     * node dragged across many frames undoes as one step.
     */
    class audio_graph_document
    {
    public:
        /** @brief Starts an unsaved graph of one mono output node, @c out, with no history. */
        void reset();

        /**
         * @brief Opens the audio graph @p path (read through the VFS) in
         *        place of the one open now, with no history.
         * @return false, with @p error saying why and the open graph kept,
         *         when it cannot be read or is not an audio graph's JSON.
         */
        bool open(const std::string& path, std::string& error);

        /** @brief Writes the graph to its file; false, with @p error, when it has none or cannot be written. */
        bool save(std::string& error);

        /**
         * @brief Writes the graph to @p path (through the VFS) and makes it
         *        the graph's file; @p path ends in @c .audiograph.json.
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
         *        compile it again.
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
         *        (@ref unique_id of the type's name) and the settings it needs
         *        (a parameter's or a trigger's name the node's id, a
         *        parameter's range 0 to 1, a clip's @p clip), and selects it.
         * @return Its id, or empty (nothing added) for an unknown type.
         */
        std::string add_node(std::string_view type, const core::math::vec2& position, std::string_view clip = {});

        /** @brief Removes the node @p id, and every input that reads it (those inputs take their defaults). */
        bool remove_node(std::string_view id);

        /** @brief Moves the node @p id on the canvas. */
        bool move_node(std::string_view id, const core::math::vec2& position);

        /**
         * @brief Renames the node @p id to @p to, and every input that reads it.
         * @return false, with @p error, when @p to is empty or another node has it.
         */
        bool rename_node(std::string_view id, std::string_view to, std::string& error);

        /**
         * @brief Sets the setting @p setting of the node @p id to @p value
         *        (a string for a name or a clip, a number, a boolean).
         * @return false when there is no such node, its type has no such
         *         setting or @p value is not of its kind.
         */
        bool set_setting(std::string_view id, std::string_view setting, const nlohmann::ordered_json& value);

        /** @brief Removes the setting @p setting of the node @p id, which then takes the engine's default. */
        bool clear_setting(std::string_view id, std::string_view setting);

        /**
         * @brief Feeds the input @p input of the node @p id from @p source.
         * @return false (nothing changed) when either node is missing, the
         *         node's type has no such input, the source's node has no
         *         such output (an output node has none), or the connection
         *         would close a cycle the engine refuses; @p refusal, when
         *         given, then says which.
         */
        bool connect(std::string_view id,
                     std::string_view input,
                     const audio_graph_source& source,
                     std::string* refusal = nullptr);

        /** @brief Sets the input @p input of the node @p id to the constant @p value. */
        bool set_constant(std::string_view id, std::string_view input, float value);

        /** @brief Leaves the input @p input of the node @p id out, so it takes its default. */
        bool clear_input(std::string_view id, std::string_view input);

        /** @brief What feeds the input @p input of the node @p id: a source, a number, or null when left out. */
        nlohmann::ordered_json input(std::string_view id, std::string_view input) const;

        /**
         * @brief Whether a connection into @p to's @p input from @p from would
         *        close a cycle the engine refuses: one that passes through no
         *        delay's @c in. A delay reads its @c time when it is read and
         *        its @c in only when it is written, so a connection into its
         *        @c in closes none, and one into its @c time closes one when
         *        @p from reads the delay through inputs.
         */
        bool closes_cycle(std::string_view to, std::string_view input, std::string_view from) const;

        /** @brief The selected node's id; empty for none. */
        const std::string& selection() const noexcept
        {
            return m_selection;
        }

        /** @brief Selects the node @p id, or nothing for an unknown one. */
        void select(std::string_view id);

        /** @brief The parameters the graph's nodes declare, in node order, for the audition's sliders. */
        std::vector<audio_graph_parameter_info> parameters() const;

        /** @brief The triggers the graph's nodes declare, in node order, for the audition's buttons. */
        std::vector<std::string> triggers() const;

        /**
         * @brief The program the graph compiles to (with @p label naming it in
         *        an error), or nothing, with the parser's or the compile's
         *        error and the node it names in @p diagnostic; always nothing
         *        in a build of the engine without audio, which has no compiler.
         */
        std::optional<core::audio_graph_program> compile(std::string_view label,
                                                         audio_graph_diagnostic& diagnostic) const;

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
     * @brief Whether @p a and @p b are the same graph to the engine: the same
     *        nodes by id, whatever their order, each of the same type,
     *        settings and inputs (the editor's fields aside).
     */
    bool same_audio_graph(const assets::audio_graph& a, const assets::audio_graph& b);

    /**
     * @brief Builds, in @p document, from a new one, through its edits, one
     *        undo step each, the click of AlphaSamples' procedural audio
     *        demo (@c audio/graphs/click.audiograph.json): a pitch parameter
     *        and a click trigger driving two envelopes over a triangle and a
     *        noise, mixed, turned down and played as the output; for the
     *        editor's rehearsal and its tests. Its nodes are the content's,
     *        the output first, as a new graph has it.
     * @return The graph's text after each step, the first the new graph's.
     */
    std::vector<std::string> build_click_audio_graph(audio_graph_document& document);
} // namespace editor
