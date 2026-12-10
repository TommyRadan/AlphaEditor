// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <doctest/doctest.h>

#include <algorithm>
#include <optional>
#include <string>
#include <vector>

#include <assets/asset_database.hpp>
#include <editor/ui_designer.hpp>
#include <editor/ui_inspector.hpp>
#include <rendering_engine/ui/document.hpp>
#include <tests/support/test_support.hpp>

namespace
{
    namespace ui = rendering_engine::ui;
} // namespace

TEST_CASE("ui inspector: the palette makes every widget kind, each a widget the engine reads back")
{
    CHECK(editor::widget_palette().size() == 15);
    ui::document doc;
    for (const ui::widget_kind kind : editor::widget_palette())
    {
        doc.widgets.push_back(editor::make_widget(kind, std::string{ui::kind_name(kind)}));
    }
    const std::string text = ui::serialize_document(doc);
    std::string error;
    const std::optional<ui::document> read = ui::parse_document(text, error);
    REQUIRE_MESSAGE(read.has_value(), error);
    REQUIRE(read->widgets.size() == 15);
    const auto find = [&read](std::string_view name)
    {
        return *std::find_if(
            read->widgets.begin(), read->widgets.end(), [name](const ui::widget& each) { return each.name == name; });
    };
    CHECK(find("button").text == "Button");
    CHECK(find("slider").max == std::optional<float>{1.0f});
    CHECK(find("text_field").placeholder == "Type here");
    CHECK(find("list_view").items == std::optional<int>{3});
    CHECK(editor::inline_value(find("shape"), "shape") == std::optional<std::string>{"ellipse"});
    CHECK(editor::shape_properties().size() == 6);

    // The designer adds each kind with those fields.
    editor::ui_designer design;
    design.reset();
    design.add_widget(ui::widget_kind::toggle);
    REQUIRE(design.selected() != nullptr);
    CHECK(design.selected()->kind == ui::widget_kind::toggle);
    CHECK(design.selected()->text == "Toggle");
    CHECK(design.selected()->value == std::optional<float>{0.0f});
}

TEST_CASE("ui inspector: layout properties as the widget's own declarations, checked against the engine's reader")
{
    ui::widget card = editor::make_widget(ui::widget_kind::panel, "card");
    std::string error;
    CHECK_FALSE(editor::inline_value(card, "display").has_value());
    REQUIRE_MESSAGE(editor::set_inline_value(card, "display", "flex", error), error);
    REQUIRE_MESSAGE(editor::set_inline_value(card, "flex-direction", "column", error), error);
    REQUIRE_MESSAGE(editor::set_inline_value(card, "gap", "8px", error), error);
    CHECK(editor::inline_value(card, "display") == std::optional<std::string>{"flex"});

    // Set again, it replaces the declaration in place of adding one.
    REQUIRE(editor::set_inline_value(card, "display", "grid", error));
    CHECK(card.inline_style.size() == 3);
    CHECK(editor::inline_value(card, "display") == std::optional<std::string>{"grid"});

    // A value or property the engine does not read changes nothing.
    CHECK_FALSE(editor::set_inline_value(card, "display", "table", error));
    CHECK_FALSE(editor::set_inline_value(card, "flex-direction", "", error));
    CHECK_FALSE(editor::set_inline_value(card, "colour", "red", error));
    CHECK(card.inline_style.size() == 3);

    CHECK(editor::clear_inline_value(card, "gap"));
    CHECK_FALSE(editor::clear_inline_value(card, "gap"));
    CHECK_FALSE(editor::inline_value(card, "gap").has_value());

    // Every choice the inspector offers is a value the engine reads.
    for (const editor::layout_property& property : editor::layout_properties())
    {
        for (const std::string_view choice : property.choices)
        {
            ui::widget probe;
            const bool accepted = editor::set_inline_value(probe, property.property, choice, error);
            const std::string what = std::string{property.property} + ": " + std::string{choice} + ": " + error;
            CHECK_MESSAGE(accepted, what);
        }
    }

    // What the widget sets reads back from its document, and styles it.
    ui::document doc;
    doc.widgets.push_back(card);
    const std::optional<ui::document> read = ui::parse_document(ui::serialize_document(doc), error);
    REQUIRE_MESSAGE(read.has_value(), error);
    CHECK(editor::inline_value(read->widgets.front(), "display") == std::optional<std::string>{"grid"});
    const std::vector<ui::computed_style> styles = ui::style_document(*read);
    REQUIRE(styles.size() == 1);
    CHECK(styles.front().display == ui::display_mode::grid);
}

TEST_CASE("ui inspector: a text key's text, looked up by locale with its fallbacks")
{
    tests::temporary_directory content;
    content.write_file("localization/en.strings.json", R"({"format": "alphaengine.strings", "version": 1,
        "locale": "en", "strings": {"menu": {"start": "Start", "quit": "Quit"}, "only_en": "English"}})");
    content.write_file("localization/pt.strings.json", R"({"format": "alphaengine.strings", "version": 1,
        "locale": "pt", "strings": {"menu": {"start": "Iniciar"}}})");
    content.write_file("localization/pt-br.strings.json", R"({"format": "alphaengine.strings", "version": 1,
        "locale": "pt-BR", "strings": {"menu": {"quit": "Sair"}}})");
    content.write_file("localization/broken.strings.json", "{");
    assets::asset_database database{content.path()};
    database.scan();

    const editor::string_tables tables = editor::load_string_tables(database);
    CHECK(editor::table_locales(tables) == std::vector<std::string>{"en", "pt", "pt-br"});

    CHECK(editor::text_for_key(tables, "menu.start", "en") == std::optional<std::string>{"Start"});
    // A locale's own text, else its parent's, else the default locale's.
    CHECK(editor::text_for_key(tables, "menu.quit", "pt-BR") == std::optional<std::string>{"Sair"});
    CHECK(editor::text_for_key(tables, "menu.start", "pt_BR") == std::optional<std::string>{"Iniciar"});
    CHECK(editor::text_for_key(tables, "only_en", "pt-br") == std::optional<std::string>{"English"});
    CHECK(editor::text_for_key(tables, "menu.start", "de") == std::optional<std::string>{"Start"});
    CHECK_FALSE(editor::text_for_key(tables, "menu.help", "en").has_value());
    CHECK_FALSE(editor::text_for_key(tables, "menu.start", "de", "fr").has_value());
}
