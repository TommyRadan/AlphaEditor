// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <doctest/doctest.h>

#include <optional>
#include <string>
#include <vector>

#include <editor/ui_inspector.hpp>
#include <editor/ui_preview.hpp>
#include <editor/ui_style_editing.hpp>
#include <rendering_engine/ui/document.hpp>
#include <rendering_engine/ui/layout_rect.hpp>

namespace
{
    namespace ui = rendering_engine::ui;
    namespace math = core::math;

    // A document of a top-left button 100 by 50 points, 10 points in, and a bar filling its parent that keeps to the
    // safe area.
    ui::document preview_document()
    {
        ui::document doc;
        ui::widget button = editor::make_widget(ui::widget_kind::panel, "button");
        button.rect =
            ui::layout_rect::anchored(ui::anchor::top_left, ui::anchor::top_left, {10.0f, 10.0f}, {100.0f, 50.0f});
        doc.widgets.push_back(button);
        ui::widget bar = editor::make_widget(ui::widget_kind::group, "bar");
        bar.rect = ui::layout_rect::stretched(ui::anchor::top_left, ui::anchor::bottom_right);
        std::string error;
        REQUIRE_MESSAGE(editor::set_inline_value(bar, "safe-area", "true", error), error);
        doc.widgets.push_back(bar);
        return doc;
    }

    ui::rect
    placed_rect(const std::vector<ui::placed_widget>& placed, std::size_t index, const editor::ui_preview& preview)
    {
        return placed[index].rect.resolve(ui::drawable_rect(editor::preview_drawable(preview)));
    }
} // namespace

TEST_CASE("ui preview: presets, custom sizes and their labels")
{
    const auto presets = editor::preview_presets();
    REQUIRE(presets.size() >= 6);
    CHECK(editor::preview_label(presets[0]) == "1280 x 720");
    bool scaled = false;
    bool safe = false;
    for (const editor::ui_preview& each : presets)
    {
        CHECK(editor::clamped(each) == each);
        scaled = scaled || each.scale != 1.0f;
        safe = safe || each.safe_area != ui::box_sides{};
    }
    CHECK(scaled);
    CHECK(safe);

    editor::ui_preview custom;
    custom.width = 800.0f;
    custom.height = 600.0f;
    CHECK(editor::preview_label(custom) == "800 x 600");
    custom.scale = 1.5f;
    CHECK(editor::preview_label(custom) == "800 x 600 @1.5x");

    // Out of range: a size, a scale and a safe area wider than the screen are brought back into it.
    editor::ui_preview wild;
    wild.width = 2.0f;
    wild.height = -5.0f;
    wild.scale = 0.0f;
    wild.safe_area = ui::box_sides{500.0f, 500.0f, 500.0f, 500.0f};
    const editor::ui_preview fixed = editor::clamped(wild);
    CHECK(fixed.width == 16.0f);
    CHECK(fixed.height == 16.0f);
    CHECK(fixed.scale == 0.25f);
    CHECK(fixed.safe_area.left + fixed.safe_area.right < fixed.width);
    CHECK(fixed.safe_area.top + fixed.safe_area.bottom < fixed.height);
}

