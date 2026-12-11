// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <editor/particle_effect_document.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdlib>
#include <numeric>
#include <utility>

#include <core/os/os.hpp>
#include <core/vfs/vfs.hpp>

namespace editor
{
    namespace
    {
        using json = nlohmann::ordered_json;

        constexpr std::string_view k_extension = ".particles.json";

        bool has_extension(std::string_view path)
        {
            return path.size() > k_extension.size() && path.substr(path.size() - k_extension.size()) == k_extension;
        }

        // The segments of a path inside an emitter, split at its dots.
        std::vector<std::string> split_path(std::string_view path)
        {
            std::vector<std::string> segments;
            std::size_t start = 0;
            while (start <= path.size())
            {
                const std::size_t dot = path.find('.', start);
                const std::size_t end = dot == std::string_view::npos ? path.size() : dot;
                segments.emplace_back(path.substr(start, end - start));
                if (dot == std::string_view::npos)
                {
                    break;
                }
                start = dot + 1;
            }
            return segments;
        }

        // The array index a segment names, or nothing when it is not a number.
        std::optional<std::size_t> index_of(std::string_view segment)
        {
            std::size_t index = 0;
            const auto [end, problem] = std::from_chars(segment.data(), segment.data() + segment.size(), index);
            if (problem != std::errc{} || end != segment.data() + segment.size() || segment.empty())
            {
                return std::nullopt;
            }
            return index;
        }

        const json* child(const json& value, const std::string& segment)
        {
            if (value.is_object())
            {
                const auto found = value.find(segment);
                return found != value.end() ? &*found : nullptr;
            }
            if (value.is_array())
            {
                const std::optional<std::size_t> index = index_of(segment);
                return index.has_value() && *index < value.size() ? &value[*index] : nullptr;
            }
            return nullptr;
        }

        const json* find_path(const json& root, std::string_view path)
        {
            const json* at = &root;
            for (const std::string& segment : split_path(path))
            {
                at = child(*at, segment);
                if (at == nullptr)
                {
                    return nullptr;
                }
            }
            return at;
        }

        // Writes @p value at @p segments under @p root (null erases it and prunes the objects it empties); false,
        // with nothing changed, when the way goes through a value that is not an object, or a missing index.
        bool write_path(json& root, const std::vector<std::string>& segments, std::size_t at, const json& value)
        {
            const std::string& segment = segments[at];
            const bool last = at + 1 == segments.size();
            if (root.is_array())
            {
                const std::optional<std::size_t> index = index_of(segment);
                if (!index.has_value() || *index >= root.size())
                {
                    return false;
                }
                if (last)
                {
                    if (value.is_null())
                    {
                        root.erase(*index);
                    }
                    else
                    {
                        root[*index] = value;
                    }
                    return true;
                }
                return write_path(root[*index], segments, at + 1, value);
            }
            if (root.is_null())
            {
                if (value.is_null())
                {
                    return true;
                }
                root = json::object();
            }
            if (!root.is_object())
            {
                return false;
            }
            if (last)
            {
                if (value.is_null())
                {
                    root.erase(segment);
                }
                else
                {
                    root[segment] = value;
                }
                return true;
            }
            const auto found = root.find(segment);
            if (found == root.end())
            {
                if (value.is_null())
                {
                    return true;
                }
                // An array is never made on the way: its item must exist.
                if (index_of(segments[at + 1]).has_value())
                {
                    return false;
                }
                json made = json::object();
                if (!write_path(made, segments, at + 1, value))
                {
                    return false;
                }
                root[segment] = std::move(made);
                return true;
            }
            if (!write_path(*found, segments, at + 1, value))
            {
                return false;
            }
            if (value.is_null() && found->is_object() && found->empty())
            {
                root.erase(segment);
            }
            return true;
        }

        json number_json(float value)
        {
            return stored_particle_number(value);
        }

        json vec3_json(const core::math::vec3& value)
        {
            return json::array({number_json(value.x), number_json(value.y), number_json(value.z)});
        }

        json vec4_json(const core::math::vec4& value)
        {
            return json::array(
                {number_json(value.x), number_json(value.y), number_json(value.z), number_json(value.w)});
        }

