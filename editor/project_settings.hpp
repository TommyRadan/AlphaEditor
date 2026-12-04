// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file project_settings.hpp
 * @brief The Project Settings window's document: a project file (app/project.hpp) read for editing, its own fields
 *        and its default settings, written back with every other key it holds kept where it was.
 *
 * A project's @c settings object has the shape of @c settings.json: an object per section of scalar values
 * (@c {"window": {"title": "My Game"}}). The window lists it flattened, one dotted key per value
 * (@c window.title), and edits it through @ref set_project_setting and @ref remove_project_setting. The settings a
 * project gives are its defaults: the user's @c settings.json, the environment and the command line still override
 * them, and the engine reads them when it starts, so an edit takes effect when the project is next opened.
 *
 * Device-free and ImGui-free: the unit tests read, edit and write project files in temporary directories.
 */

#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include <core/settings_sources.hpp>

namespace editor
{
    /** @brief A project file open for editing: its fields, and the whole file as read, for the keys it keeps. */
    struct project_document
    {
        /** @brief The file as read, whose other keys are written back as they were. */
        nlohmann::ordered_json file = nlohmann::ordered_json::object();
        std::string name;
        /** @brief As the file spells it, relative to the file's directory; empty for the default, @c content. */
        std::string content_root;
        /** @brief A path under the content root or a scene's GUID; empty for none. */
        std::string startup_scene;
        std::vector<std::string> modules;
        std::vector<std::string> module_libraries;
        /** @brief The default settings, an object of sections. */
        nlohmann::ordered_json settings = nlohmann::ordered_json::object();
    };

    /**
     * @brief Reads @p path for editing; nothing, with the reason in @p error, when it cannot be read, is not JSON or
     *        is not a project file (its @c format).
     */
    std::optional<project_document> read_project_document(const std::filesystem::path& path, std::string& error);

    /**
     * @brief The file @p document writes: the file as read, with its fields set from the document, an empty optional
     *        field (content root, startup scene, modules, module libraries, settings) left out.
     */
    nlohmann::ordered_json project_document_json(const project_document& document);

    /**
     * @brief Writes @p document to @p path; false, with the reason in @p error, when it has no name, its settings are
     *        not an object, or the file cannot be written.
     */
    bool
    write_project_document(const std::filesystem::path& path, const project_document& document, std::string& error);

    /** @brief Every scalar of @p settings under its dotted key (@c window.title), in the file's order. */
    std::vector<std::pair<std::string, nlohmann::ordered_json>>
    flatten_project_settings(const nlohmann::ordered_json& settings);

    /**
     * @brief Sets the scalar at @p dotted_key (@c section.key, deeper with more dots) in @p settings, making the
     *        objects on its way; false when the key is empty, has an empty part, or a part on its way is a value.
     */
    bool set_project_setting(nlohmann::ordered_json& settings,
                             std::string_view dotted_key,
                             const nlohmann::ordered_json& value);

    /** @brief Removes the value at @p dotted_key, and any object it leaves empty; false when there was none. */
    bool remove_project_setting(nlohmann::ordered_json& settings, std::string_view dotted_key);

    /**
     * @brief A value typed into the window: @c true / @c false, a number, JSON (a quoted string, @c null), or else
     *        the text itself as a string.
     */
    nlohmann::ordered_json parse_project_setting_value(std::string_view text);

    /** @brief One setting as the window lists it: what is in effect, where it came from, and what the project sets. */
    struct settings_row
    {
        /** @brief Its dotted key, @c section.key. */
        std::string key;
        /** @brief Whether the engine has a record of it; false for a key only the project names. */
        bool registered{false};
        /** @brief The value in effect, and the layer it came from (as the engine resolved them when it started). */
        nlohmann::json effective;
        core::settings_layer layer{core::settings_layer::compiled_default};
        /** @brief What each layer that named it gave it, in the order they applied. */
        std::vector<core::settings_layer_value> layers;
        /** @brief What the project document, as edited, sets it to; nothing when it does not set it. */
        std::optional<nlohmann::ordered_json> project;
        /** @brief Whether the project sets it and a later layer (the settings file, the environment or the command
         *         line) gave the value in effect, so the project's value does not show while that layer names it. */
        bool overridden{false};
    };

    /**
     * @brief The window's rows: every setting @p sources records, in its order, with what @p project_settings sets
     *        it to, then the keys @p project_settings sets that @p sources does not record.
     */
    std::vector<settings_row> settings_rows(const core::settings_sources& sources,
                                            const nlohmann::ordered_json& project_settings);

    /** @brief How @p value is typed back into the window: a string bare, anything else as JSON. */
    std::string format_project_setting_value(const nlohmann::ordered_json& value);
} // namespace editor
