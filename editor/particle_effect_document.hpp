// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file particle_effect_document.hpp
 * @brief The Particle Effect panel's document: the effect open in it
 *        (assets/particle_effect.hpp, a @c .particles.json file), its
 *        file, the selected emitter, the edits to its parameters and
 *        emitters with their undo history, and the parser's verdict with
 *        the emitter its error names, as the panel shows it.
 *
 * The document is the effect's JSON as the engine reads it, so a key the
 * editor does not know survives an edit and a save. An emitter's value is
 * named by its path inside the emitter, its keys and array indices joined
 * by dots (@c "shape.radius", @c "forces.noise.strength",
 * @c "bursts.0.count"); a value the emitter leaves out reads as null and
 * takes the engine's default. The curves over life keep their keys in time
 * order, which the engine requires.
 *
 * Numbers are written as the shortest decimal that reads back as the same
 * float, so a value the panel sets reads back as it was set and the file
 * stays legible.
 *
 * Device-free and ImGui-free, so the unit tests build, check, save and
 * reopen effects with no engine; the Particle Effect panel
 * (@c particle_effect_panel.cpp) draws it and turns its widgets into its
 * calls.
 */

#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <assets/particle_effect.hpp>
#include <core/math/vec4.hpp>
#include <nlohmann/json.hpp>

namespace editor
{
    /** @brief What the parser says of an effect: its message, with the emitter it names (from 0), if any. */
    struct particle_effect_diagnostic
    {
        std::string message;
        std::optional<std::size_t> emitter;
    };

    /** @brief The emitter an error of @c assets::parse_particle_effect names ("'emitters[2].rate' ..." is 2). */
    particle_effect_diagnostic diagnose_particle_effect_error(std::string_view error);

    /** @brief The name a file gives @p shape (@c "disc", ...). */
    std::string_view particle_shape_name(assets::particle_shape shape) noexcept;

    /** @brief The name a file gives @p mode (@c "stretched", ...). */
    std::string_view particle_render_mode_name(assets::particle_render_mode mode) noexcept;

    /** @brief The name a file gives @p blend (@c "premultiplied", ...). */
    std::string_view particle_blend_name(assets::particle_blend blend) noexcept;

    /** @brief The name a file gives @p space (@c "world" or @c "local"). */
    std::string_view particle_space_name(assets::particle_space space) noexcept;

    /** @brief A collision mode's name as a file holds it: @c "depth" or @c "distance_field". */
    std::string_view particle_collision_mode_name(assets::particle_collision_mode mode) noexcept;

    /** @brief @p value as a file keeps it: the shortest decimal that reads back as the same float. */
    double stored_particle_number(float value);

    /** @brief The two curves over a particle's life an emitter has. */
    enum class particle_curve : unsigned char
    {
        /** @brief @c color_over_life: linear RGBA multipliers. */
        color,
        /** @brief @c size_over_life: size multipliers. */
        size,
    };

    /** @brief The key an emitter's JSON keeps @p curve under. */
    std::string_view particle_curve_key(particle_curve curve) noexcept;

    /**
     * @brief One particle effect being edited, with its selected emitter and
     *        its undo history.
     *
     * Every change goes through @ref modify (or one of the edits built on
     * it), which records the effect as it was before the first change since
     * the last @ref settle; the panel settles once no widget is held, so a
     * value dragged across many frames undoes as one step.
     */
    class particle_effect_document
    {
    public:
        /** @brief Starts an empty, unsaved effect: no parameters and no emitters, with no history. */
        void reset();

        /**
         * @brief Opens the effect @p path (through the VFS) in place of the
         *        one open now, with no history.
         * @return false, with @p error saying why and the open effect kept,
         *         when it cannot be read or is not a JSON object.
         */
        bool open(const std::string& path, std::string& error);

        /** @brief Writes the effect to its file; false, with @p error, when it has none or cannot be written. */
        bool save(std::string& error);

        /** @brief Writes the effect to @p path (through the VFS), ending in @c .particles.json, and makes it its file.
         */
        bool save_as(const std::string& path, std::string& error);

        /** @brief The file the effect came from or was saved to; empty for a new one. */
        const std::string& path() const noexcept
        {
            return m_path;
        }

        /** @brief The effect's JSON as it is now. */
        const nlohmann::ordered_json& content() const noexcept
        {
            return m_json;
        }