        json parameter_json(assets::particle_parameter_kind kind, const core::math::vec4& value)
        {
            switch (kind)
            {
            case assets::particle_parameter_kind::number:
                return number_json(value.x);
            case assets::particle_parameter_kind::vector:
                return vec3_json(core::math::vec3{value.x, value.y, value.z});
            case assets::particle_parameter_kind::color:
                return vec4_json(value);
            }
            return number_json(value.x);
        }

        float float_of(const json& value, float fallback)
        {
            return value.is_number() ? value.get<float>() : fallback;
        }

        core::math::vec4 vec4_of(const json& value, core::math::vec4 fallback)
        {
            if (value.is_number())
            {
                return core::math::vec4{value.get<float>(), 0.0f, 0.0f, 0.0f};
            }
            if (!value.is_array())
            {
                return fallback;
            }
            for (std::size_t i = 0; i < value.size() && i < 4; ++i)
            {
                fallback.data()[i] = float_of(value[i], fallback.data()[i]);
            }
            return fallback;
        }

        // The keys of a curve, sorted by time, returning where the key that was at @p index went.
        std::size_t sort_curve(json& keys, std::size_t index)
        {
            if (!keys.is_array() || keys.size() < 2)
            {
                return index;
            }
            std::vector<std::size_t> order(keys.size());
            std::iota(order.begin(), order.end(), std::size_t{0});
            const auto time = [&keys](std::size_t i) { return keys[i].is_object() ? keys[i].value("time", 0.0) : 0.0; };
            std::stable_sort(
                order.begin(), order.end(), [&time](std::size_t a, std::size_t b) { return time(a) < time(b); });
            json sorted = json::array();
            std::size_t moved_to = index;
            for (std::size_t i = 0; i < order.size(); ++i)
            {
                if (order[i] == index)
                {
                    moved_to = i;
                }
                sorted.push_back(std::move(keys[order[i]]));
            }
            keys = std::move(sorted);
            return moved_to;
        }

        json curve_key_json(particle_curve curve, float time, const core::math::vec4& value)
        {
            json key = json::object();
            key["time"] = number_json(std::clamp(time, 0.0f, 1.0f));
            key["value"] = curve == particle_curve::color ? vec4_json(value) : number_json(value.x);
            return key;
        }

        // The value of the effect's parameter @p index, which exists.
        const json* parameter_entry(const json& effect, std::size_t index)
        {
            return &*std::next(effect["parameters"].begin(), static_cast<std::ptrdiff_t>(index));
        }

        json range_json(const assets::particle_range& range)
        {
            return json::array({number_json(range.min), number_json(range.max)});
        }
    } // namespace

    particle_effect_diagnostic diagnose_particle_effect_error(std::string_view error)
    {
        particle_effect_diagnostic diagnostic{std::string{error}, std::nullopt};
        constexpr std::string_view k_emitters = "emitters[";
        const std::size_t at = error.find(k_emitters);
        if (at != std::string_view::npos)
        {
            std::size_t number = 0;
            const char* begin = error.data() + at + k_emitters.size();
            const auto [end, problem] = std::from_chars(begin, error.data() + error.size(), number);
            if (problem == std::errc{} && end != begin && end < error.data() + error.size() && *end == ']')
            {
                diagnostic.emitter = number;
            }
        }
        return diagnostic;
    }

    std::string_view particle_shape_name(assets::particle_shape shape) noexcept
    {
        switch (shape)
        {
        case assets::particle_shape::point:
            return "point";
        case assets::particle_shape::sphere:
            return "sphere";
        case assets::particle_shape::hemisphere:
            return "hemisphere";
        case assets::particle_shape::box:
            return "box";
        case assets::particle_shape::disc:
            return "disc";
        }
        return "point";
    }

    std::string_view particle_render_mode_name(assets::particle_render_mode mode) noexcept
    {
        switch (mode)
        {
        case assets::particle_render_mode::billboard:
            return "billboard";
        case assets::particle_render_mode::stretched:
            return "stretched";
        case assets::particle_render_mode::mesh:
            return "mesh";
        case assets::particle_render_mode::ribbon:
            return "ribbon";
        }
        return "billboard";
    }

    std::string_view particle_blend_name(assets::particle_blend blend) noexcept
    {
        switch (blend)
        {
        case assets::particle_blend::additive:
            return "additive";
        case assets::particle_blend::alpha:
            return "alpha";
        case assets::particle_blend::premultiplied:
            return "premultiplied";
        }
        return "additive";
    }

    std::string_view particle_space_name(assets::particle_space space) noexcept
    {
        return space == assets::particle_space::local ? "local" : "world";
    }

