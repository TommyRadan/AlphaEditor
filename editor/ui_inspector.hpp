// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file ui_inspector.hpp
 * @brief The UI Designer inspector's model beyond a widget's rect and look:
 *        the palette of every widget kind with each one's starting fields,
 *        the layout properties (flex, grid and a child's place in either)
 *        a widget sets as its own declarations, and a label's text key
 *        looked up in the content's string tables in a chosen locale.
 *
 * A layout property is a stylesheet property (rendering_engine/ui/
 * stylesheet.hpp) the inspector writes into the widget's @c inline_style,
 * so it wins over every rule as an HTML @c style attribute does; clearing
 * it leaves the rules to set it. A text key is looked up as the engine's
 * localisation does (runtime/localization.hpp): in the locale, then each
 * locale it falls back to (@c "pt-br", then @c "pt"), then the default
 * locale.
 *
 * Device-free and ImGui-free, so the unit tests check it with no engine;
 * the UI Designer panel (@c ui_designer_panel.cpp) draws it.
 */

#pragma once

#include <cstddef>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <rendering_engine/ui/document.hpp>

namespace assets
{
    struct asset_database;
} // namespace assets

namespace editor
{
    /** @brief Every widget kind, in the order the palette lists them. */
    std::span<const rendering_engine::ui::widget_kind> widget_palette();

    /**
     * @brief A new widget of @p kind named @p name, with what makes it show
     *        and work at once: a caption, a value, a range, a placeholder,
     *        a number of items, and a size that fits it.
     */
    rendering_engine::ui::widget make_widget(rendering_engine::ui::widget_kind kind, std::string name);

    /** @brief How the inspector edits a layout property. */
    struct layout_property
    {
        std::string_view property;
        /** @brief The values it takes, for a choice; empty for a length or a number typed. */
        std::vector<std::string_view> choices;
        /** @brief Where it applies: to a flex container, a grid container, or a child of either (any widget). */
        enum class scope : std::uint8_t
        {
            container,
            flex,
            grid,
            item,
        };
        scope applies{scope::item};
    };

    /** @brief The layout properties the inspector offers, containers' first. */
    std::span<const layout_property> layout_properties();

    /**
     * @brief The declarations that name the shape a shape widget (or a
     *        panel) draws in place of its box: the shape, a line's or
     *        polygon's points, an arc's start, sweep and value, and an open
     *        stroke's caps.
     */
    std::span<const layout_property> shape_properties();

    /** @brief The value of the declaration @p property among @p entry's own; nothing when it sets none. */
    std::optional<std::string> inline_value(const rendering_engine::ui::widget& entry, std::string_view property);

    /**
     * @brief Sets @p property to @p value among @p entry's own declarations
     *        (replacing one it has); false, changing nothing, with @p error
     *        set, for a declaration the engine does not read.
     */
    bool set_inline_value(rendering_engine::ui::widget& entry,
                          std::string_view property,
                          std::string_view value,
                          std::string& error);

    /** @brief Removes @p property from @p entry's own declarations; false when it sets none. */
    bool clear_inline_value(rendering_engine::ui::widget& entry, std::string_view property);

    /** @brief The content's string tables merged by locale: each locale's text by key. */
    struct string_tables
    {
        std::map<std::string, std::map<std::string, std::string>> locales;
    };

    /**
     * @brief Reads every string table @p database lists (the @c strings
     *        importer) from its content root, merged by locale; a table that does not
     *        read is skipped.
     */
    string_tables load_string_tables(const assets::asset_database& database);

    /** @brief The locales @p tables holds, in order. */
    std::vector<std::string> table_locales(const string_tables& tables);

    /**
     * @brief The text of @p key in @p locale, else in each locale it falls
     *        back to, else in @p default_locale; nothing when none holds it.
     */
    std::optional<std::string> text_for_key(const string_tables& tables,
                                            std::string_view key,
                                            std::string_view locale,
                                            std::string_view default_locale = "en");
} // namespace editor
