// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <editor/ui_preview.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>

#include <assets/text_shaping.hpp>

namespace editor
{
    namespace
    {
        namespace ui = rendering_engine::ui;
        namespace math = core::math;

        ui_preview preset(const char* name, float width, float height, float scale, ui::box_sides safe = {})
        {
            ui_preview out;
            out.name = name;
            out.width = width;
            out.height = height;
            out.scale = scale;
            out.safe_area = safe;
            out.safe_area_margin = safe == ui::box_sides{} ? 0.0f : 8.0f;
            return out;
        }
    } // namespace

    std::span<const ui_preview> preview_presets()
    {
        static const std::array<ui_preview, 9> presets = {{
            preset("1280 x 720", 1280.0f, 720.0f, 1.0f),
            preset("1920 x 1080", 1920.0f, 1080.0f, 1.0f),
            preset("2560 x 1440", 2560.0f, 1440.0f, 1.0f),
            preset("3840 x 2160 @2x", 3840.0f, 2160.0f, 2.0f),
            preset("640 x 360", 640.0f, 360.0f, 1.0f),
            preset("1024 x 768", 1024.0f, 768.0f, 1.0f),
            preset("1080 x 1920 (portrait)", 1080.0f, 1920.0f, 1.0f),
            // A phone held sideways, its notch on the left and its home indicator along the bottom.
            preset("phone 2532 x 1170 @3x", 2532.0f, 1170.0f, 3.0f, ui::box_sides{0.0f, 141.0f, 63.0f, 141.0f}),
            // The same phone upright: the notch at the top.
            preset("phone 1170 x 2532 @3x", 1170.0f, 2532.0f, 3.0f, ui::box_sides{141.0f, 0.0f, 102.0f, 0.0f}),
        }};
        return presets;
    }

    ui_preview clamped(ui_preview preview)
    {
        preview.width = std::clamp(std::isfinite(preview.width) ? preview.width : 1280.0f, 16.0f, 16384.0f);
        preview.height = std::clamp(std::isfinite(preview.height) ? preview.height : 720.0f, 16.0f, 16384.0f);
        preview.scale = std::clamp(std::isfinite(preview.scale) ? preview.scale : 1.0f, 0.25f, 8.0f);
        const auto side = [](float value, float limit)
        { return std::clamp(std::isfinite(value) ? value : 0.0f, 0.0f, limit); };
        ui::box_sides& safe = preview.safe_area;
        safe.left = side(safe.left, preview.width - 1.0f);
        safe.right = side(safe.right, preview.width - 1.0f - safe.left);
        safe.top = side(safe.top, preview.height - 1.0f);
        safe.bottom = side(safe.bottom, preview.height - 1.0f - safe.top);
        preview.safe_area_margin = side(preview.safe_area_margin, 4096.0f);
        return preview;
    }

    std::string preview_label(const ui_preview& preview)
    {
        if (!preview.name.empty())
        {
            return preview.name;
        }
        std::array<char, 64> text{};
        if (preview.scale == 1.0f)
        {
            std::snprintf(text.data(), text.size(), "%.0f x %.0f", preview.width, preview.height);
        }
        else
        {
            std::snprintf(text.data(), text.size(), "%.0f x %.0f @%gx", preview.width, preview.height, preview.scale);
        }
        return text.data();
    }

    ui::layout_context preview_context(const ui_preview& preview)
    {
        ui::layout_context context;
        context.drawable = preview_drawable(preview);
        context.scale = preview.scale;
        context.safe_area = preview.safe_area;
        context.safe_area_margin = preview.safe_area_margin;
        return context;
    }

    math::vec2 preview_drawable(const ui_preview& preview)
    {
        return math::vec2{preview.width, preview.height};
    }

    ui::rect safe_area_rect(const ui_preview& preview)
    {
        const ui::box_sides& safe = preview.safe_area;
        return ui::rect{math::vec2{safe.left, safe.top},
                        math::vec2{preview.width - safe.right, preview.height - safe.bottom}};
    }

    ui::rect safe_area_content_rect(const ui_preview& preview)
    {
        const float margin = preview.safe_area_margin * preview.scale;
        ui::rect out = safe_area_rect(preview);
        out.min += math::vec2{margin, margin};
        out.max -= math::vec2{margin, margin};
        out.max = math::vec2{std::max(out.max.x, out.min.x), std::max(out.max.y, out.min.y)};
        return out;
    }

    std::vector<ui::placed_widget>
    place_preview(const ui::document& doc, std::span<const ui::computed_style> styles, const ui_preview& preview)
    {
        return ui::place_document(doc, styles, preview_context(preview));
    }

    std::optional<widget_path>
    preview_hit_test(std::span<const ui::placed_widget> placed, const ui_preview& preview, const math::vec2& point)
    {
        const ui::rect drawable = ui::drawable_rect(preview_drawable(preview));
        for (auto entry = placed.rbegin(); entry != placed.rend(); ++entry)
        {
            if (entry->clip && !entry->clip->resolve(drawable).contains(point))
            {
                continue;
            }
            if (entry->rect.contains(drawable, point))
            {
                return entry->path;
            }
        }
        return std::nullopt;
    }

    bool reads_right_to_left(std::string_view text)
    {
        const std::u32string decoded = assets::decode_utf8(text);
        assets::text_direction resolved = assets::text_direction::left_to_right;
        (void)assets::bidi_levels(decoded, assets::paragraph_direction::automatic, &resolved);
        return resolved == assets::text_direction::right_to_left;
    }

    bool right_to_left_locale(std::string_view locale)
    {
        std::string language;
        for (const char each : locale)
        {
            if (each == '-' || each == '_')
            {
                break;
            }
            language.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(each))));
        }
        static constexpr std::array<std::string_view, 13> right_to_left = {
            "ar", "arc", "ckb", "dv", "fa", "he", "iw", "ks", "ps", "sd", "ug", "ur", "yi"};
        return std::find(right_to_left.begin(), right_to_left.end(), language) != right_to_left.end();
    }

    preview_text widget_preview_text(const ui::widget& entry, const string_tables* tables, std::string_view locale)
    {
        preview_text out;
        std::string text = entry.text;
        if (!entry.text_key.empty() && tables != nullptr && !locale.empty())
        {
            if (std::optional<std::string> found = text_for_key(*tables, entry.text_key, locale))
            {
                text = std::move(*found);
                out.from_key = true;
            }
        }
        std::size_t begin = 0;
        while (true)
        {
            const std::size_t end = text.find('\n', begin);
            std::string line = text.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
            std::erase(line, '\r');
            const bool right_to_left = reads_right_to_left(line);
            out.lines.push_back(preview_line{std::move(line), right_to_left});
            if (end == std::string::npos)
            {
                break;
            }
            begin = end + 1;
        }
        return out;
    }
} // namespace editor