    std::string_view particle_collision_mode_name(assets::particle_collision_mode mode) noexcept
    {
        return mode == assets::particle_collision_mode::distance_field ? "distance_field" : "depth";
    }

    double stored_particle_number(float value)
    {
        // The shortest decimal that reads back as the float, read as a double, which the JSON writer prints the
        // same way.
        std::array<char, 64> text{};
        const auto [end, problem] = std::to_chars(text.data(), text.data() + text.size() - 1, value);
        if (problem != std::errc{})
        {
            return static_cast<double>(value);
        }
        *end = '\0';
        return std::strtod(text.data(), nullptr);
    }

    std::string_view particle_curve_key(particle_curve curve) noexcept
    {
        return curve == particle_curve::color ? "color_over_life" : "size_over_life";
    }

    void particle_effect_document::reset()
    {
        m_json = json{{"parameters", json::object()}, {"emitters", json::array()}};
        m_path.clear();
        m_selected.reset();
        m_undo.clear();
        m_redo.clear();
        m_undo_states.clear();
        m_redo_states.clear();
        m_open_change = false;
        m_state = m_next_state++;
        m_saved_state = m_state;
        changed();
    }

    bool particle_effect_document::open(const std::string& path, std::string& error)
    {
        std::string text;
        std::string read_error;
        if (!core::default_vfs().read_text_file(core::os::utf8_path(path), text, &read_error))
        {
            error = "'" + path + "' could not be read: " + read_error;
            return false;
        }
        json effect = json::parse(text, nullptr, false);
        if (effect.is_discarded() || !effect.is_object())
        {
            error = "'" + path + "' is not a JSON object";
            return false;
        }
        if (!effect.contains("emitters") || !effect["emitters"].is_array())
        {
            effect["emitters"] = json::array();
        }
        for (json& emitter : effect["emitters"])
        {
            for (const particle_curve curve : {particle_curve::color, particle_curve::size})
            {
                if (emitter.is_object() && emitter.contains(particle_curve_key(curve)))
                {
                    sort_curve(emitter[std::string{particle_curve_key(curve)}], 0);
                }
            }
        }
        reset();
        m_json = std::move(effect);
        m_path = path;
        if (emitter_count() > 0)
        {
            m_selected = 0;
        }
        changed();
        return true;
    }

    bool particle_effect_document::save(std::string& error)
    {
        if (m_path.empty())
        {
            error = "the effect has no file yet: save it as one";
            return false;
        }
        return save_as(m_path, error);
    }

    bool particle_effect_document::save_as(const std::string& path, std::string& error)
    {
        if (!has_extension(path))
        {
            error = "a particle effect's file name ends in " + std::string{k_extension};
            return false;
        }
        std::string write_error;
        if (!core::default_vfs().write_text_file(core::os::utf8_path(path), text(), &write_error))
        {
            error = "'" + path + "' could not be written: " + write_error;
            return false;
        }
        m_path = path;
        m_saved_state = m_state;
        return true;
    }

    std::string particle_effect_document::text() const
    {
        return m_json.dump(4) + "\n";
    }

    json& particle_effect_document::modify()
    {
        if (!m_open_change)
        {
            m_undo.push_back(m_json);
            m_undo_states.push_back(m_state);
            m_redo.clear();
            m_redo_states.clear();
            m_state = m_next_state++;
            m_open_change = true;
        }
        changed();
        return m_json;
    }

    void particle_effect_document::undo()
    {
        if (m_undo.empty())
        {
            return;
        }
        m_redo.push_back(std::move(m_json));
        m_redo_states.push_back(m_state);
        m_json = std::move(m_undo.back());
        m_state = m_undo_states.back();
        m_undo.pop_back();
        m_undo_states.pop_back();
        m_open_change = false;
        select(m_selected);
        changed();
    }

    void particle_effect_document::redo()
    {
        if (m_redo.empty())
        {
            return;
        }
        m_undo.push_back(std::move(m_json));
        m_undo_states.push_back(m_state);
        m_json = std::move(m_redo.back());
        m_state = m_redo_states.back();
        m_redo.pop_back();
        m_redo_states.pop_back();
        m_open_change = false;
        select(m_selected);
        changed();
    }

    // -- Parameters ---------------------------------------------------------------

