// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file sequence_document.hpp
 * @brief The Sequencer's document: the sequence open in it
 *        (assets/sequence.hpp, a @c .sequence.json file), its file, the
 *        selected track and key, the edits to its length, tracks and keys
 *        with their undo history, and the parser's verdict with the track
 *        its error names, as the panel shows it.
 *
 * The document is the sequence's JSON as the engine reads it, so a field the
 * editor does not know survives an edit and a save. Each track's keys are
 * kept in time order, which the engine sorts them into anyway, so a key is
 * named by its track's index and its own index in that order.
 *
 * Device-free and ImGui-free, so the unit tests build, check, save and
 * reopen sequences with no engine; the Sequencer panel
 * (@c sequencer_panel.cpp) draws it and turns clicks and drags into its
 * calls.
 */

#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <assets/sequence.hpp>
#include <core/math/quat.hpp>
#include <core/math/vec3.hpp>
#include <nlohmann/json.hpp>

namespace editor
{
    /** @brief What the parser says of a sequence: its message, with the track it names (from 0), if any. */
    struct sequence_diagnostic
    {
        std::string message;
        std::optional<std::size_t> track;
    };

    /** @brief The track (from 0) an error of @c assets::parse_sequence names ("track 3" is 2), with the message. */
    sequence_diagnostic diagnose_sequence_error(std::string_view error);

    /** @brief The fields a new key of a track of @p kind carries besides its time, so the sequence still parses. */
    nlohmann::ordered_json default_sequence_key(assets::sequence_track_kind kind);

    /** @brief The track and key selected in a sequence; a track with no key selected has no @c key. */
    struct sequence_selection
    {
        std::optional<std::size_t> track;
        std::optional<std::size_t> key;
    };

    /**
     * @brief One sequence being edited, with its selection and its undo
     *        history.
     *
     * Every change goes through @ref modify (or one of the edits built on
     * it), which records the sequence as it was before the first change
     * since the last @ref settle; the panel settles once no widget is held,
     * so a key dragged across many frames undoes as one step.
     */
    class sequence_document
    {
    public:
        /** @brief Starts an empty, unsaved sequence of five seconds, with no history. */
        void reset();

        /**
         * @brief Opens the sequence @p path (through the VFS) in place of the
         *        one open now, with no history.
         * @return false, with @p error saying why and the open sequence kept,
         *         when it cannot be read or is not a sequence's JSON.
         */
        bool open(const std::string& path, std::string& error);

        /** @brief Writes the sequence to its file; false, with @p error, when it has none or cannot be written. */
        bool save(std::string& error);

        /** @brief Writes the sequence to @p path (through the VFS), ending in @c .sequence.json, and makes it its file.
         */
        bool save_as(const std::string& path, std::string& error);

        /** @brief The file the sequence came from or was saved to; empty for a new one. */
        const std::string& path() const noexcept
        {
            return m_path;
        }

        /** @brief The sequence's JSON as it is now. */
        const nlohmann::ordered_json& content() const noexcept
        {
            return m_json;
        }

        /** @brief The sequence's JSON text, as @ref save writes it. */
        std::string text() const;

        /** @brief Whether the sequence changed since it was opened or last saved. */
        bool is_dirty() const noexcept
        {
            return m_state != m_saved_state;
        }

        /** @brief A number that changes with every change to the sequence, for a view to tell when to check it again.
         */
        std::size_t revision() const noexcept
        {
            return m_revision;
        }

        /** @brief The sequence, to change: records it for undo first unless a change is already open. */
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

        /** @brief Puts the sequence back as it was before the last change; the selection goes where it is gone. */
        void undo();

        /** @brief Makes the last undone change again. */
        void redo();

        // -- The sequence -------------------------------------------------------

        /** @brief Its length in seconds. */
        float length() const;

        /** @brief Sets its length; false (nothing changed) when it is not positive or a key lies beyond it. */
        bool set_length(float seconds);

        /** @brief The time of its last key, 0 without one: the shortest length it may take. */
        float last_key_time() const;

        // -- Tracks -------------------------------------------------------------

        std::size_t track_count() const;

        /** @brief The kind of track @p track (a track of an unknown type reads as a transform track). */
        assets::sequence_track_kind track_kind(std::size_t track) const;

        /** @brief The node track @p track drives; empty for a camera or event track. */
        std::string track_target(std::size_t track) const;

        /** @brief Whether track @p track, a transform track, eases its keys in and out. */
        bool track_smooth(std::size_t track) const;

