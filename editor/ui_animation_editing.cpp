// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <editor/ui_animation_editing.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <unordered_map>
#include <utility>

#include <rendering_engine/ui/stylesheet.hpp>

namespace editor
{
    namespace
    {
        namespace ui = rendering_engine::ui;
        using core::math::easing;

        // Keys closer than this share a time.
        constexpr float k_same_time = 0.00005f;

        constexpr std::array<easing, 19> k_curves{easing::linear,
                                                  easing::in_quad,
                                                  easing::out_quad,
                                                  easing::in_out_quad,
                                                  easing::in_cubic,
                                                  easing::out_cubic,
                                                  easing::in_out_cubic,
                                                  easing::in_sine,
                                                  easing::out_sine,
                                                  easing::in_out_sine,
                                                  easing::in_expo,
                                                  easing::out_expo,
                                                  easing::in_out_expo,
                                                  easing::in_back,
                                                  easing::out_back,
                                                  easing::in_out_back,
                                                  easing::in_bounce,
                                                  easing::out_bounce,
                                                  easing::in_out_bounce};

        // The index a key at @p time goes to in @p keys (after every key at or before it).
        std::size_t place_of(const std::vector<ui::ui_animation_key>& keys, float time)
        {
            return static_cast<std::size_t>(std::upper_bound(keys.begin(),
                                                             keys.end(),
                                                             time,
                                                             [](float at, const ui::ui_animation_key& key)
                                                             { return at < key.time; }) -
                                            keys.begin());
        }
    } // namespace

    float animation_length(const ui::ui_animation& animation)
    {
        return animation.duration > 0.0f ? animation.duration : last_key_time(animation);
    }

    std::string unique_animation_name(const ui::document& doc, std::string_view base)
    {
        std::string name{base};
        for (int number = 2; find_animation(doc, name) != nullptr; ++number)
        {
            name = std::string{base} + std::to_string(number);
        }
        return name;
    }

    ui::ui_animation* find_animation(ui::document& doc, std::string_view name)
    {
        const auto found = std::find_if(doc.animations.begin(),
                                        doc.animations.end(),
                                        [name](const ui::ui_animation& each) { return each.name == name; });
        return found != doc.animations.end() ? &*found : nullptr;
    }

    const ui::ui_animation* find_animation(const ui::document& doc, std::string_view name)
    {
        return find_animation(const_cast<ui::document&>(doc), name);
    }

    bool rename_animation(ui::document& doc, std::string_view from, std::string_view to, std::string& error)
    {
        ui::ui_animation* animation = find_animation(doc, from);
        if (animation == nullptr)
        {
            error = "no animation is named '" + std::string{from} + "'";
            return false;
        }
        if (to.empty())
        {
            error = "an animation needs a name";
            return false;
        }
        if (to != from && find_animation(doc, to) != nullptr)
        {
            error = "another animation is named '" + std::string{to} + "'";
            return false;
        }
        animation->name = std::string{to};
        return true;
    }

    ui::ui_animation_track* find_track(ui::ui_animation& animation, std::string_view widget, std::string_view property)
    {
        const auto found = std::find_if(animation.tracks.begin(),
                                        animation.tracks.end(),
                                        [&](const ui::ui_animation_track& each)
                                        { return each.widget == widget && each.property == property; });
        return found != animation.tracks.end() ? &*found : nullptr;
    }

    ui::ui_animation_track*
    ensure_track(ui::ui_animation& animation, std::string_view widget, std::string_view property, std::string& error)
    {
        const std::span<const std::string_view> animated = ui::transitioned_properties();
        if (std::find(animated.begin(), animated.end(), property) == animated.end())
        {
            error = "'" + std::string{property} + "' is no property an animation keys";
            return nullptr;
        }
        if (ui::ui_animation_track* found = find_track(animation, widget, property))
        {
            return found;
        }
        animation.tracks.push_back(ui::ui_animation_track{std::string{widget}, std::string{property}, {}});
        return &animation.tracks.back();
    }

    std::size_t set_key(ui::ui_animation_track& track, float time, const ui::style_values& value, easing curve)
    {
        time = std::max(time, 0.0f);
        for (std::size_t index = 0; index < track.keys.size(); ++index)
        {
            if (std::abs(track.keys[index].time - time) < k_same_time)
            {
                track.keys[index].value = value;
                track.keys[index].curve = curve;
                return index;
            }
        }
        const std::size_t at = place_of(track.keys, time);
        track.keys.insert(track.keys.begin() + static_cast<std::ptrdiff_t>(at),
                          ui::ui_animation_key{time, value, curve});
        return at;
    }