    std::size_t particle_effect_document::parameter_count() const
    {
        const auto found = m_json.find("parameters");
        return found != m_json.end() && found->is_object() ? found->size() : 0;
    }

    std::string particle_effect_document::parameter_name(std::size_t index) const
    {
        if (index >= parameter_count())
        {
            return {};
        }
        return std::next(m_json["parameters"].begin(), static_cast<std::ptrdiff_t>(index)).key();
    }

    assets::particle_parameter_kind particle_effect_document::parameter_kind(std::size_t index) const
    {
        if (index >= parameter_count())
        {
            return assets::particle_parameter_kind::number;
        }
        const json& value = *parameter_entry(m_json, index);
        if (value.is_array() && value.size() == 3)
        {
            return assets::particle_parameter_kind::vector;
        }
        if (value.is_array() && value.size() == 4)
        {
            return assets::particle_parameter_kind::color;
        }
        return assets::particle_parameter_kind::number;
    }

    core::math::vec4 particle_effect_document::parameter_value(std::size_t index) const
    {
        if (index >= parameter_count())
        {
            return core::math::vec4{0.0f};
        }
        const json& value = *parameter_entry(m_json, index);
        return vec4_of(value, core::math::vec4{0.0f});
    }

    bool particle_effect_document::add_parameter(std::string_view name,
                                                 assets::particle_parameter_kind kind,
                                                 const core::math::vec4& value)
    {
        if (name.empty() || parameter_count() >= assets::max_particle_parameters)
        {
            return false;
        }
        const auto found = m_json.find("parameters");
        if (found != m_json.end() && found->is_object() && found->contains(name))
        {
            return false;
        }
        json& effect = modify();
        if (!effect.contains("parameters") || !effect["parameters"].is_object())
        {
            effect["parameters"] = json::object();
        }
        effect["parameters"][std::string{name}] = parameter_json(kind, value);
        return true;
    }

    bool particle_effect_document::set_parameter_value(std::size_t index, const core::math::vec4& value)
    {
        if (index >= parameter_count())
        {
            return false;
        }
        const std::string name = parameter_name(index);
        const assets::particle_parameter_kind kind = parameter_kind(index);
        modify()["parameters"][name] = parameter_json(kind, value);
        return true;
    }

    bool particle_effect_document::rename_parameter(std::size_t index, std::string_view name)
    {
        if (index >= parameter_count() || name.empty())
        {
            return false;
        }
        const std::string old_name = parameter_name(index);
        if (old_name == name)
        {
            return true;
        }
        if (m_json["parameters"].contains(name))
        {
            return false;
        }
        json& effect = modify();
        json renamed = json::object();
        for (const auto& item : effect["parameters"].items())
        {
            renamed[item.key() == old_name ? std::string{name} : item.key()] = item.value();
        }
        effect["parameters"] = std::move(renamed);
        for (json& emitter : effect["emitters"])
        {
            if (!emitter.is_object() || !emitter.contains("bindings") || !emitter["bindings"].is_object())
            {
                continue;
            }
            for (auto& item : emitter["bindings"].items())
            {
                if (item.value().is_string() && item.value().get<std::string>() == old_name)
                {
                    item.value() = std::string{name};
                }
            }
        }
        return true;
    }

    bool particle_effect_document::remove_parameter(std::size_t index)
    {
        if (index >= parameter_count())
        {
            return false;
        }
        const std::string name = parameter_name(index);
        json& effect = modify();
        effect["parameters"].erase(name);
        for (json& emitter : effect["emitters"])
        {
            if (!emitter.is_object() || !emitter.contains("bindings") || !emitter["bindings"].is_object())
            {
                continue;
            }
            json& bindings = emitter["bindings"];
            std::vector<std::string> unbound;
            for (const auto& item : bindings.items())
            {
                if (item.value().is_string() && item.value().get<std::string>() == name)
                {
                    unbound.push_back(item.key());
                }
            }
            for (const std::string& property : unbound)
            {
                bindings.erase(property);
            }
            if (bindings.empty())
            {
                emitter.erase("bindings");
            }
        }
        return true;
    }

    // -- Emitters -----------------------------------------------------------------

    std::size_t particle_effect_document::emitter_count() const
    {
        const auto found = m_json.find("emitters");
        return found != m_json.end() && found->is_array() ? found->size() : 0;
    }

