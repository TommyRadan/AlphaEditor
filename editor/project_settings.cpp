// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <editor/project_settings.hpp>

#include <fstream>
#include <iterator>
#include <set>

#include <core/os/os.hpp>

namespace editor
{
    namespace
    {
        namespace fs = std::filesystem;

        // The parts of a dotted key; empty when any part is.
        std::vector<std::string> key_parts(std::string_view dotted_key)
        {
            std::vector<std::string> parts;
            std::size_t start = 0;
            while (true)
            {
                const std::size_t dot = dotted_key.find('.', start);
                const std::string_view part = dotted_key.substr(start, dot - start);
                if (part.empty())
                {
                    return {};
                }
                parts.emplace_back(part);
                if (dot == std::string_view::npos)
                {
                    return parts;
                }
                start = dot + 1;
            }
        }

        std::vector<std::string> string_list(const nlohmann::ordered_json& value)
        {
            std::vector<std::string> list;
            if (value.is_array())
            {
                for (const nlohmann::ordered_json& entry : value)
                {
                    if (entry.is_string())
                    {
                        list.push_back(entry.get<std::string>());
                    }
                }
            }
            return list;
        }

        std::string string_field(const nlohmann::ordered_json& file, const char* key)
        {
            const auto found = file.find(key);
            return found != file.end() && found->is_string() ? found->get<std::string>() : std::string{};
        }

        void flatten(const nlohmann::ordered_json& value,
                     const std::string& prefix,
                     std::vector<std::pair<std::string, nlohmann::ordered_json>>& out)
        {
            for (const auto& [key, entry] : value.items())
            {
                std::string dotted = prefix;
                if (!dotted.empty())
                {
                    dotted += '.';
                }
                dotted += key;
                if (entry.is_object())
                {
                    flatten(entry, dotted, out);
                }
                else
                {
                    out.emplace_back(dotted, entry);
                }
            }
        }

        // Sets or erases @p key of @p object: erased when @p keep is false.
        template<typename Value>
        void set_or_erase(nlohmann::ordered_json& object, const char* key, bool keep, const Value& value)
        {
            if (keep)
            {
                object[key] = value;
            }
            else
            {
                object.erase(key);
            }
        }
    } // namespace

    std::optional<project_document> read_project_document(const fs::path& path, std::string& error)
    {
        std::ifstream stream{path, std::ios::binary};
        if (!stream)
        {
            error = "cannot read " + core::os::path_to_utf8(path);
            return std::nullopt;
        }
        const std::string text{std::istreambuf_iterator<char>{stream}, std::istreambuf_iterator<char>{}};
        nlohmann::ordered_json file = nlohmann::ordered_json::parse(text, nullptr, false);
        if (!file.is_object() || string_field(file, "format") != "alphaengine.project")
        {
            error = core::os::path_to_utf8(path) + " is not a project file";
            return std::nullopt;
        }
        project_document document;
        document.name = string_field(file, "name");
        document.content_root = string_field(file, "content_root");
        document.startup_scene = string_field(file, "startup_scene");
        document.modules = string_list(file.value("modules", nlohmann::ordered_json::array()));
        document.module_libraries = string_list(file.value("module_libraries", nlohmann::ordered_json::array()));
        if (const auto settings = file.find("settings"); settings != file.end() && settings->is_object())
        {
            document.settings = *settings;
        }
        document.file = std::move(file);
        return document;
    }

    nlohmann::ordered_json project_document_json(const project_document& document)
    {
        nlohmann::ordered_json file = document.file.is_object() ? document.file : nlohmann::ordered_json::object();
        file["name"] = document.name;
        set_or_erase(file, "content_root", !document.content_root.empty(), document.content_root);
        set_or_erase(file, "startup_scene", !document.startup_scene.empty(), document.startup_scene);
        set_or_erase(file, "modules", !document.modules.empty(), document.modules);
        set_or_erase(file, "module_libraries", !document.module_libraries.empty(), document.module_libraries);
        set_or_erase(file, "settings", document.settings.is_object() && !document.settings.empty(), document.settings);
        return file;
    }