    std::size_t move_key(ui::ui_animation_track& track, std::size_t index, float time)
    {
        if (index >= track.keys.size())
        {
            return index;
        }
        ui::ui_animation_key key = track.keys[index];
        key.time = std::max(time, 0.0f);
        track.keys.erase(track.keys.begin() + static_cast<std::ptrdiff_t>(index));
        // Onto another key's time, it takes that key's place.
        for (std::size_t other = 0; other < track.keys.size(); ++other)
        {
            if (std::abs(track.keys[other].time - key.time) < k_same_time)
            {
                track.keys[other] = key;
                return other;
            }
        }
        const std::size_t at = place_of(track.keys, key.time);
        track.keys.insert(track.keys.begin() + static_cast<std::ptrdiff_t>(at), key);
        return at;
    }

    bool remove_key(ui::ui_animation& animation, std::size_t track, std::size_t key)
    {
        if (track >= animation.tracks.size() || key >= animation.tracks[track].keys.size())
        {
            return false;
        }
        std::vector<ui::ui_animation_key>& keys = animation.tracks[track].keys;
        keys.erase(keys.begin() + static_cast<std::ptrdiff_t>(key));
        if (!keys.empty())
        {
            return false;
        }
        animation.tracks.erase(animation.tracks.begin() + static_cast<std::ptrdiff_t>(track));
        return true;
    }

    float last_key_time(const ui::ui_animation& animation)
    {
        float last = 0.0f;
        for (const ui::ui_animation_track& track : animation.tracks)
        {
            if (!track.keys.empty())
            {
                last = std::max(last, track.keys.back().time);
            }
        }
        for (const ui::ui_animation_event& event : animation.events)
        {
            last = std::max(last, event.time);
        }
        return last;
    }

    float set_animation_length(ui::ui_animation& animation, float length)
    {
        animation.duration = std::max(length, last_key_time(animation));
        return animation.duration;
    }

    float clamp_to_animation(const ui::ui_animation& animation, float time)
    {
        return std::clamp(time, 0.0f, std::max(animation.duration, 0.0f));
    }

    std::size_t apply_key_move(ui::ui_animation& animation, const key_move& move, float time)
    {
        if (move.track >= animation.tracks.size())
        {
            return move.index;
        }
        ui::ui_animation_track& track = animation.tracks[move.track];
        track = move.found;
        return move_key(track, move.index, clamp_to_animation(animation, time));
    }

    std::size_t add_event(ui::ui_animation& animation, float time, std::string name)
    {
        time = clamp_to_animation(animation, time);
        const auto at =
            std::upper_bound(animation.events.begin(),
                             animation.events.end(),
                             time,
                             [](float when, const ui::ui_animation_event& event) { return when < event.time; });
        const auto placed = animation.events.insert(at, ui::ui_animation_event{time, std::move(name)});
        return static_cast<std::size_t>(placed - animation.events.begin());
    }

    std::size_t rename_track_widget(ui::document& doc, std::string_view from, std::string_view to)
    {
        std::size_t renamed = 0;
        for (ui::ui_animation& animation : doc.animations)
        {
            for (ui::ui_animation_track& track : animation.tracks)
            {
                if (track.widget == from)
                {
                    track.widget = std::string{to};
                    ++renamed;
                }
            }
        }
        return renamed;
    }

    std::vector<ui::computed_style> animated_styles(const ui::document& doc,
                                                    std::vector<ui::computed_style> styles,
                                                    const ui::ui_animation& animation,
                                                    float time)
    {
        const std::vector<const ui::widget*> widgets = ui::document_widgets(doc);
        std::unordered_map<std::string_view, std::size_t> by_name;
        by_name.reserve(widgets.size());
        for (std::size_t index = 0; index < widgets.size(); ++index)
        {
            by_name.emplace(widgets[index]->name, index);
        }
        for (const ui::ui_animation_track& track : animation.tracks)
        {
            const auto found = by_name.find(track.widget);
            const std::optional<ui::style_values> value = ui::sample_track(track, time);
            if (found == by_name.end() || found->second >= styles.size() || !value)
            {
                continue;
            }
            ui::set_style_property_values(styles[found->second], track.property, *value);
        }
        return styles;
    }

    std::size_t property_components(std::string_view property)
    {
        if (property == "color" || property == "background-color" || property == "background-tint" ||
            property == "border-color" || property == "padding")
        {
            return 4;
        }
        if (property == "translate" || property == "scale")
        {
            return 2;
        }
        return 1;
    }

    std::span<const easing> easing_curves()
    {
        return k_curves;
    }
} // namespace editor