    const json* particle_effect_document::find_emitter(std::size_t emitter) const
    {
        if (emitter >= emitter_count())
        {
            return nullptr;
        }
        const json& found = m_json["emitters"][emitter];
        return found.is_object() ? &found : nullptr;
    }

    json& particle_effect_document::emitter_for_edit(std::size_t emitter)
    {
        return modify()["emitters"][emitter];
    }

    std::string particle_effect_document::emitter_name(std::size_t emitter) const
    {
        const json* found = find_emitter(emitter);
        if (found != nullptr)
        {
            const auto name = found->find("name");
            if (name != found->end() && name->is_string() && !name->get<std::string>().empty())
            {
                return name->get<std::string>();
            }
        }
        return "emitter " + std::to_string(emitter);
    }

    std::string particle_effect_document::unique_emitter_name(std::string_view name) const
    {
        std::string base = name.empty() ? std::string{"emitter"} : std::string{name};
        const auto taken = [this](const std::string& candidate)
        {
            for (std::size_t i = 0; i < emitter_count(); ++i)
            {
                const json* emitter = find_emitter(i);
                if (emitter != nullptr && emitter->value("name", std::string{}) == candidate)
                {
                    return true;
                }
            }
            return false;
        };
        if (!taken(base))
        {
            return base;
        }
        for (int number = 2;; ++number)
        {
            const std::string candidate = base + " " + std::to_string(number);
            if (!taken(candidate))
            {
                return candidate;
            }
        }
    }

    std::optional<std::size_t> particle_effect_document::add_emitter(std::string_view name)
    {
        if (emitter_count() >= assets::max_particle_emitters)
        {
            return std::nullopt;
        }
        json emitter = json::object();
        emitter["name"] = unique_emitter_name(name);
        json& effect = modify();
        if (!effect.contains("emitters") || !effect["emitters"].is_array())
        {
            effect["emitters"] = json::array();
        }
        effect["emitters"].push_back(std::move(emitter));
        m_selected = effect["emitters"].size() - 1;
        return m_selected;
    }

    std::optional<std::size_t> particle_effect_document::duplicate_emitter(std::size_t emitter)
    {
        const json* found = find_emitter(emitter);
        if (found == nullptr || emitter_count() >= assets::max_particle_emitters)
        {
            return std::nullopt;
        }
        json copy = *found;
        copy["name"] = unique_emitter_name(emitter_name(emitter));
        json& emitters = modify()["emitters"];
        emitters.insert(emitters.begin() + static_cast<std::ptrdiff_t>(emitter) + 1, std::move(copy));
        m_selected = emitter + 1;
        return m_selected;
    }

    bool particle_effect_document::remove_emitter(std::size_t emitter)
    {
        if (emitter >= emitter_count())
        {
            return false;
        }
        modify()["emitters"].erase(emitter);
        select(m_selected.has_value() && *m_selected > emitter ? std::optional<std::size_t>{*m_selected - 1}
                                                               : m_selected);
        return true;
    }

    bool particle_effect_document::move_emitter(std::size_t emitter, std::size_t to)
    {
        const std::size_t count = emitter_count();
        if (emitter >= count || to >= count)
        {
            return false;
        }
        if (emitter == to)
        {
            return true;
        }
        json& emitters = modify()["emitters"];
        json moved = std::move(emitters[emitter]);
        emitters.erase(emitter);
        emitters.insert(emitters.begin() + static_cast<std::ptrdiff_t>(to), std::move(moved));
        m_selected = to;
        return true;
    }

    const json* particle_effect_document::emitter_value(std::size_t emitter, std::string_view path) const
    {
        const json* found = find_emitter(emitter);
        return found != nullptr ? find_path(*found, path) : nullptr;
    }

    bool particle_effect_document::set_emitter_value(std::size_t emitter, std::string_view path, const json& value)
    {
        const json* found = find_emitter(emitter);
        if (found == nullptr || path.empty())
        {
            return false;
        }
        // Tried on a copy first, so a path that cannot be written opens no change.
        json edited = *found;
        if (!write_path(edited, split_path(path), 0, value))
        {
            return false;
        }
        if (edited == *found)
        {
            return true;
        }
        emitter_for_edit(emitter) = std::move(edited);
        return true;
    }

    bool particle_effect_document::set_emitter_number(std::size_t emitter, std::string_view path, float value)
    {
        return set_emitter_value(emitter, path, number_json(value));
    }