        /** @brief The effect's JSON text, as @ref save writes it. */
        std::string text() const;

        /** @brief Whether the effect changed since it was opened or last saved. */
        bool is_dirty() const noexcept
        {
            return m_state != m_saved_state;
        }

        /** @brief A number that changes with every change to the effect, for a view to tell when to check it again. */
        std::size_t revision() const noexcept
        {
            return m_revision;
        }

        /** @brief The effect, to change: records it for undo first unless a change is already open. */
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

        /** @brief Puts the effect back as it was before the last change; the selection stays on an emitter. */
        void undo();

        /** @brief Makes the last undone change again. */
        void redo();

        // -- Parameters -----------------------------------------------------------

        std::size_t parameter_count() const;

        /** @brief The name of parameter @p index (in the file's order), or empty. */
        std::string parameter_name(std::size_t index) const;

        /** @brief The kind of parameter @p index: a number, a vector of three or a colour of four. */
        assets::particle_parameter_kind parameter_kind(std::size_t index) const;

        /** @brief The default of parameter @p index: a number in x, a vector in xyz, a colour in xyzw. */
        core::math::vec4 parameter_value(std::size_t index) const;

        /**
         * @brief Adds the parameter @p name of @p kind with @p value as its
         *        default (a number in x, a vector in xyz, a colour in xyzw).
         * @return false (nothing changed) for an empty name, one the effect
         *         already has, or a full list.
         */
        bool add_parameter(std::string_view name, assets::particle_parameter_kind kind, const core::math::vec4& value);

        /** @brief Sets the default of parameter @p index, keeping its kind. */
        bool set_parameter_value(std::size_t index, const core::math::vec4& value);

        /**
         * @brief Renames parameter @p index to @p name, keeping its place and
         *        every binding to it; false for an empty name or one taken.
         */
        bool rename_parameter(std::size_t index, std::string_view name);

        /** @brief Removes parameter @p index and every emitter's binding to it. */
        bool remove_parameter(std::size_t index);

        // -- Emitters -------------------------------------------------------------

        std::size_t emitter_count() const;

        /** @brief The name of emitter @p emitter, or "emitter <n>" when it has none. */
        std::string emitter_name(std::size_t emitter) const;

        /**
         * @brief Adds an emitter named @p name (made unique among the
         *        emitters) with the engine's defaults, after the others, and
         *        selects it.
         * @return Its index, or nothing when the effect holds its most.
         */
        std::optional<std::size_t> add_emitter(std::string_view name);

        /** @brief Adds a copy of emitter @p emitter after it, renamed, and selects it; its index, or nothing. */
        std::optional<std::size_t> duplicate_emitter(std::size_t emitter);

        /** @brief Removes emitter @p emitter. */
        bool remove_emitter(std::size_t emitter);

        /** @brief Moves emitter @p emitter to @p to among the emitters, keeping it selected. */
        bool move_emitter(std::size_t emitter, std::size_t to);

        /** @brief The value at @p path in emitter @p emitter (see the file comment), or null when it has none. */
        const nlohmann::ordered_json* emitter_value(std::size_t emitter, std::string_view path) const;

        /**
         * @brief Sets the value at @p path in emitter @p emitter, making the
         *        objects on the way; null removes it, and the objects it
         *        leaves empty with it. An array index on the way must exist.
         * @return false (nothing changed) for an unknown emitter or a path
         *         through something that is not an object or array.
         */
        bool set_emitter_value(std::size_t emitter, std::string_view path, const nlohmann::ordered_json& value);

        /** @brief @ref set_emitter_value with a number, written as @ref stored_particle_number. */
        bool set_emitter_number(std::size_t emitter, std::string_view path, float value);

        /** @brief Sets a [min, max] range at @p path (@c "lifetime", ...). */
        bool set_emitter_range(std::size_t emitter, std::string_view path, const assets::particle_range& range);

        /** @brief Sets a vector of three at @p path (@c "forces.gravity", ...). */
        bool set_emitter_vec3(std::size_t emitter, std::string_view path, const core::math::vec3& value);

        /** @brief Sets the start colour: one colour when @p min and @p max are the same, else the two to draw between.
         */
        bool set_emitter_color(std::size_t emitter, const core::math::vec4& min, const core::math::vec4& max);

