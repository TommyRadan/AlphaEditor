// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <doctest/doctest.h>

#include <algorithm>
#include <optional>
#include <string>
#include <vector>

#include <core/os/os.hpp>
#include <editor/ui_designer.hpp>
#include <editor/ui_style_editing.hpp>
#include <rendering_engine/ui/document.hpp>
#include <rendering_engine/ui/stylesheet.hpp>
#include <tests/support/test_support.hpp>

namespace
{
    namespace ui = rendering_engine::ui;

    // A menu group holding a play button (a panel of class "primary") with a label in it.
    ui::document menu_document()
    {
        ui::document doc;
        ui::widget menu;
        menu.kind = ui::widget_kind::group;
        menu.name = "menu";
        ui::widget play;
        play.kind = ui::widget_kind::panel;
        play.name = "play";
        play.classes = {"primary"};
        ui::widget caption;
        caption.kind = ui::widget_kind::label;
        caption.name = "caption";
        caption.text = "Play";
        play.children.push_back(caption);
        menu.children.push_back(play);
        doc.widgets.push_back(menu);
        return doc;
    }

    const editor::style_explanation* row(const std::vector<editor::style_explanation>& rows,
                                         const std::string& property)
    {
        const auto found =
            std::find_if(rows.begin(),
                         rows.end(),
                         [&property](const editor::style_explanation& each) { return each.property == property; });
        return found != rows.end() ? &*found : nullptr;
    }
} // namespace

TEST_CASE("ui style editing: selectors read and written back")
{
    std::string error;
    const std::optional<std::vector<ui::selector>> selectors =
        editor::parse_selectors("panel.primary:hover, #menu > label", error);
    REQUIRE_MESSAGE(selectors.has_value(), error);
    REQUIRE(selectors->size() == 2);
    CHECK(selectors->at(0).compounds.back().classes == std::vector<std::string>{"primary"});
    const std::string text = editor::selectors_text(*selectors);
    const std::optional<std::vector<ui::selector>> again = editor::parse_selectors(text, error);
    REQUIRE_MESSAGE(again.has_value(), error);
    CHECK(*again == *selectors);

    CHECK_FALSE(editor::parse_selectors("", error).has_value());
    CHECK_FALSE(editor::parse_selectors("panel { color: red }", error).has_value());
    CHECK_FALSE(editor::parse_selectors("panel:sleepy", error).has_value());
}

TEST_CASE("ui style editing: rules, declarations and variables, each checked against the engine's reader")
{
    ui::stylesheet sheet;
    std::string error;
    REQUIRE(editor::add_rule(sheet, "panel", error) == std::optional<std::size_t>{0});
    REQUIRE(editor::add_rule(sheet, "panel.primary:hover", error) == std::optional<std::size_t>{1});
    CHECK_FALSE(editor::add_rule(sheet, "panel:", error).has_value());

    REQUIRE_MESSAGE(editor::set_declaration(sheet, 0, 0, "background-color", "var(--accent)", error), error);
    REQUIRE_MESSAGE(editor::set_declaration(sheet, 0, 1, "border-radius", "6px", error), error);
    REQUIRE_MESSAGE(editor::set_declaration(sheet, 1, 0, "opacity", "0.5", error), error);
    CHECK_FALSE(editor::set_declaration(sheet, 0, 0, "colour", "red", error));
    CHECK(error.find("colour") != std::string::npos);
    CHECK_FALSE(editor::set_declaration(sheet, 0, 0, "opacity", "", error));
    CHECK_FALSE(editor::set_declaration(sheet, 0, 5, "opacity", "1", error));
    CHECK(sheet.rules[0].declarations.size() == 2);

    // Replaced in place, then removed.
    REQUIRE(editor::set_declaration(sheet, 0, 1, "border-radius", "8px", error));
    CHECK(sheet.rules[0].declarations[1].value == "8px");
    REQUIRE(editor::remove_declaration(sheet, 0, 1));
    CHECK_FALSE(editor::remove_declaration(sheet, 0, 1));

    // Variables, with or without their dashes, renamed and removed.
    REQUIRE(editor::set_variable(sheet, "accent", "#3080ff", error));
    CHECK(sheet.variables.at("--accent") == "#3080ff");
    CHECK_FALSE(editor::set_variable(sheet, "--", "red", error));
    CHECK_FALSE(editor::set_variable(sheet, "--gap", "", error));
    REQUIRE(editor::set_variable(sheet, "--radius", "4px", error));
    REQUIRE(editor::rename_variable(sheet, "--radius", "corner"));
    CHECK(sheet.variables.contains("--corner"));
    CHECK_FALSE(editor::rename_variable(sheet, "--corner", "--accent"));
    REQUIRE(editor::remove_variable(sheet, "--corner"));

    // Moved and given new selectors; the sheet the edits made is one the engine reads back alike.
    REQUIRE(editor::move_rule(sheet, 1, 0));
    CHECK(editor::selectors_text(sheet.rules[1].selectors) == "panel");
    REQUIRE(editor::set_rule_selectors(sheet, 1, "group, panel", error));
    CHECK(sheet.rules[1].selectors.size() == 2);
    CHECK_FALSE(editor::set_rule_selectors(sheet, 1, "group {", error));
    const std::optional<ui::stylesheet> read = ui::parse_stylesheet(ui::serialize_stylesheet(sheet), error);
    REQUIRE_MESSAGE(read.has_value(), error);
    CHECK(*read == sheet);
    REQUIRE(editor::remove_rule(sheet, 0));
    CHECK_FALSE(editor::remove_rule(sheet, 4));
    CHECK(sheet.rules.size() == 1);
}