TEST_CASE("ui preview: a document laid out at a preview's scale and inside its safe area, hit as drawn")
{
    const ui::document doc = preview_document();
    const std::vector<ui::computed_style> styles = editor::preview_styles(doc, {}, {}, 0);

    // At 1x, no safe area: points are pixels and the bar fills the screen.
    editor::ui_preview plain;
    std::vector<ui::placed_widget> placed = editor::place_preview(doc, styles, plain);
    REQUIRE(placed.size() == 2);
    CHECK(placed_rect(placed, 0, plain).min == math::vec2{10.0f, 10.0f});
    CHECK(placed_rect(placed, 0, plain).size() == math::vec2{100.0f, 50.0f});
    CHECK(placed_rect(placed, 1, plain).min == math::vec2{0.0f, 0.0f});
    CHECK(placed_rect(placed, 1, plain).max == math::vec2{1280.0f, 720.0f});

    // A phone at 3x with a notch: the button three times larger, the bar kept to the safe area and its margin.
    editor::ui_preview phone;
    phone.width = 2532.0f;
    phone.height = 1170.0f;
    phone.scale = 3.0f;
    phone.safe_area = ui::box_sides{0.0f, 141.0f, 63.0f, 141.0f};
    phone.safe_area_margin = 8.0f;
    placed = editor::place_preview(doc, styles, phone);
    CHECK(placed_rect(placed, 0, phone).min == math::vec2{30.0f, 30.0f});
    CHECK(placed_rect(placed, 0, phone).size() == math::vec2{300.0f, 150.0f});
    const ui::rect bar = placed_rect(placed, 1, phone);
    const ui::rect content = editor::safe_area_content_rect(phone);
    CHECK(content.min == math::vec2{141.0f + 24.0f, 24.0f});
    CHECK(content.max == math::vec2{2532.0f - 141.0f - 24.0f, 1170.0f - 63.0f - 24.0f});
    CHECK(bar.min.x == doctest::Approx(content.min.x));
    CHECK(bar.min.y == doctest::Approx(content.min.y));
    CHECK(bar.max.x == doctest::Approx(content.max.x));
    CHECK(bar.max.y == doctest::Approx(content.max.y));
    CHECK(editor::safe_area_rect(phone).min == math::vec2{141.0f, 0.0f});

    // A hit is in the preview's pixels: the bar is on top inside the safe area, the button outside it.
    CHECK(editor::preview_hit_test(placed, phone, {200.0f, 100.0f}) == editor::widget_path{1});
    CHECK(editor::preview_hit_test(placed, phone, {60.0f, 60.0f}) == editor::widget_path{0});
    CHECK_FALSE(editor::preview_hit_test(placed, phone, {20.0f, 1160.0f}).has_value());
}

TEST_CASE("ui preview: a widget's text in a locale, each line with its direction")
{
    editor::string_tables tables;
    tables.locales["en"]["menu.title"] = "Settings";
    tables.locales["ar"]["menu.title"] = "الإعدادات\nAlpha 2.0";
    tables.locales["de"]["menu.title"] = "Einstellungen";

    ui::widget label = editor::make_widget(ui::widget_kind::label, "title");
    label.text = "Title";
    label.text_key = "menu.title";

    // No locale or no tables: the widget's own text.
    CHECK(editor::widget_preview_text(label, nullptr, "ar").lines[0].text == "Title");
    CHECK_FALSE(editor::widget_preview_text(label, &tables, "").from_key);

    const editor::preview_text german = editor::widget_preview_text(label, &tables, "de-AT");
    CHECK(german.from_key);
    REQUIRE(german.lines.size() == 1);
    CHECK(german.lines[0].text == "Einstellungen");
    CHECK_FALSE(german.lines[0].right_to_left);

    const editor::preview_text arabic = editor::widget_preview_text(label, &tables, "ar");
    REQUIRE(arabic.lines.size() == 2);
    CHECK(arabic.lines[0].right_to_left);
    CHECK_FALSE(arabic.lines[1].right_to_left);

    // A key no table holds, in any locale: the widget's own text.
    label.text_key = "menu.missing";
    CHECK_FALSE(editor::widget_preview_text(label, &tables, "ar").from_key);

    CHECK(editor::right_to_left_locale("ar"));
    CHECK(editor::right_to_left_locale("he-IL"));
    CHECK(editor::right_to_left_locale("FA_ir"));
    CHECK_FALSE(editor::right_to_left_locale("en"));
    CHECK_FALSE(editor::right_to_left_locale("arn"));
    CHECK(editor::reads_right_to_left("שלום world"));
    CHECK_FALSE(editor::reads_right_to_left("world שלום"));
    CHECK_FALSE(editor::reads_right_to_left("123"));
}
