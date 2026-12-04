// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file project_settings_panel.cpp
 * @brief The standalone editor's Project Settings window: the open project's file (app/project.hpp) — its name,
 *        content root, startup scene, game modules and module libraries — and the default settings it gives, edited
 *        and written back with Apply, or dropped with Revert. The engine reads the file when it starts, so the edits
 *        take effect when the project is next opened ("Apply and reopen" does both); the Settings panel shows the
 *        values in effect now, after the user's settings file, the environment and the command line.
 */

#ifdef ALPHAENGINE_HAS_IMGUI

#include <cstdio>
#include <filesystem>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <imgui.h>

#include <core/os/os.hpp>
#include <editor/asset_catalog.hpp>
#include <editor/editor_layer.hpp>
#include <editor/project_files.hpp>
#include <editor/project_settings.hpp>
#include <runtime/engine.hpp>

namespace editor
{
    namespace
    {
        template<std::size_t Size>
        void assign(std::array<char, Size>& buffer, const std::string& text)
        {
            std::snprintf(buffer.data(), buffer.size(), "%s", text.c_str());
        }

        std::string join_lines(const std::vector<std::string>& lines)
        {
            std::string text;
            for (const std::string& line : lines)
            {
                text += line;
                text += '\n';
            }
            return text;
        }

        // The non-blank lines of @p text, trimmed.
        std::vector<std::string> split_lines(const char* text)
        {
            std::vector<std::string> lines;
            std::istringstream stream{text};
            for (std::string line; std::getline(stream, line);)
            {
                const std::size_t first = line.find_first_not_of(" \t\r");
                if (first == std::string::npos)
                {
                    continue;
                }
                const std::size_t last = line.find_last_not_of(" \t\r");
                lines.push_back(line.substr(first, last - first + 1));
            }
            return lines;
        }

        bool same(const project_document& left, const project_document& right)
        {
            return project_document_json(left) == project_document_json(right);
        }
    } // namespace

    void editor_layer::load_project_settings()
    {
        m_project_settings.loaded = true;
        m_project_settings.file = m_context->project().file;
        m_project_settings.document.reset();
        m_project_settings.saved.reset();
        if (m_project_settings.file.empty())
        {
            m_project_settings.message = "the editor runs no project file";
            return;
        }
        std::string error;
        m_project_settings.document = read_project_document(m_project_settings.file, error);
        if (!m_project_settings.document.has_value())
        {
            m_project_settings.message = error;
            return;
        }
        const project_document& document = *m_project_settings.document;
        m_project_settings.saved = document;
        assign(m_project_settings.name, document.name);
        assign(m_project_settings.content_root, document.content_root);
        assign(m_project_settings.startup_scene, document.startup_scene);
        assign(m_project_settings.modules, join_lines(document.modules));
        assign(m_project_settings.module_libraries, join_lines(document.module_libraries));
        m_project_settings.message.clear();
    }