        /**
         * @brief Appends @p item to the array at @p path in emitter
         *        @p emitter (@c "bursts", @c "forces.attractors"), making it.
         * @return The item's index, or nothing for an unknown emitter or a
         *         value there that is not an array.
         */
        std::optional<std::size_t>
        add_emitter_item(std::size_t emitter, std::string_view path, const nlohmann::ordered_json& item);

        /** @brief Removes item @p index of the array at @p path, and the array with its last item. */
        bool remove_emitter_item(std::size_t emitter, std::string_view path, std::size_t index);

        /** @brief The property of emitter @p emitter bound to the parameter @p property names, or empty. */
        std::string binding(std::size_t emitter, assets::particle_property property) const;

        /** @brief Binds @p property of emitter @p emitter to the parameter @p parameter; empty unbinds it. */
        bool set_binding(std::size_t emitter, assets::particle_property property, std::string_view parameter);

        // -- Curves over life -----------------------------------------------------

        std::size_t curve_key_count(std::size_t emitter, particle_curve curve) const;

        /** @brief The time of key @p key of @p curve; 0 when there is none. */
        float curve_key_time(std::size_t emitter, particle_curve curve, std::size_t key) const;

        /** @brief The value of key @p key of @p curve (a size key's in x); white when there is none. */
        core::math::vec4 curve_key_value(std::size_t emitter, particle_curve curve, std::size_t key) const;

        /**
         * @brief Adds a key to @p curve at @p time (clamped to 0 to 1) with
         *        @p value (a size key's in x), in time order.
         * @return Its index, or nothing for an unknown emitter or a full curve.
         */
        std::optional<std::size_t>
        add_curve_key(std::size_t emitter, particle_curve curve, float time, const core::math::vec4& value);

        /**
         * @brief Sets key @p key of @p curve to @p time (clamped to 0 to 1)
         *        and @p value, keeping the keys in time order.
         * @return Its index in that order, or nothing for an unknown key.
         */
        std::optional<std::size_t> set_curve_key(
            std::size_t emitter, particle_curve curve, std::size_t key, float time, const core::math::vec4& value);

        /** @brief Removes key @p key of @p curve, and the curve with its last key. */
        bool remove_curve_key(std::size_t emitter, particle_curve curve, std::size_t key);

        // -- Selection ------------------------------------------------------------

        /** @brief The selected emitter, if any. */
        std::optional<std::size_t> selected() const noexcept
        {
            return m_selected;
        }

        /** @brief Selects emitter @p emitter; an unknown one selects none. */
        void select(std::optional<std::size_t> emitter);

        // -- The engine's reading -------------------------------------------------

        /**
         * @brief The effect as the engine reads it (with @p label naming it,
         *        its path), or nothing, with the parser's error and the emitter
         *        it names in @p diagnostic.
         */
        std::optional<assets::particle_effect> parse(std::string_view label,
                                                     particle_effect_diagnostic& diagnostic) const;

    private:
        const nlohmann::ordered_json* find_emitter(std::size_t emitter) const;
        // The emitter @p emitter (which exists), to change: opens a change first (see modify).
        nlohmann::ordered_json& emitter_for_edit(std::size_t emitter);
        // A name among the emitters' that no other emitter has, @p name or @p name with a number.
        std::string unique_emitter_name(std::string_view name) const;
        void changed() noexcept;

        nlohmann::ordered_json m_json;
        std::string m_path;
        std::optional<std::size_t> m_selected;
        std::vector<nlohmann::ordered_json> m_undo;
        std::vector<nlohmann::ordered_json> m_redo;
        bool m_open_change{false};
        // Numbers the effect's states, so the dirty state survives undo back to the saved one.
        std::size_t m_state{0};
        std::size_t m_next_state{1};
        std::size_t m_saved_state{0};
        std::vector<std::size_t> m_undo_states;
        std::vector<std::size_t> m_redo_states;
        std::size_t m_revision{0};
    };

    /**
     * @brief Builds @p effect in @p document from an empty one through the
     *        document's edits alone, as the panel makes them: its parameters
     *        with their defaults, then each emitter, every one of its values,
     *        its bursts, curve keys, attractors and bindings.
     *
     * The document then reads back (@ref particle_effect_document::parse) as
     * an effect equal to @p effect, which the Particle Effect panel's
     * rehearsal and the unit tests hold the edits to on the samples' effects.
     */
    void rebuild_particle_effect(particle_effect_document& document, const assets::particle_effect& effect);
} // namespace editor