    bool particle_effect_document::set_emitter_range(std::size_t emitter,
                                                     std::string_view path,
                                                     const assets::particle_range& range)
    {
        return set_emitter_value(emitter, path, range_json(range));
    }

    bool particle_effect_document::set_emitter_vec3(std::size_t emitter,
                                                    std::string_view path,
                                                    const core::math::vec3& value)
    {
        return set_emitter_value(emitter, path, vec3_json(value));
    }

    bool particle_effect_document::set_emitter_color(std::size_t emitter,
                                                     const core::math::vec4& min,
                                                     const core::math::vec4& max)
    {
        if (min == max)
        {
            return set_emitter_value(emitter, "color", vec4_json(min));
        }
        return set_emitter_value(emitter, "color", json::array({vec4_json(min), vec4_json(max)}));
    }

    std::optional<std::size_t>
    particle_effect_document::add_emitter_item(std::size_t emitter, std::string_view path, const json& item)
    {
        const json* found = find_emitter(emitter);
        if (found == nullptr)
        {
            return std::nullopt;
        }
        const json* array = find_path(*found, path);
        if (array != nullptr && !array->is_array())
        {
            return std::nullopt;
        }
        json items = array != nullptr ? *array : json::array();
        items.push_back(item);
        const std::size_t index = items.size() - 1;
        if (!set_emitter_value(emitter, path, items))
        {
            return std::nullopt;
        }
        return index;
    }

    bool particle_effect_document::remove_emitter_item(std::size_t emitter, std::string_view path, std::size_t index)
    {
        const json* array = emitter_value(emitter, path);
        if (array == nullptr || !array->is_array() || index >= array->size())
        {
            return false;
        }
        json items = *array;
        items.erase(index);
        return set_emitter_value(emitter, path, items.empty() ? json{} : items);
    }

    std::string particle_effect_document::binding(std::size_t emitter, assets::particle_property property) const
    {
        const json* value = emitter_value(emitter, "bindings." + std::string{assets::particle_property_name(property)});
        return value != nullptr && value->is_string() ? value->get<std::string>() : std::string{};
    }

    bool particle_effect_document::set_binding(std::size_t emitter,
                                               assets::particle_property property,
                                               std::string_view parameter)
    {
        const std::string path = "bindings." + std::string{assets::particle_property_name(property)};
        return set_emitter_value(emitter, path, parameter.empty() ? json{} : json(std::string{parameter}));
    }

    // -- Curves over life ---------------------------------------------------------

    std::size_t particle_effect_document::curve_key_count(std::size_t emitter, particle_curve curve) const
    {
        const json* keys = emitter_value(emitter, particle_curve_key(curve));
        return keys != nullptr && keys->is_array() ? keys->size() : 0;
    }

    float particle_effect_document::curve_key_time(std::size_t emitter, particle_curve curve, std::size_t key) const
    {
        const json* found = emitter_value(emitter, std::string{particle_curve_key(curve)} + "." + std::to_string(key));
        return found != nullptr && found->is_object() ? float_of(found->value("time", json{}), 0.0f) : 0.0f;
    }

    core::math::vec4
    particle_effect_document::curve_key_value(std::size_t emitter, particle_curve curve, std::size_t key) const
    {
        const json* found = emitter_value(emitter, std::string{particle_curve_key(curve)} + "." + std::to_string(key));
        if (found == nullptr || !found->is_object() || !found->contains("value"))
        {
            return core::math::vec4{1.0f};
        }
        return vec4_of((*found)["value"], core::math::vec4{1.0f});
    }

    std::optional<std::size_t> particle_effect_document::add_curve_key(std::size_t emitter,
                                                                       particle_curve curve,
                                                                       float time,
                                                                       const core::math::vec4& value)
    {
        if (find_emitter(emitter) == nullptr || curve_key_count(emitter, curve) >= assets::max_particle_curve_keys)
        {
            return std::nullopt;
        }
        const json* keys = emitter_value(emitter, particle_curve_key(curve));
        json edited = keys != nullptr && keys->is_array() ? *keys : json::array();
        edited.push_back(curve_key_json(curve, time, value));
        const std::size_t index = sort_curve(edited, edited.size() - 1);
        if (!set_emitter_value(emitter, particle_curve_key(curve), edited))
        {
            return std::nullopt;
        }
        return index;
    }

