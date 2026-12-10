// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <editor/ui_inspector.hpp>

#include <algorithm>
#include <array>
#include <utility>

#include <assets/asset_database.hpp>
#include <assets/string_table.hpp>
#include <core/math/vec2.hpp>
#include <core/os/os.hpp>
#include <editor/ui_style_editing.hpp>

namespace editor
{
    namespace
    {
        namespace ui = rendering_engine::ui;
        using kind = ui::widget_kind;
        using scope = layout_property::scope;

        constexpr std::array<kind, 15> k_palette{kind::group,
                                                 kind::panel,
                                                 kind::label,
                                                 kind::button,
                                                 kind::toggle,
                                                 kind::slider,
                                                 kind::progress_bar,
                                                 kind::image,
                                                 kind::text_field,
                                                 kind::dropdown,
                                                 kind::scroll_view,
                                                 kind::list_view,
                                                 kind::tab_view,
                                                 kind::dialog,
                                                 kind::shape};

        const std::vector<std::string_view> k_align{
            "flex-start", "center", "flex-end", "stretch", "baseline", "space-between", "space-around", "space-evenly"};

        const std::array<layout_property, 27> k_layout{
            layout_property{"display", {"block", "flex", "grid"}, scope::container},
            layout_property{"padding", {}, scope::container},
            layout_property{"gap", {}, scope::container},
            layout_property{"row-gap", {}, scope::container},
            layout_property{"column-gap", {}, scope::container},
            layout_property{"flex-direction", {"row", "row-reverse", "column", "column-reverse"}, scope::flex},
            layout_property{"flex-wrap", {"nowrap", "wrap", "wrap-reverse"}, scope::flex},
            layout_property{"justify-content", k_align, scope::flex},
            layout_property{"align-items", k_align, scope::flex},
            layout_property{"align-content", k_align, scope::flex},
            layout_property{"grid-columns", {}, scope::grid},
            layout_property{"grid-min-column-width", {}, scope::grid},
            layout_property{"flex-grow", {}, scope::item},
            layout_property{"flex-shrink", {}, scope::item},
            layout_property{"flex-basis", {}, scope::item},
            layout_property{"align-self", k_align, scope::item},
            layout_property{"width", {}, scope::item},
            layout_property{"height", {}, scope::item},
            layout_property{"min-width", {}, scope::item},
            layout_property{"min-height", {}, scope::item},
            layout_property{"max-width", {}, scope::item},
            layout_property{"max-height", {}, scope::item},
            layout_property{"margin", {}, scope::item},
            layout_property{"position", {"relative", "absolute"}, scope::item},
            layout_property{"left", {}, scope::item},
            layout_property{"top", {}, scope::item},
            layout_property{"aspect-ratio", {}, scope::item},
        };

        const std::array<layout_property, 6> k_shape{
            layout_property{"shape", {"none", "rect", "ellipse", "arc", "line", "polygon"}, scope::item},
            layout_property{"shape-points", {}, scope::item},
            layout_property{"arc-start", {}, scope::item},
            layout_property{"arc-sweep", {}, scope::item},
            layout_property{"shape-value", {}, scope::item},
            layout_property{"stroke-linecap", {"butt", "round", "square"}, scope::item},
        };
    } // namespace

    std::span<const ui::widget_kind> widget_palette()
    {
        return k_palette;
    }

