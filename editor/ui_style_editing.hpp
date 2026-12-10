// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file ui_style_editing.hpp
 * @brief The UI Designer's stylesheet editing: the edits to a document's
 *        own rules (rendering_engine/ui/stylesheet.hpp) — rules added,
 *        removed, moved and given selectors, their declarations set and
 *        removed, the @c :root variables set, renamed and removed — each
 *        checked against the engine's reader, and the computed style of a
 *        widget explained property by property: the value each property
 *        takes and where it came from (a rule of a sheet, the widget's own
 *        declarations, its parent, or nothing), with states forced on it.
 *
 * The edits work on a @c rendering_engine::ui::stylesheet, the document's
 * @c rules, which the designer hands them through its history
 * (@c ui_designer::modify), so each is an undo step and saves with the
 * document. The explanation follows the engine's cascade
 * (@c rendering_engine::ui::style_document): the document's named styles,
 * then its stylesheets in order, then its own rules, the winner of a
 * property the declaration of the most specific selector and, among
 * equals, the last; a widget's own declarations over every rule; a
 * property that inherits taken from the parent when nothing sets it.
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

#include <rendering_engine/ui/document.hpp>
#include <rendering_engine/ui/stylesheet.hpp>

namespace editor
{
    /** @brief The selectors @p text lists (@c "button, panel.primary:hover"), or nothing with @p error set. */
    std::optional<std::vector<rendering_engine::ui::selector>> parse_selectors(std::string_view text,
                                                                               std::string& error);

    /** @brief @p selectors as a stylesheet writes them, comma-separated: what @ref parse_selectors reads back. */
    std::string selectors_text(std::span<const rendering_engine::ui::selector> selectors);

    /**
     * @brief Whether @p value is one @p property takes, as the engine reads
     *        a declaration; false, with @p error saying why, for a property
     *        no stylesheet sets or a value it does not take.
     */
    bool check_declaration(std::string_view property, std::string_view value, std::string& error);

    /** @brief Appends a rule for @p selector_text with no declarations; its index, or nothing with @p error set. */
    std::optional<std::size_t>
    add_rule(rendering_engine::ui::stylesheet& sheet, std::string_view selector_text, std::string& error);

    /** @brief Removes the rule @p rule; false when there is none. */
    bool remove_rule(rendering_engine::ui::stylesheet& sheet, std::size_t rule);

    /** @brief Moves the rule @p rule to @p to, its place in the cascade; false when either is out of range. */
    bool move_rule(rendering_engine::ui::stylesheet& sheet, std::size_t rule, std::size_t to);

    /** @brief Gives the rule @p rule the selectors @p text lists; false, changing nothing, with @p error set. */
    bool set_rule_selectors(rendering_engine::ui::stylesheet& sheet,
                            std::size_t rule,
                            std::string_view text,
                            std::string& error);

    /**
     * @brief Sets the declaration @p index of the rule @p rule to
     *        @p property: @p value (appending one when @p index is the
     *        count); false, changing nothing, with @p error set, for no such
     *        rule or a declaration the engine does not read.
     */
    bool set_declaration(rendering_engine::ui::stylesheet& sheet,
                         std::size_t rule,
                         std::size_t index,
                         std::string_view property,
                         std::string_view value,
                         std::string& error);

    /** @brief Removes the declaration @p index of the rule @p rule; false when there is none. */
    bool remove_declaration(rendering_engine::ui::stylesheet& sheet, std::size_t rule, std::size_t index);

    /**
     * @brief Sets the variable @p name (with or without its leading
     *        @c --) to @p value; false, with @p error set, for an empty name
     *        or value.
     */
    bool set_variable(rendering_engine::ui::stylesheet& sheet,
                      std::string_view name,
                      std::string_view value,
                      std::string& error);

    /** @brief Renames the variable @p name to @p to; false for none, an empty name or one taken. */
    bool rename_variable(rendering_engine::ui::stylesheet& sheet, std::string_view name, std::string_view to);

    /** @brief Removes the variable @p name; false when there is none. */
    bool remove_variable(rendering_engine::ui::stylesheet& sheet, std::string_view name);

    /** @brief A stylesheet a document lists, by its path, as read; nothing for one that did not read. */
    struct loaded_stylesheet
    {
        std::string path;
        std::optional<rendering_engine::ui::stylesheet> sheet;
        /** @brief Why it did not read; empty when it did. */
        std::string error;
    };

    /** @brief Reads each stylesheet @p doc lists, through the VFS, in its cascade order. */
    std::vector<loaded_stylesheet> load_stylesheets(const rendering_engine::ui::document& doc);

    /** @brief One property of a widget's computed style and where its value came from. */
    struct style_explanation
    {
        std::string property;
        /** @brief The value as written, its variables resolved where the sheets define them. */
        std::string value;
        /**
         * @brief Where it came from: @c "rule 2 (panel:hover)" of the document,
         *        @c "ui/theme.uistyle, rule 1 (button)", @c "style 'title'",
         *        @c "the widget's own", or @c "inherited from 'menu'".
         */
        std::string origin;
    };

    /**
     * @brief Every property the cascade sets on the widget at @p path of
     *        @p doc, or that it inherits, with its winning value and its
     *        origin, in property order, the widget in the states
     *        @p forced (and its ancestors in none): what the panel's computed
     *        style lists. Empty for no such widget.
     */
    std::vector<style_explanation> explain_style(const rendering_engine::ui::document& doc,
                                                 std::span<const loaded_stylesheet> sheets,
                                                 const std::vector<std::size_t>& path,
                                                 rendering_engine::ui::state_flags forced);

    /**
     * @brief The computed style of every widget of @p doc in paint order, as
     *        the engine styles it with @p sheets, the widget at @p path in
     *        the states @p forced: what the canvas previews.
     */
    std::vector<rendering_engine::ui::computed_style> preview_styles(const rendering_engine::ui::document& doc,
                                                                     std::span<const loaded_stylesheet> sheets,
                                                                     const std::vector<std::size_t>& path,
                                                                     rendering_engine::ui::state_flags forced);
} // namespace editor