    std::optional<std::size_t> particle_effect_document::set_curve_key(
        std::size_t emitter, particle_curve curve, std::size_t key, float time, const core::math::vec4& value)
    {
        if (key >= curve_key_count(emitter, curve))
        {
            return std::nullopt;
        }
        json edited = *emitter_value(emitter, particle_curve_key(curve));
        edited[key] = curve_key_json(curve, time, value);
        const std::size_t index = sort_curve(edited, key);
        if (!set_emitter_value(emitter, particle_curve_key(curve), edited))
        {
            return std::nullopt;
        }
        return index;
    }

    bool particle_effect_document::remove_curve_key(std::size_t emitter, particle_curve curve, std::size_t key)
    {
        return remove_emitter_item(emitter, particle_curve_key(curve), key);
    }

    // -- Selection and the engine's reading ---------------------------------------

    void particle_effect_document::select(std::optional<std::size_t> emitter)
    {
        const std::size_t count = emitter_count();
        if (emitter.has_value() && *emitter >= count)
        {
            emitter = count > 0 ? std::optional<std::size_t>{count - 1} : std::nullopt;
        }
        m_selected = emitter;
    }

    std::optional<assets::particle_effect> particle_effect_document::parse(std::string_view label,
                                                                           particle_effect_diagnostic& diagnostic) const
    {
        std::string error;
        std::optional<assets::particle_effect> effect = assets::parse_particle_effect(m_json.dump(), label, &error);
        diagnostic = effect.has_value() ? particle_effect_diagnostic{} : diagnose_particle_effect_error(error);
        return effect;
    }

    void particle_effect_document::changed() noexcept
    {
        ++m_revision;
    }

    // -- Rebuilding an effect -----------------------------------------------------

