// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file ui_preview.hpp
 * @brief The UI Designer canvas's previews: the screens a document is laid
 *        out on side by side, each a size in pixels, a scale (the display's
 *        pixels per UI point times the game's @c ui.scale) and the display's
 *        safe area with the margin a @c safe-area widget keeps from it, and
 *        the text a widget shows in a chosen locale, with the direction each
 *        of its lines reads in.
 *
 * A preview lays its document out as the runtime does on that screen
 * (@c rendering_engine::ui::place_document with a @c layout_context), so a
 * flex or grid container is laid out at the preview's size, a widget whose
 * style sets @c safe-area is inset by the safe area, and every rect is in
 * the preview's pixels. A widget's text is its text key's in the locale
 * (looked up as the localisation does, @ref text_for_key) when it has a key
 * the tables hold, else its own text; each line reads in the direction of
 * its first strong character (@c assets::bidi_levels), and a right-to-left
 * line is aligned to the right edge of the block, as a label draws it.
 *
 * Device-free and ImGui-free, so the unit tests check it with no engine;
 * the UI Designer panel (@c ui_designer_panel.cpp) draws it.
 */

#pragma once

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <core/math/vec2.hpp>
#include <editor/ui_designer.hpp>
#include <editor/ui_inspector.hpp>
#include <rendering_engine/ui/document.hpp>
#include <rendering_engine/ui/layout_rect.hpp>
#include <rendering_engine/ui/stylesheet.hpp>

namespace editor
{
    /** @brief A screen the canvas previews a document on. */
    struct ui_preview
    {
        /** @brief Its name in the panel: a preset's, or empty for a custom size. */
        std::string name;
        /** @brief The drawable, in pixels. */
        float width{1280.0f};
        float height{720.0f};
        /** @brief Pixels per UI point. */
        float scale{1.0f};
        /** @brief The pixels of each edge of the drawable outside the display's safe area. */
        rendering_engine::ui::box_sides safe_area;
        /** @brief Points a @c safe-area widget keeps from the safe area's edges besides. */
        float safe_area_margin{0.0f};

        bool operator==(const ui_preview&) const = default;
    };

    /** @brief The screens the panel offers: desktop resolutions, a 4K display at twice the scale, and phones. */
    std::span<const ui_preview> preview_presets();

    /**
     * @brief @p preview made valid: a size of at least 16 pixels a side, a
     *        scale between 0.25 and 8, and a safe area that leaves at least
     *        a pixel of the drawable on each axis.
     */
    ui_preview clamped(ui_preview preview);

    /** @brief The size and name the panel shows for @p preview: "1280 x 720 @2x" or its preset's name. */
    std::string preview_label(const ui_preview& preview);

    /** @brief What @p preview lays a document out against. */
    rendering_engine::ui::layout_context preview_context(const ui_preview& preview);

    /** @brief @p preview's drawable, in pixels. */
    core::math::vec2 preview_drawable(const ui_preview& preview);

    /** @brief The display's safe area of @p preview, in its pixels. */
    rendering_engine::ui::rect safe_area_rect(const ui_preview& preview);

    /** @brief Where a @c safe-area widget of @p preview is placed: the safe area inset by its margin, in pixels. */
    rendering_engine::ui::rect safe_area_content_rect(const ui_preview& preview);

    /**
     * @brief Every widget of @p doc, with @p styles (one per widget in paint
     *        order), placed on @p preview as the runtime places it there.
     */
    std::vector<rendering_engine::ui::placed_widget>
    place_preview(const rendering_engine::ui::document& doc,
                  std::span<const rendering_engine::ui::computed_style> styles,
                  const ui_preview& preview);

    /**
     * @brief The topmost widget of @p placed (as @ref place_preview gives
     *        them) under @p point, in the preview's pixels, its clip
     *        respected; nothing when none is.
     */
    std::optional<widget_path> preview_hit_test(std::span<const rendering_engine::ui::placed_widget> placed,
                                                const ui_preview& preview,
                                                const core::math::vec2& point);

    /** @brief A line of a widget's text and which way it reads. */
    struct preview_line
    {
        std::string text;
        bool right_to_left{false};
    };

    /** @brief The text a widget shows in a locale. */
    struct preview_text
    {
        /** @brief Its lines, split at @c '\\n'. */
        std::vector<preview_line> lines;
        /** @brief Whether it came from the widget's text key in the locale's table, rather than its own text. */
        bool from_key{false};
    };

    /** @brief Whether @p text's first strong character reads right to left. */
    bool reads_right_to_left(std::string_view text);

    /** @brief Whether @p locale's script reads right to left (@c "ar", @c "he", @c "fa-IR", ...). */
    bool right_to_left_locale(std::string_view locale);

    /**
     * @brief The text @p entry shows in @p locale: its text key's in
     *        @p tables when it has a key they hold there, else its own
     *        text; with no tables or an empty locale, its own text.
     */
    preview_text widget_preview_text(const rendering_engine::ui::widget& entry,
                                     const string_tables* tables,
                                     std::string_view locale);
} // namespace editor
