// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <editor/sequence_document.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <numeric>
#include <utility>

#include <core/os/os.hpp>
#include <core/vfs/vfs.hpp>

namespace editor
{
    namespace
    {
        using json = nlohmann::ordered_json;

        constexpr std::string_view k_format = "alphaengine.sequence";
        constexpr float k_default_length = 5.0f;
        // Keys this close in time are one key to a recording.
        constexpr float k_same_time = 0.01f;

        // A time as a file keeps it: to the millisecond, so a drag does not leave long decimals behind.
        double stored_time(float time)
        {
            return std::round(static_cast<double>(time) * 1000.0) / 1000.0;
        }

        float time_of(const json& key)
        {
            const auto found = key.find("time");
            return found != key.end() && found->is_number() ? found->get<float>() : 0.0f;
        }

        bool targeted(assets::sequence_track_kind kind)
        {
            return kind != assets::sequence_track_kind::camera && kind != assets::sequence_track_kind::event;
        }

        json vec3_json(const core::math::vec3& value)
        {
            return json::array({value.x, value.y, value.z});
        }
    } // namespace

    sequence_diagnostic diagnose_sequence_error(std::string_view error)
    {
        sequence_diagnostic diagnostic{std::string{error}, std::nullopt};
        constexpr std::string_view k_track = "track ";
        const std::size_t at = error.find(k_track);
        if (at != std::string_view::npos)
        {
            std::size_t number = 0;
            const char* begin = error.data() + at + k_track.size();
            const auto [end, problem] = std::from_chars(begin, error.data() + error.size(), number);
            if (problem == std::errc{} && end != begin && number > 0)
            {
                diagnostic.track = number - 1;
            }
        }
        return diagnostic;
    }

    json default_sequence_key(assets::sequence_track_kind kind)
    {
        switch (kind)
        {
        case assets::sequence_track_kind::transform:
            return json{{"position", json::array({0.0, 0.0, 0.0})}};
        case assets::sequence_track_kind::camera:
            return json{{"camera", "camera"}};
        case assets::sequence_track_kind::active:
            return json{{"active", true}};
        case assets::sequence_track_kind::animation:
            return json{{"clip", "idle"}, {"fade", 0.2}, {"loop", true}};
        case assets::sequence_track_kind::audio:
            return json::object();
        case assets::sequence_track_kind::event:
            return json{{"event", "event"}};
        case assets::sequence_track_kind::dialogue:
            return json{{"line", "line"}};
        }
        return json::object();
    }

    void sequence_document::reset()
    {
        m_json = json{{"format", k_format}, {"version", 1}, {"length", k_default_length}, {"tracks", json::array()}};
        m_path.clear();
        m_selection = {};
        m_undo.clear();
        m_redo.clear();
        m_undo_states.clear();
        m_redo_states.clear();
        m_open_change = false;
        m_state = m_next_state++;
        m_saved_state = m_state;
        changed();
    }

    bool sequence_document::open(const std::string& path, std::string& error)
    {
        std::string text;
        std::string read_error;
        if (!core::default_vfs().read_text_file(core::os::utf8_path(path), text, &read_error))
        {
            error = "'" + path + "' could not be read: " + read_error;
            return false;
        }
        json sequence = json::parse(text, nullptr, false);
        if (sequence.is_discarded() || !sequence.is_object())
        {
            error = "'" + path + "' is not JSON";
            return false;
        }
        const auto format = sequence.find("format");
        if (format == sequence.end() || !format->is_string() || format->get<std::string>() != k_format)
        {
            error = "'" + path + "' is not a sequence";
            return false;
        }
        if (!sequence.contains("tracks") || !sequence["tracks"].is_array())
        {
            sequence["tracks"] = json::array();
        }
        for (json& track : sequence["tracks"])
        {
            if (track.is_object() && track.contains("keys") && track["keys"].is_array())
            {
                sort_keys(track, 0);
            }
        }
        reset();
        m_json = std::move(sequence);
        m_path = path;
        changed();
        return true;
    }

    bool sequence_document::save(std::string& error)
    {
        if (m_path.empty())
        {
            error = "the sequence has no file yet: save it as one";
            return false;
        }
        return save_as(m_path, error);
    }

    bool sequence_document::save_as(const std::string& path, std::string& error)
    {
        if (!assets::is_sequence_path(path))
        {
            error = "a sequence's file name ends in " + std::string{assets::sequence_extension};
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

    std::string sequence_document::text() const
    {
        return m_json.dump(4) + "\n";
    }

    json& sequence_document::modify()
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

    void sequence_document::undo()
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
        select(m_selection.track, m_selection.key);
        changed();
    }

    void sequence_document::redo()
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
        select(m_selection.track, m_selection.key);
        changed();
    }

    float sequence_document::length() const
    {
        const auto found = m_json.find("length");
        return found != m_json.end() && found->is_number() ? found->get<float>() : 0.0f;
    }

    bool sequence_document::set_length(float seconds)
    {
        if (!(seconds > 0.0f) || !std::isfinite(seconds) || seconds < last_key_time())
        {
            return false;
        }
        modify()["length"] = stored_time(seconds);
        return true;
    }