TEST_CASE("ui style editing: a document's rules survive save and load, and undo restores them")
{
    const tests::temporary_directory directory;
    editor::ui_designer design;
    design.reset();
    std::string error;
    REQUIRE(editor::add_rule(design.modify().rules, "panel.primary", error).has_value());
    design.settle();
    const std::string before = ui::serialize_stylesheet(design.doc().rules);
    REQUIRE(editor::set_declaration(design.modify().rules, 0, 0, "opacity", "0.75", error));
    REQUIRE(editor::set_variable(design.modify().rules, "--accent", "#ff8000", error));
    design.settle();

    const std::string path = core::os::path_to_utf8(directory.path() / "menu.ui.json");
    REQUIRE_MESSAGE(design.save_as(path, error), error);
    editor::ui_designer reopened;
    REQUIRE_MESSAGE(reopened.open(path, error), error);
    CHECK(reopened.doc().rules == design.doc().rules);
    REQUIRE(reopened.doc().rules.rules.size() == 1);
    CHECK(reopened.doc().rules.rules[0].declarations.front().value == "0.75");
    CHECK(reopened.doc().rules.variables.at("--accent") == "#ff8000");

    design.undo();
    CHECK(ui::serialize_stylesheet(design.doc().rules) == before);
    design.redo();
    CHECK(design.doc().rules == reopened.doc().rules);
}

TEST_CASE("ui style editing: a forced state changes the computed style the canvas previews")
{
    ui::document doc = menu_document();
    std::string error;
    REQUIRE(editor::add_rule(doc.rules, "panel.primary", error).has_value());
    REQUIRE(editor::set_declaration(doc.rules, 0, 0, "opacity", "1", error));
    REQUIRE(editor::add_rule(doc.rules, "panel.primary:hover", error).has_value());
    REQUIRE(editor::set_declaration(doc.rules, 1, 0, "opacity", "0.5", error));

    const std::vector<std::size_t> play{0, 0};
    const std::vector<ui::computed_style> plain = editor::preview_styles(doc, {}, play, 0);
    const std::vector<ui::computed_style> hovered = editor::preview_styles(doc, {}, play, ui::widget_state::hover);
    REQUIRE(plain.size() == 3);
    REQUIRE(hovered.size() == 3);
    CHECK(plain[1].opacity == doctest::Approx(1.0f));
    CHECK(hovered[1].opacity == doctest::Approx(0.5f));
    // Only the widget forced changes.
    CHECK(hovered[0] == plain[0]);

    const std::vector<editor::style_explanation> calm = editor::explain_style(doc, {}, play, 0);
    const std::vector<editor::style_explanation> hot = editor::explain_style(doc, {}, play, ui::widget_state::hover);
    REQUIRE(row(calm, "opacity") != nullptr);
    CHECK(row(calm, "opacity")->origin == "rule 1 (panel.primary)");
    REQUIRE(row(hot, "opacity") != nullptr);
    CHECK(row(hot, "opacity")->value == "0.5");
    CHECK(row(hot, "opacity")->origin == "rule 2 (panel.primary:hover)");
}

TEST_CASE("ui style editing: each value's origin, from a stylesheet, a named style, the widget or its parent")
{
    ui::document doc = menu_document();
    std::string error;
    // A loaded stylesheet colours every panel and sets the menu's text colour, which its labels inherit.
    ui::stylesheet theme;
    REQUIRE(editor::set_variable(theme, "--accent", "#3080ff", error));
    REQUIRE(editor::add_rule(theme, "panel", error).has_value());
    REQUIRE(editor::set_declaration(theme, 0, 0, "background-color", "var(--accent)", error));
    REQUIRE(editor::add_rule(theme, "#menu", error).has_value());
    REQUIRE(editor::set_declaration(theme, 1, 0, "color", "white", error));
    const std::vector<editor::loaded_stylesheet> sheets{editor::loaded_stylesheet{"ui/theme.uistyle", theme, {}}};

    // The document's own rule outranks the theme's for the primary panel; the caption sets its size inline.
    REQUIRE(editor::add_rule(doc.rules, ".primary", error).has_value());
    REQUIRE(editor::set_declaration(doc.rules, 0, 0, "border-radius", "6px", error));
    doc.widgets[0].children[0].children[0].inline_style = {ui::declaration{"font-size", "24px"}};

    const std::vector<editor::style_explanation> play = editor::explain_style(doc, sheets, {0, 0}, 0);
    REQUIRE(row(play, "background-color") != nullptr);
    CHECK(row(play, "background-color")->value == "#3080ff");
    CHECK(row(play, "background-color")->origin == "ui/theme.uistyle, rule 1 (panel)");
    REQUIRE(row(play, "border-radius") != nullptr);
    CHECK(row(play, "border-radius")->origin == "rule 1 (.primary)");
    REQUIRE(row(play, "color") != nullptr);
    CHECK(row(play, "color")->origin == "inherited from 'menu' (ui/theme.uistyle, rule 2 (#menu))");

    const std::vector<editor::style_explanation> caption = editor::explain_style(doc, sheets, {0, 0, 0}, 0);
    REQUIRE(row(caption, "font-size") != nullptr);
    CHECK(row(caption, "font-size")->origin == "the widget's own");
    CHECK(row(caption, "color") != nullptr);
    // A property that does not inherit stays with the panel that set it.
    CHECK(row(caption, "border-radius") == nullptr);

    // No such widget, no rows.
    CHECK(editor::explain_style(doc, sheets, {3}, 0).empty());
}
