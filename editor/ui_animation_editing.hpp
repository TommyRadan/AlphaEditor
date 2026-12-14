// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file ui_animation_editing.hpp
 * @brief The UI Designer's animation timeline: the edits of a document's
 *        keyframed animations (rendering_engine/ui/ui_animation.hpp) and the
 *        styles a document shows at a time of one, for the canvas's preview.
 *
 * An animation is a duration, tracks and events; a track keys one animated
 * property (@c rendering_engine::ui::transitioned_properties) of one widget,
 * by its name, its keys in time order, each eased in from the key before
 * along its curve. The edits keep those rules: a key set at a time another
 * key holds replaces it, a moved key goes to its place in the order, and an
 * animation's name is unique in its document. A widget renamed in the
 * designer takes its tracks with it (@ref rename_track_widget).
 *
 * The preview samples every track at the time and writes it over the
 * widgets' styles, as the runtime does while it plays the animation.
 *
 * Device-free and ImGui-free, so the unit tests check it with no engine;
 * the UI Designer panel (@c ui_designer_panel.cpp) draws it.
 */

#pragma once

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <core/math/easing.hpp>
#include <rendering_engine/ui/document.hpp>
#include <rendering_engine/ui/transitions.hpp>
#include <rendering_engine/ui/ui_animation.hpp>

namespace editor
{
    /** @brief The time an animation lasts: its duration, else its last key's or event's time. */
    float animation_length(const rendering_engine::ui::ui_animation& animation);

    /** @brief A name for a new animation of @p doc: @p base, else @p base with the first number free. */
    std::string unique_animation_name(const rendering_engine::ui::document& doc, std::string_view base);

    /** @brief The animation of @p doc named @p name, or null. */
    rendering_engine::ui::ui_animation* find_animation(rendering_engine::ui::document& doc, std::string_view name);
    const rendering_engine::ui::ui_animation* find_animation(const rendering_engine::ui::document& doc,
                                                             std::string_view name);

    /**
     * @brief Renames the animation @p from of @p doc to @p to; false, with
     *        @p error, for an empty name, one another animation has, or no
     *        animation named @p from.
     */
    bool rename_animation(rendering_engine::ui::document& doc,
                          std::string_view from,
                          std::string_view to,
                          std::string& error);

    /** @brief The track of @p animation keying @p property of @p widget, or null. */
    rendering_engine::ui::ui_animation_track*
    find_track(rendering_engine::ui::ui_animation& animation, std::string_view widget, std::string_view property);

    /**
     * @brief The track of @p animation keying @p property of @p widget, added
     *        when it has none; null, with @p error, for a property no
     *        transition animates.
     */
    rendering_engine::ui::ui_animation_track* ensure_track(rendering_engine::ui::ui_animation& animation,
                                                           std::string_view widget,
                                                           std::string_view property,
                                                           std::string& error);

    /**
     * @brief Sets a key of @p track at @p time (clamped at zero): the key a
     *        twentieth of a millisecond away replaced, else a new one at its
     *        place in the order.
     * @return Its index.
     */
    std::size_t set_key(rendering_engine::ui::ui_animation_track& track,
                        float time,
                        const rendering_engine::ui::style_values& value,
                        core::math::easing curve);

    /**
     * @brief Moves key @p index of @p track to @p time (clamped at zero),
     *        keeping the order; onto another key's time, it replaces that key.
     * @return Its new index.
     */
    std::size_t move_key(rendering_engine::ui::ui_animation_track& track, std::size_t index, float time);

    /**
     * @brief Removes key @p key of track @p track of @p animation, and the
     *        track with it when it was its last (the engine reads no track
     *        without keys).
     * @return Whether the track went too; false, changing nothing, for an
     *         index out of range as well.
     */
    bool remove_key(rendering_engine::ui::ui_animation& animation, std::size_t track, std::size_t key);
    /** @brief The time of @p animation's last key or event; zero for none. */
    float last_key_time(const rendering_engine::ui::ui_animation& animation);
    /**
     * @brief Sets @p animation's duration to @p length, kept at or after its
     *        last key and event (the engine reads no animation that ends
     *        before them). @return The duration set.
     */
    float set_animation_length(rendering_engine::ui::ui_animation& animation, float length);
    /**
     * @brief @p time kept within @p animation: from zero to its duration
     *        (zero for an animation of no length, which must be lengthened
     *        before it takes a key or an event past its start).
     */
    float clamp_to_animation(const rendering_engine::ui::ui_animation& animation, float time);

    /**
     * @brief A key being moved: which track of its animation it is on, that
     *        track as the move found it and the key's index there. Each step
     *        of the move places the key from them (@ref apply_key_move), so
     *        a key it passes over stays. A move of a key on another track is
     *        another move.
     */
    struct key_move
    {
        std::size_t track{0};
        rendering_engine::ui::ui_animation_track found;
        std::size_t index{0};
    };

    /**
     * @brief Puts the track of @p animation that @p move is on back as the
     *        move found it and moves the key to @p time there (kept within
     *        the animation, @ref clamp_to_animation; onto another key's time,
     *        it replaces that key); no other track changes.
     * @return The key's index now; @p move's index, changing nothing, when
     *         @p animation has no such track.
     */
    std::size_t apply_key_move(rendering_engine::ui::ui_animation& animation, const key_move& move, float time);
    /**
     * @brief Adds an event named @p name at @p time, kept within the
     *        animation (@ref clamp_to_animation), to @p animation, in time
     *        order. @return Its index.
     */
    std::size_t add_event(rendering_engine::ui::ui_animation& animation, float time, std::string name);

    /** @brief Points every track of @p doc's animations on the widget @p from at @p to. @return How many. */
    std::size_t rename_track_widget(rendering_engine::ui::document& doc, std::string_view from, std::string_view to);

    /**
     * @brief @p styles (one per widget of @p doc in paint order) with every
     *        track of @p animation sampled at @p time written over its
     *        widget's, as the runtime does while it plays it; a track whose
     *        widget the document lacks is left out.
     */
    std::vector<rendering_engine::ui::computed_style>
    animated_styles(const rendering_engine::ui::document& doc,
                    std::vector<rendering_engine::ui::computed_style> styles,
                    const rendering_engine::ui::ui_animation& animation,
                    float time);

    /** @brief How many numbers @p property's value has: 4 for a colour or a box, 2 for a translation, 1 otherwise. */
    std::size_t property_components(std::string_view property);

    /** @brief Every easing curve, in the order the engine lists them. */
    std::span<const core::math::easing> easing_curves();
} // namespace editor