    void rebuild_particle_effect(particle_effect_document& document, const assets::particle_effect& effect)
    {
        document.reset();
        for (const assets::particle_parameter& parameter : effect.parameters)
        {
            document.add_parameter(parameter.name, parameter.kind, parameter.value);
        }
        const assets::particle_emitter defaults{};
        for (const assets::particle_emitter& emitter : effect.emitters)
        {
            const std::optional<std::size_t> added = document.add_emitter(emitter.name);
            if (!added.has_value())
            {
                return;
            }
            const std::size_t at = *added;
            // Each value the emitter sets apart from the engine's default, as the panel's widgets write it.
            const auto number = [&](std::string_view path, float value, float fallback)
            {
                if (value != fallback)
                {
                    document.set_emitter_number(at, path, value);
                }
            };
            const auto count = [&](std::string_view path, uint32_t value, uint32_t fallback)
            {
                if (value != fallback)
                {
                    document.set_emitter_value(at, path, value);
                }
            };
            const auto flag = [&](std::string_view path, bool value, bool fallback)
            {
                if (value != fallback)
                {
                    document.set_emitter_value(at, path, value);
                }
            };
            const auto range =
                [&](std::string_view path, const assets::particle_range& value, const assets::particle_range& fallback)
            {
                if (value != fallback)
                {
                    document.set_emitter_range(at, path, value);
                }
            };
            const auto vec3 =
                [&](std::string_view path, const core::math::vec3& value, const core::math::vec3& fallback)
            {
                if (value != fallback)
                {
                    document.set_emitter_vec3(at, path, value);
                }
            };
            const auto name = [&](std::string_view path, std::string_view value, std::string_view fallback)
            {
                if (value != fallback)
                {
                    document.set_emitter_value(at, path, std::string{value});
                }
            };

            count("max_particles", emitter.max_particles, defaults.max_particles);
            number("duration", emitter.duration, defaults.duration);
            flag("looping", emitter.looping, defaults.looping);
            number("start_delay", emitter.start_delay, defaults.start_delay);
            number("rate", emitter.rate, defaults.rate);
            for (const assets::particle_burst& burst : emitter.bursts)
            {
                const std::optional<std::size_t> item = document.add_emitter_item(at, "bursts", json::object());
                if (!item.has_value())
                {
                    continue;
                }
                const std::string path = "bursts." + std::to_string(*item);
                const assets::particle_burst fallback{};
                document.set_emitter_number(at, path + ".time", burst.time);
                document.set_emitter_value(at, path + ".count", burst.count);
                count(path + ".cycles", burst.cycles, fallback.cycles);
                number(path + ".interval", burst.interval, fallback.interval);
            }

            name("shape.type", particle_shape_name(emitter.shape.type), particle_shape_name(defaults.shape.type));
            number("shape.radius", emitter.shape.radius, defaults.shape.radius);
            vec3("shape.extents", emitter.shape.extents, defaults.shape.extents);
            flag("shape.surface", emitter.shape.surface, defaults.shape.surface);
            number("shape.spread", emitter.shape.spread, defaults.shape.spread);
            flag("shape.radial", emitter.shape.radial, defaults.shape.radial);

            range("lifetime", emitter.lifetime, defaults.lifetime);
            range("speed", emitter.speed, defaults.speed);
            range("size", emitter.size, defaults.size);
            range("rotation", emitter.rotation, defaults.rotation);
            range("angular_velocity", emitter.angular_velocity, defaults.angular_velocity);
            if (emitter.color_min != defaults.color_min || emitter.color_max != defaults.color_max)
            {
                document.set_emitter_color(at, emitter.color_min, emitter.color_max);
            }
            for (const assets::particle_color_key& key : emitter.color_over_life)
            {
                document.add_curve_key(at, particle_curve::color, key.time, key.value);
            }
            for (const assets::particle_scalar_key& key : emitter.size_over_life)
            {
                document.add_curve_key(at, particle_curve::size, key.time, core::math::vec4{key.value, 0, 0, 0});
            }

            vec3("forces.gravity", emitter.gravity, defaults.gravity);
            number("forces.drag", emitter.drag, defaults.drag);
            number("forces.noise.strength", emitter.noise.strength, defaults.noise.strength);
            number("forces.noise.frequency", emitter.noise.frequency, defaults.noise.frequency);
            number("forces.noise.scroll", emitter.noise.scroll, defaults.noise.scroll);
            for (const assets::particle_attractor& attractor : emitter.attractors)
            {
                const std::optional<std::size_t> item =
                    document.add_emitter_item(at, "forces.attractors", json::object());
                if (!item.has_value())
                {
                    continue;
                }
                const std::string path = "forces.attractors." + std::to_string(*item);
                const assets::particle_attractor fallback{};
                vec3(path + ".position", attractor.position, fallback.position);
                number(path + ".strength", attractor.strength, fallback.strength);
                number(path + ".radius", attractor.radius, fallback.radius);
            }

            flag("collision.enabled", emitter.collision.enabled, defaults.collision.enabled);
            number("collision.bounce", emitter.collision.bounce, defaults.collision.bounce);
            number("collision.friction", emitter.collision.friction, defaults.collision.friction);
            number("collision.radius_scale", emitter.collision.radius_scale, defaults.collision.radius_scale);
            name("collision.mode",
                 particle_collision_mode_name(emitter.collision.mode),
                 particle_collision_mode_name(defaults.collision.mode));
            name("space", particle_space_name(emitter.space), particle_space_name(defaults.space));

            const assets::particle_render_settings& render = emitter.render;
            name(
                "render.mode", particle_render_mode_name(render.mode), particle_render_mode_name(defaults.render.mode));
            name("render.texture", render.texture, defaults.render.texture);
            name("render.mesh", render.mesh, defaults.render.mesh);
            count("render.flipbook.columns", render.flipbook.columns, defaults.render.flipbook.columns);
            count("render.flipbook.rows", render.flipbook.rows, defaults.render.flipbook.rows);
            number("render.flipbook.fps", render.flipbook.fps, defaults.render.flipbook.fps);
            flag("render.flipbook.over_life", render.flipbook.over_life, defaults.render.flipbook.over_life);
            flag("render.flipbook.random_start", render.flipbook.random_start, defaults.render.flipbook.random_start);
            name("render.blend", particle_blend_name(render.blend), particle_blend_name(defaults.render.blend));
            flag("render.lit", render.lit, defaults.render.lit);
            number("render.softness", render.softness, defaults.render.softness);
            flag("render.sort", render.sort, defaults.render.sort);
            number("render.stretch", render.stretch, defaults.render.stretch);

            for (const assets::particle_binding& binding : emitter.bindings)
            {
                if (binding.parameter < effect.parameters.size())
                {
                    document.set_binding(at, binding.property, effect.parameters[binding.parameter].name);
                }
            }
            count("seed", emitter.seed, defaults.seed);
        }
        document.select(effect.emitters.empty() ? std::nullopt : std::optional<std::size_t>{0});
        document.settle();
    }
} // namespace editor