    void editor_layer::draw_project_settings_window()
    {
        if (!m_show.project_settings)
        {
            return;
        }
        if (!m_project_settings.loaded)
        {
            load_project_settings();
        }
        ImGui::SetNextWindowPos(ImVec2{820.0f, 80.0f}, ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(ImVec2{560.0f, 520.0f}, ImGuiCond_FirstUseEver);
        if (!ImGui::Begin("Project Settings", &m_show.project_settings))
        {
            ImGui::End();
            return;
        }
        project_settings_state& state = m_project_settings;
        if (!state.document.has_value())
        {
            ImGui::TextWrapped("%s", state.message.c_str());
            if (ImGui::Button("Read again"))
            {
                load_project_settings();
            }
            ImGui::End();
            return;
        }
        project_document& document = *state.document;
        ImGui::TextDisabled("%s", core::os::path_to_utf8(state.file).c_str());

        ImGui::SeparatorText("Project");
        ImGui::InputText("Name", state.name.data(), state.name.size());
        ImGui::InputTextWithHint(
            "Content root", "content (beside the project file)", state.content_root.data(), state.content_root.size());
        ImGui::InputTextWithHint("Startup scene", "none", state.startup_scene.data(), state.startup_scene.size());
        if (ImGui::BeginCombo("##scenes", "Pick a scene", ImGuiComboFlags_NoPreview))
        {
            asset_filter filter;
            filter.search = ".scene";
            filter.kinds = kind_bit(asset_kind::scene);
            for (const folder_entry& entry : filter_assets(*m_engine->asset_database, {}, filter))
            {
                if (ImGui::Selectable(entry.path.c_str()))
                {
                    assign(state.startup_scene, entry.path);
                }
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        ImGui::TextDisabled("from the open content root");
        ImGui::TextUnformatted("Game modules, one per line, in the order their bootstraps run:");
        ImGui::InputTextMultiline(
            "##modules", state.modules.data(), state.modules.size(), ImVec2{-1.0f, ImGui::GetTextLineHeight() * 4});
        if (const std::string skipped = describe_skipped_modules(m_context->project().skipped_modules);
            !skipped.empty())
        {
            ImGui::TextColored(ImVec4{1.0f, 0.7f, 0.2f, 1.0f}, "%s", "Not running here:");
            ImGui::SameLine();
            ImGui::TextWrapped("%s", skipped.c_str());
        }
        ImGui::TextUnformatted("Game module libraries, one per line, loaded before the modules:");
        ImGui::InputTextMultiline("##libraries",
                                  state.module_libraries.data(),
                                  state.module_libraries.size(),
                                  ImVec2{-1.0f, ImGui::GetTextLineHeight() * 3});

        document.name = state.name.data();
        document.content_root = state.content_root.data();
        document.startup_scene = state.startup_scene.data();
        document.modules = split_lines(state.modules.data());
        document.module_libraries = split_lines(state.module_libraries.data());

        ImGui::SeparatorText("Default settings");
        ImGui::TextWrapped("The project's defaults, in the shape of settings.json: the user's settings file, the "
                           "environment and the command line override them. The Settings panel shows the values "
                           "in effect.");
        std::optional<std::string> removed;
        if (ImGui::BeginTable("##settings", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV))
        {
            ImGui::TableSetupColumn("Setting");
            ImGui::TableSetupColumn("Value");
            ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed);
            for (const auto& [key, value] : flatten_project_settings(document.settings))
            {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                const std::string text = format_project_setting_value(value);
                if (ImGui::Selectable(
                        key.c_str(), key == state.setting_key.data(), ImGuiSelectableFlags_SpanAllColumns))
                {
                    assign(state.setting_key, key);
                    assign(state.setting_value, text);
                }
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(text.c_str());
                ImGui::TableNextColumn();
                ImGui::PushID(key.c_str());
                if (ImGui::SmallButton("Remove"))
                {
                    removed = key;
                }
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        if (removed.has_value())
        {
            remove_project_setting(document.settings, *removed);
        }
        ImGui::SetNextItemWidth(200.0f);
        ImGui::InputTextWithHint("##key", "section.key", state.setting_key.data(), state.setting_key.size());
        ImGui::SameLine();
        ImGui::SetNextItemWidth(200.0f);
        ImGui::InputTextWithHint("##value", "value", state.setting_value.data(), state.setting_value.size());
        ImGui::SameLine();
        if (ImGui::Button("Set"))
        {
            if (set_project_setting(document.settings,
                                    state.setting_key.data(),
                                    parse_project_setting_value(state.setting_value.data())))
            {
                state.message.clear();
            }
            else
            {
                state.message = std::string{"cannot set '"} + state.setting_key.data() +
                                "': a setting is section.key, and its section is not a value";
            }
        }

        ImGui::Separator();
        const bool changed = !state.saved.has_value() || !same(document, *state.saved);
        ImGui::BeginDisabled(!changed);
        bool apply = ImGui::Button("Apply");
        ImGui::SameLine();
        const bool reopen = ImGui::Button("Apply and reopen");
        ImGui::SameLine();
        const bool revert = ImGui::Button("Revert");
        ImGui::EndDisabled();
        apply = apply || reopen;
        if (changed)
        {
            ImGui::SameLine();
            ImGui::TextUnformatted("unsaved changes");
        }
        if (!state.message.empty())
        {
            ImGui::TextWrapped("%s", state.message.c_str());
        }
        ImGui::End();

        if (revert)
        {
            load_project_settings();
        }
        else if (apply)
        {
            std::string error;
            if (write_project_document(state.file, document, error))
            {
                state.saved = document;
                state.message = "written; the engine reads it when the project is next opened";
                if (reopen)
                {
                    open_project(state.file);
                }
            }
            else
            {
                state.message = error;
            }
        }
    }
} // namespace editor

#endif // ALPHAENGINE_HAS_IMGUI
