// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file sound_document.hpp
 * @brief The Sound panel's model: the sound container open in it
 *        (assets/sound_container.hpp, a @c .sound.json file), its file, the
 *        selected node, the edits to its tree with their undo history, the
 *        tree laid out as the panel lists it, and what auditioning it offers
 *        (its blend parameters and switches).
 *
 * The document holds the container as the engine reads it
 * (@c assets::sound_container), so a save writes it through
 * @c assets::write_sound_container and reads back as the same tree. A node is
 * named by its path, the index of each child from the root down (the root's
 * path is empty). The inspector edits a node through @ref sound_document::edit,
 * which hands it the node to change in place.
 *
 * Device-free and ImGui-free, so the unit tests build, check, save and
 * reopen containers with no engine; the Sound panel (@c sound_panel.cpp)
 * draws it and auditions it through the engine's sound player.
 */

#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <assets/sound_container.hpp>

namespace editor
{
    /** @brief A node of a sound container: the index of each child from the root down; empty for the root. */
    using sound_path = std::vector<std::size_t>;

    /** @brief One node as the panel lists the tree, depth first. */
    struct sound_row
    {
        sound_path path;
        /** @brief How deep it nests, the root at 0. */
        int depth{0};
        /** @brief Its type and what it plays: @c "random (3)", @c "clip footsteps/stone_1.ogg". */
        std::string label;
        /**
         * @brief What it is to its parent: its case under a switch, its weight
         *        under a random node (when not 1), its range under a blend;
         *        empty for the root and the rest.
         */
        std::string role;
    };

    /** @brief A switch the tree reads, with the cases its switch nodes name, in the order the tree holds them. */
    struct sound_switch
    {
        std::string name;
        std::vector<std::string> cases;
    };

    /** @brief A blend parameter the tree reads, with the span its children's ranges cover. */
    struct sound_parameter
    {
        std::string name;
        float min{0.0f};
        float max{1.0f};
    };

    /** @brief A node of @p type with what it needs to read back: a clip with no clip yet, a branch with no children. */
    assets::sound_node make_sound_node(assets::sound_node_type type);

    /** @brief @p node's label as the panel lists it (see @ref sound_row::label). */
    std::string describe_sound_node(const assets::sound_node& node);

    /** @brief One sound container being edited, with its selection and its undo history. */
    class sound_document
    {
    public:
        /** @brief Starts an unsaved container: a random node with one clip leaf, with no history. */
        void reset();

        /**
         * @brief Opens the container @p path (through the VFS) in place of the
         *        one open now, with no history.
         * @return false, with @p error saying why and the open container kept,
         *         when it cannot be read or is not a sound container.
         */
        bool open(const std::string& path, std::string& error);

        /** @brief Writes the container to its file; false, with @p error, when it has none or the write fails. */
        bool save(std::string& error);

        /** @brief Writes the container to @p path (through the VFS), which becomes its file. */
        bool save_as(const std::string& path, std::string& error);

        /** @brief Its file; empty while unsaved. */
        const std::string& path() const noexcept
        {
            return m_path;
        }

        /** @brief The container as edited. */
        const assets::sound_container& container() const noexcept
        {
            return m_container;
        }

        /** @brief The text a save writes (@c assets::write_sound_container). */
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

        /** @brief Puts the container back as it was before the last step. */
        void undo();

        /** @brief Makes the last step undone again. */
        void redo();

        /** @brief The node at @p path; null when there is none. */
        const assets::sound_node* node(const sound_path& path) const;

        /**
         * @brief The node at @p path to change in place, the container recorded
         *        first unless a change is open; null, recording nothing, when
         *        there is no such node.
         */
        assets::sound_node* edit(const sound_path& path);

        /** @brief Every node, depth first, the root first, as the panel lists them. */
        std::vector<sound_row> rows() const;

        /** @brief Adds a node of @p type as the last child of the node at @p parent, a branch, and selects it. */
        std::optional<sound_path> add_child(const sound_path& parent, assets::sound_node_type type);

        /** @brief Removes the node at @p path, not the root, with its children; false when there is none. */
        bool remove(const sound_path& path);

        /** @brief Moves the node at @p path to @p index among its siblings; its new path, or none. */
        std::optional<sound_path> move(const sound_path& path, std::size_t index);

        /**
         * @brief Gives the node at @p path the type @p type, keeping its other
         *        fields; false for its own type, or a clip when it has children.
         */
        bool set_type(const sound_path& path, assets::sound_node_type type);

        /** @brief The selected node; the root when nothing else is. */
        const sound_path& selection() const noexcept
        {
            return m_selection;
        }

        /** @brief Selects @p path, or the nearest node above it when it is none. */
        void select(const sound_path& path);

        /**
         * @brief The container as the engine reads it back from @ref text
         *        (@c assets::parse_sound_container, @p label naming it), or
         *        nothing, with the parser's error in @p error.
         */
        std::optional<assets::sound_container> parse(std::string_view label, std::string& error) const;

        /** @brief The blend parameters the tree's blend nodes read, each once, with the span of their ranges. */
        std::vector<sound_parameter> parameters() const;

        /** @brief The switches the tree's switch nodes read, each once, with their cases. */
        std::vector<sound_switch> switches() const;

    private:
        assets::sound_node* find_for_edit(const sound_path& path);
        void record();
        void changed() noexcept;

        assets::sound_container m_container;
        std::string m_path;
        sound_path m_selection;
        std::vector<assets::sound_node> m_undo;
        std::vector<assets::sound_node> m_redo;
        bool m_open_change{false};
        // Numbers the container's states, so the dirty state survives undo back to the saved one.
        std::size_t m_state{0};
        std::size_t m_next_state{1};
        std::size_t m_saved_state{0};
        std::vector<std::size_t> m_undo_states;
        std::vector<std::size_t> m_redo_states;
        std::size_t m_revision{0};
    };
} // namespace editor