    float sequence_document::last_key_time() const
    {
        float last = 0.0f;
        for (std::size_t track = 0; track < track_count(); ++track)
        {
            for (std::size_t index = 0; index < key_count(track); ++index)
            {
                last = std::max(last, key_time(track, index));
            }
        }
        return last;
    }

    std::size_t sequence_document::track_count() const
    {
        const auto found = m_json.find("tracks");
        return found != m_json.end() && found->is_array() ? found->size() : 0;
    }

    const json* sequence_document::find_track(std::size_t track) const
    {
        const auto found = m_json.find("tracks");
        if (found == m_json.end() || !found->is_array() || track >= found->size() || !(*found)[track].is_object())
        {
            return nullptr;
        }
        return &(*found)[track];
    }

    assets::sequence_track_kind sequence_document::track_kind(std::size_t track) const
    {
        const json* found = find_track(track);
        const std::optional<assets::sequence_track_kind> kind =
            found != nullptr ? assets::parse_sequence_track_kind(found->value("type", std::string{})) : std::nullopt;
        return kind.value_or(assets::sequence_track_kind::transform);
    }

    std::string sequence_document::track_target(std::size_t track) const
    {
        const json* found = find_track(track);
        if (found == nullptr)
        {
            return {};
        }
        const auto target = found->find("target");
        return target != found->end() && target->is_string() ? target->get<std::string>() : std::string{};
    }

    bool sequence_document::track_smooth(std::size_t track) const
    {
        const json* found = find_track(track);
        return found != nullptr && found->value("interpolation", std::string{}) == "smooth";
    }

    std::string sequence_document::track_label(std::size_t track) const
    {
        std::string label{assets::sequence_track_kind_name(track_kind(track))};
        const std::string target = track_target(track);
        if (!target.empty())
        {
            label += ": " + target;
        }
        return label;
    }

    std::size_t sequence_document::add_track(assets::sequence_track_kind kind, std::string_view target)
    {
        json track{{"type", std::string{assets::sequence_track_kind_name(kind)}}};
        if (targeted(kind))
        {
            track["target"] = target.empty() ? std::string{"node"} : std::string{target};
        }
        track["keys"] = json::array();
        json& tracks = modify()["tracks"];
        if (!tracks.is_array())
        {
            tracks = json::array();
        }
        tracks.push_back(std::move(track));
        m_selection = {tracks.size() - 1, std::nullopt};
        return tracks.size() - 1;
    }

    bool sequence_document::remove_track(std::size_t track)
    {
        if (find_track(track) == nullptr)
        {
            return false;
        }
        json& tracks = modify()["tracks"];
        tracks.erase(tracks.begin() + static_cast<std::ptrdiff_t>(track));
        if (m_selection.track.has_value())
        {
            if (*m_selection.track == track)
            {
                m_selection = {};
            }
            else if (*m_selection.track > track)
            {
                m_selection.track = *m_selection.track - 1;
            }
        }
        return true;
    }

    bool sequence_document::move_track(std::size_t track, std::size_t to)
    {
        if (find_track(track) == nullptr || to >= track_count() || to == track)
        {
            return false;
        }
        json& tracks = modify()["tracks"];
        json moved = std::move(tracks[track]);
        tracks.erase(tracks.begin() + static_cast<std::ptrdiff_t>(track));
        tracks.insert(tracks.begin() + static_cast<std::ptrdiff_t>(to), std::move(moved));
        if (m_selection.track == track)
        {
            m_selection.track = to;
        }
        return true;
    }

    bool sequence_document::set_track_target(std::size_t track, std::string_view target)
    {
        if (find_track(track) == nullptr || !targeted(track_kind(track)) || target.empty())
        {
            return false;
        }
        (*find_track_for_edit(track))["target"] = std::string{target};
        return true;
    }

    bool sequence_document::set_track_smooth(std::size_t track, bool smooth)
    {
        if (find_track(track) == nullptr || track_kind(track) != assets::sequence_track_kind::transform)
        {
            return false;
        }
        json& edited = *find_track_for_edit(track);
        if (smooth)
        {
            edited["interpolation"] = "smooth";
        }
        else
        {
            edited.erase("interpolation");
        }
        return true;
    }

    std::size_t sequence_document::key_count(std::size_t track) const
    {
        const json* found = find_track(track);
        if (found == nullptr)
        {
            return 0;
        }
        const auto keys = found->find("keys");
        return keys != found->end() && keys->is_array() ? keys->size() : 0;
    }

    const json* sequence_document::key(std::size_t track, std::size_t key) const
    {
        if (key >= key_count(track))
        {
            return nullptr;
        }
        return &(*find_track(track))["keys"][key];
    }

    float sequence_document::key_time(std::size_t track, std::size_t key) const
    {
        const json* found = this->key(track, key);
        return found != nullptr ? time_of(*found) : 0.0f;
    }