        /** @brief A label for track @p track: its kind, and its target when it has one. */
        std::string track_label(std::size_t track) const;

        /**
         * @brief Adds a track of @p kind driving the node @p target (ignored
         *        for a camera or event track), with no keys, and selects it.
         * @return Its index.
         */
        std::size_t add_track(assets::sequence_track_kind kind, std::string_view target);

        /** @brief Removes track @p track with its keys. */
        bool remove_track(std::size_t track);

        /** @brief Moves track @p track to @p to among the tracks, keeping it selected. */
        bool move_track(std::size_t track, std::size_t to);

        /** @brief Sets the node track @p track drives; false for a camera or event track, or an empty name. */
        bool set_track_target(std::size_t track, std::string_view target);

        /** @brief Eases the keys of track @p track, a transform track, in and out, or not. */
        bool set_track_smooth(std::size_t track, bool smooth);

        // -- Keys ---------------------------------------------------------------

        std::size_t key_count(std::size_t track) const;

        /** @brief The key @p key of track @p track, or null. */
        const nlohmann::ordered_json* key(std::size_t track, std::size_t key) const;

        /** @brief The time of key @p key of track @p track; 0 when there is none. */
        float key_time(std::size_t track, std::size_t key) const;

        /**
         * @brief Adds a key to track @p track at @p time (clamped to the
         *        sequence) with @p fields besides its time (its kind's defaults
         *        when null), in time order, and selects it.
         * @return Its index, or nothing for an unknown track.
         */
        std::optional<std::size_t>
        add_key(std::size_t track, float time, const nlohmann::ordered_json& fields = nlohmann::ordered_json{});

        /** @brief Removes key @p key of track @p track. */
        bool remove_key(std::size_t track, std::size_t key);

        /**
         * @brief Moves key @p key of track @p track to @p time (clamped to the
         *        sequence), keeping the keys in time order.
         * @return Its index in that order, or nothing for an unknown key.
         */
        std::optional<std::size_t> move_key(std::size_t track, std::size_t key, float time);

        /** @brief Sets the field @p field of key @p key of track @p track (null removes it); not its time. */
        bool
        set_key_field(std::size_t track, std::size_t key, std::string_view field, const nlohmann::ordered_json& value);

        /**
         * @brief Records a node's local transform in track @p track, a
         *        transform track, at @p time: the key already there (within a
         *        hundredth of a second) takes the three channels, or a new key
         *        does; it is selected.
         * @return Its index, or nothing when the track is not a transform track.
         */
        std::optional<std::size_t> set_transform_key(std::size_t track,
                                                     float time,
                                                     const core::math::vec3& position,
                                                     const core::math::quat& rotation,
                                                     const core::math::vec3& scale);

        /** @brief The first transform track driving @p target, or nothing. */
        std::optional<std::size_t> transform_track_of(std::string_view target) const;

        // -- Selection ------------------------------------------------------------

        const sequence_selection& selection() const noexcept
        {
            return m_selection;
        }

        /** @brief Selects track @p track and, when given, its key @p key; an unknown one selects nothing there. */
        void select(std::optional<std::size_t> track, std::optional<std::size_t> key = std::nullopt);

        // -- The engine's reading -------------------------------------------------

        /**
         * @brief The sequence as the engine reads it (with @p label naming it,
         *        its path), or nothing, with the parser's error and the track it
         *        names in @p diagnostic.
         */
        std::optional<assets::sequence> parse(std::string_view label, sequence_diagnostic& diagnostic) const;

    private:
        const nlohmann::ordered_json* find_track(std::size_t track) const;
        // The track @p track (which exists), to change: opens a change first (see modify).
        nlohmann::ordered_json* find_track_for_edit(std::size_t track);
        // Sorts the keys of @p track by time, returning where the key that was at @p index went.
        static std::size_t sort_keys(nlohmann::ordered_json& track, std::size_t index);
        void changed() noexcept;

        nlohmann::ordered_json m_json;
        std::string m_path;
        sequence_selection m_selection;
        std::vector<nlohmann::ordered_json> m_undo;
        std::vector<nlohmann::ordered_json> m_redo;
        bool m_open_change{false};
        // Numbers the sequence's states, so the dirty state survives undo back to the saved one.
        std::size_t m_state{0};
        std::size_t m_next_state{1};
        std::size_t m_saved_state{0};
        std::vector<std::size_t> m_undo_states;
        std::vector<std::size_t> m_redo_states;
        std::size_t m_revision{0};
    };
} // namespace editor