    bool write_project_document(const fs::path& path, const project_document& document, std::string& error)
    {
        if (document.name.empty())
        {
            error = "a project needs a name";
            return false;
        }
        if (!document.settings.is_object())
        {
            error = "a project's settings are an object of sections";
            return false;
        }
        std::ofstream stream{path, std::ios::binary | std::ios::trunc};
        stream << project_document_json(document).dump(4) << '\n';
        if (!stream)
        {
            error = "cannot write " + core::os::path_to_utf8(path);
            return false;
        }
        return true;
    }

    std::vector<std::pair<std::string, nlohmann::ordered_json>>
    flatten_project_settings(const nlohmann::ordered_json& settings)
    {
        std::vector<std::pair<std::string, nlohmann::ordered_json>> values;
        if (settings.is_object())
        {
            flatten(settings, {}, values);
        }
        return values;
    }

    bool set_project_setting(nlohmann::ordered_json& settings,
                             std::string_view dotted_key,
                             const nlohmann::ordered_json& value)
    {
        const std::vector<std::string> parts = key_parts(dotted_key);
        if (parts.empty() || !settings.is_object())
        {
            return false;
        }
        nlohmann::ordered_json* object = &settings;
        for (std::size_t index = 0; index + 1 < parts.size(); ++index)
        {
            nlohmann::ordered_json& next = (*object)[parts[index]];
            if (next.is_null())
            {
                next = nlohmann::ordered_json::object();
            }
            if (!next.is_object())
            {
                return false;
            }
            object = &next;
        }
        (*object)[parts.back()] = value;
        return true;
    }

    bool remove_project_setting(nlohmann::ordered_json& settings, std::string_view dotted_key)
    {
        const std::vector<std::string> parts = key_parts(dotted_key);
        if (parts.empty() || !settings.is_object())
        {
            return false;
        }
        std::vector<nlohmann::ordered_json*> path{&settings};
        for (std::size_t index = 0; index + 1 < parts.size(); ++index)
        {
            const auto next = path.back()->find(parts[index]);
            if (next == path.back()->end() || !next->is_object())
            {
                return false;
            }
            path.push_back(&*next);
        }
        if (path.back()->erase(parts.back()) == 0)
        {
            return false;
        }
        // The objects the value leaves empty go too, innermost first.
        for (std::size_t index = path.size() - 1; index > 0 && path[index]->empty(); --index)
        {
            path[index - 1]->erase(parts[index - 1]);
        }
        return true;
    }

    std::vector<settings_row> settings_rows(const core::settings_sources& sources,
                                            const nlohmann::ordered_json& project_settings)
    {
        std::vector<std::pair<std::string, nlohmann::ordered_json>> project =
            flatten_project_settings(project_settings);
        std::set<std::string> seen;
        std::vector<settings_row> rows;
        rows.reserve(sources.values().size());
        for (const core::settings_value_source& source : sources.values())
        {
            settings_row row;
            row.key = source.section + "." + source.key;
            row.registered = true;
            row.effective = source.value;
            row.layer = source.layer;
            row.layers = source.layers;
            for (const auto& [key, value] : project)
            {
                if (key == row.key)
                {
                    row.project = value;
                }
            }
            row.overridden = row.project.has_value() && row.layer > core::settings_layer::project;
            seen.insert(row.key);
            rows.push_back(std::move(row));
        }
        for (auto& [key, value] : project)
        {
            if (!seen.contains(key))
            {
                settings_row row;
                row.key = key;
                row.project = std::move(value);
                rows.push_back(std::move(row));
            }
        }
        return rows;
    }

    nlohmann::ordered_json parse_project_setting_value(std::string_view text)
    {
        nlohmann::ordered_json value = nlohmann::ordered_json::parse(text, nullptr, false);
        if (value.is_discarded() || value.is_object() || value.is_array())
        {
            return nlohmann::ordered_json(std::string{text});
        }
        return value;
    }

    std::string format_project_setting_value(const nlohmann::ordered_json& value)
    {
        return value.is_string() ? value.get<std::string>() : value.dump();
    }
} // namespace editor