    std::optional<std::size_t> sequence_document::add_key(std::size_t track, float time, const json& fields)
    {
        if (find_track(track) == nullptr)
        {
            return std::nullopt;
        }
        json made{{"time", stored_time(std::clamp(time, 0.0f, length()))}};
        const json given = fields.is_object() ? fields : default_sequence_key(track_kind(track));
        for (const auto& [field, value] : given.items())
        {
            if (field != "time")
            {
                made[field] = value;
            }
        }
        json& edited = *find_track_for_edit(track);
        if (!edited.contains("keys") || !edited["keys"].is_array())
        {
            edited["keys"] = json::array();
        }
        edited["keys"].push_back(std::move(made));
        const std::size_t index = sort_keys(edited, edited["keys"].size() - 1);
        m_selection = {track, index};
        return index;
    }

    bool sequence_document::remove_key(std::size_t track, std::size_t key)
    {
        if (this->key(track, key) == nullptr)
        {
            return false;
        }
        json& keys = (*find_track_for_edit(track))["keys"];
        keys.erase(keys.begin() + static_cast<std::ptrdiff_t>(key));
        if (m_selection.track == track && m_selection.key.has_value())
        {
            if (*m_selection.key == key)
            {
                m_selection.key.reset();
            }
            else if (*m_selection.key > key)
            {
                m_selection.key = *m_selection.key - 1;
            }
        }
        return true;
    }

    std::optional<std::size_t> sequence_document::move_key(std::size_t track, std::size_t key, float time)
    {
        if (this->key(track, key) == nullptr)
        {
            return std::nullopt;
        }
        json& edited = *find_track_for_edit(track);
        edited["keys"][key]["time"] = stored_time(std::clamp(time, 0.0f, length()));
        const std::size_t index = sort_keys(edited, key);
        if (m_selection.track == track && m_selection.key == key)
        {
            m_selection.key = index;
        }
        return index;
    }

    bool sequence_document::set_key_field(std::size_t track, std::size_t key, std::string_view field, const json& value)
    {
        if (this->key(track, key) == nullptr || field == "time" || field.empty())
        {
            return false;
        }
        json& edited = (*find_track_for_edit(track))["keys"][key];
        if (value.is_null())
        {
            edited.erase(std::string{field});
        }
        else
        {
            edited[std::string{field}] = value;
        }
        return true;
    }

    std::optional<std::size_t> sequence_document::set_transform_key(std::size_t track,
                                                                    float time,
                                                                    const core::math::vec3& position,
                                                                    const core::math::quat& rotation,
                                                                    const core::math::vec3& scale)
    {
        if (find_track(track) == nullptr || track_kind(track) != assets::sequence_track_kind::transform)
        {
            return std::nullopt;
        }
        const json fields{{"position", vec3_json(position)},
                          {"rotation", json::array({rotation.w, rotation.x, rotation.y, rotation.z})},
                          {"scale", vec3_json(scale)}};
        for (std::size_t index = 0; index < key_count(track); ++index)
        {
            if (std::abs(key_time(track, index) - time) < k_same_time)
            {
                json& edited = (*find_track_for_edit(track))["keys"][index];
                for (const auto& [field, value] : fields.items())
                {
                    edited[field] = value;
                }
                m_selection = {track, index};
                return index;
            }
        }
        return add_key(track, time, fields);
    }

    std::optional<std::size_t> sequence_document::transform_track_of(std::string_view target) const
    {
        for (std::size_t track = 0; track < track_count(); ++track)
        {
            if (track_kind(track) == assets::sequence_track_kind::transform && track_target(track) == target)
            {
                return track;
            }
        }
        return std::nullopt;
    }

    void sequence_document::select(std::optional<std::size_t> track, std::optional<std::size_t> key)
    {
        m_selection = {};
        if (track.has_value() && find_track(*track) != nullptr)
        {
            m_selection.track = track;
            if (key.has_value() && *key < key_count(*track))
            {
                m_selection.key = key;
            }
        }
    }

    std::optional<assets::sequence> sequence_document::parse(std::string_view label,
                                                             sequence_diagnostic& diagnostic) const
    {
        std::string error;
        std::optional<assets::sequence> parsed = assets::parse_sequence(text(), label, error);
        diagnostic = parsed.has_value() ? sequence_diagnostic{} : diagnose_sequence_error(error);
        return parsed;
    }

    json* sequence_document::find_track_for_edit(std::size_t track)
    {
        json& tracks = modify()["tracks"];
        return &tracks[track];
    }

    std::size_t sequence_document::sort_keys(json& track, std::size_t index)
    {
        json& keys = track["keys"];
        std::vector<std::size_t> order(keys.size());
        std::iota(order.begin(), order.end(), std::size_t{0});
        std::stable_sort(order.begin(),
                         order.end(),
                         [&keys](std::size_t a, std::size_t b) { return time_of(keys[a]) < time_of(keys[b]); });
        json sorted = json::array();
        std::size_t moved = index;
        for (std::size_t at = 0; at < order.size(); ++at)
        {
            if (order[at] == index)
            {
                moved = at;
            }
            sorted.push_back(std::move(keys[order[at]]));
        }
        keys = std::move(sorted);
        return moved;
    }

    void sequence_document::changed() noexcept
    {
        ++m_revision;
    }
} // namespace editor