    ui::widget make_widget(ui::widget_kind type, std::string name)
    {
        ui::widget entry;
        entry.kind = type;
        entry.name = std::move(name);
        switch (type)
        {
        case kind::group:
        case kind::panel:
        case kind::scroll_view:
        case kind::tab_view:
            break;
        case kind::label:
            entry.text = "Label";
            entry.rect.size = core::math::vec2{100.0f, 24.0f};
            break;
        case kind::button:
            entry.text = "Button";
            entry.rect.size = core::math::vec2{140.0f, 40.0f};
            break;
        case kind::toggle:
            entry.text = "Toggle";
            entry.value = 0.0f;
            entry.rect.size = core::math::vec2{160.0f, 32.0f};
            break;
        case kind::slider:
            entry.min = 0.0f;
            entry.max = 1.0f;
            entry.value = 0.5f;
            entry.rect.size = core::math::vec2{200.0f, 24.0f};
            break;
        case kind::progress_bar:
            entry.value = 0.5f;
            entry.rect.size = core::math::vec2{200.0f, 16.0f};
            break;
        case kind::image:
            entry.rect.size = core::math::vec2{64.0f, 64.0f};
            break;
        case kind::text_field:
            entry.placeholder = "Type here";
            entry.rect.size = core::math::vec2{200.0f, 32.0f};
            break;
        case kind::dropdown:
            entry.value = 0.0f;
            entry.rect.size = core::math::vec2{160.0f, 32.0f};
            break;
        case kind::list_view:
            entry.items = 3;
            entry.rect.size = core::math::vec2{200.0f, 160.0f};
            break;
        case kind::dialog:
            entry.value = 0.0f;
            entry.rect.size = core::math::vec2{320.0f, 200.0f};
            break;
        case kind::shape:
            entry.rect.size = core::math::vec2{64.0f, 64.0f};
            entry.inline_style.push_back(ui::declaration{"shape", "ellipse"});
            break;
        }
        return entry;
    }

    std::span<const layout_property> layout_properties()
    {
        return k_layout;
    }

    std::span<const layout_property> shape_properties()
    {
        return k_shape;
    }

    std::optional<std::string> inline_value(const ui::widget& entry, std::string_view property)
    {
        // The last declaration of a property wins, as a style attribute reads.
        for (auto it = entry.inline_style.rbegin(); it != entry.inline_style.rend(); ++it)
        {
            if (it->property == property)
            {
                return it->value;
            }
        }
        return std::nullopt;
    }

    bool set_inline_value(ui::widget& entry, std::string_view property, std::string_view value, std::string& error)
    {
        if (!check_declaration(property, value, error))
        {
            return false;
        }
        clear_inline_value(entry, property);
        entry.inline_style.push_back(ui::declaration{std::string{property}, std::string{value}});
        return true;
    }

    bool clear_inline_value(ui::widget& entry, std::string_view property)
    {
        const auto before = entry.inline_style.size();
        std::erase_if(entry.inline_style,
                      [property](const ui::declaration& declaration) { return declaration.property == property; });
        return entry.inline_style.size() != before;
    }

    string_tables load_string_tables(const assets::asset_database& database)
    {
        string_tables tables;
        for (const assets::asset_record& record : database.records())
        {
            if (record.importer != "strings")
            {
                continue;
            }
            std::string text;
            if (record.path.starts_with("engine:") ||
                !core::os::read_text_file(database.root() / core::os::utf8_path(record.path), text))
            {
                continue;
            }
            std::string error;
            std::optional<assets::string_table> table = assets::parse_string_table(text, error);
            if (!table.has_value())
            {
                continue;
            }
            std::map<std::string, std::string>& merged = tables.locales[table->locale];
            for (auto& [key, value] : table->strings)
            {
                merged[key] = std::move(value);
            }
        }
        return tables;
    }

    std::vector<std::string> table_locales(const string_tables& tables)
    {
        std::vector<std::string> locales;
        locales.reserve(tables.locales.size());
        for (const auto& [locale, strings] : tables.locales)
        {
            locales.push_back(locale);
        }
        return locales;
    }

    std::optional<std::string> text_for_key(const string_tables& tables,
                                            std::string_view key,
                                            std::string_view locale,
                                            std::string_view default_locale)
    {
        const auto find = [&tables, key](const std::string& in) -> std::optional<std::string>
        {
            const auto table = tables.locales.find(in);
            if (table == tables.locales.end())
            {
                return std::nullopt;
            }
            const auto text = table->second.find(std::string{key});
            return text != table->second.end() ? std::optional<std::string>{text->second} : std::nullopt;
        };
        for (std::string at = assets::normalize_locale(locale); !at.empty(); at = assets::parent_locale(at))
        {
            if (std::optional<std::string> text = find(at))
            {
                return text;
            }
        }
        return find(assets::normalize_locale(default_locale));
    }
} // namespace editor
