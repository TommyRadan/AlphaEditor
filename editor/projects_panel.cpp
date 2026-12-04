// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file projects_panel.cpp
 * @brief The standalone editor's Projects window: the project open now and how its engine stands against the
 *        editor's, the recently opened projects, opening one from disk and making a new one from the template beside
 *        the editor. Opening another project starts the editor again on it, once the scenes are saved or their
 *        changes dropped, and quits this one: the content root, the settings and the game modules are fixed when the
 *        engine starts.
 */

#ifdef ALPHAENGINE_HAS_IMGUI

#include <cstdio>
#include <filesystem>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

#include <imgui.h>

#include <alpha/version.hpp>
#include <app/project.hpp>
#include <core/log.hpp>
#include <core/os/os.hpp>
#include <editor/editor_layer.hpp>
#include <editor/process.hpp>
#include <editor/project_files.hpp>
#include <platform/platform.hpp>

namespace editor
{
    namespace
    {
        namespace fs = std::filesystem;

        // The frame the project rehearsal makes its project on, once the editor has drawn a few.
        constexpr int k_project_rehearsal_frame = 5;

        // The variable that would name the old project to the new editor over its --project option.
        constexpr const char* k_project_variable = "ALPHAENGINE_PROJECT";

        fs::path recent_projects_file()
        {
            return platform::pref_path("AlphaEngine", "AlphaEngine") / "recent_projects.json";
        }

        fs::path template_directory()
        {
            return platform::base_path() / "templates" / "hello_world";
        }

        engine_version editor_engine()
        {
            return engine_version{static_cast<int>(alpha::engine_version.major_version),
                                  static_cast<int>(alpha::engine_version.minor_version),
                                  static_cast<int>(alpha::engine_version.patch_version)};
        }

        void save_recent(const std::vector<fs::path>& recent)
        {
            std::string error;
            if (!write_recent_projects(recent_projects_file(), recent, error))
            {
                LOG_WRN("editor: cannot keep the recent projects: %s", error.c_str());
            }
        }

        void copy_into(std::array<char, 512>& buffer, const std::string& text)
        {
            std::snprintf(buffer.data(), buffer.size(), "%s", text.c_str());
        }

        // The project's name, as its file gives it, else its directory's.
        std::string project_label(const fs::path& file)
        {
            std::string error;
            if (const std::optional<app::project> project = app::read_project(file, error))
            {
                return project->name;
            }
            return core::os::path_to_utf8(file.parent_path().filename());
        }
    } // namespace

    void editor_layer::load_recent_projects()
    {
        if (m_projects.loaded)
        {
            return;
        }
        m_projects.loaded = true;
        m_projects.recent = read_recent_projects(recent_projects_file());
        const fs::path current = m_context->project().file;
        if (!current.empty())
        {
            remember_project(m_projects.recent, current);
            save_recent(m_projects.recent);
        }
        std::error_code ignored;
        copy_into(m_projects.new_parent, core::os::path_to_utf8(fs::current_path(ignored)));
    }

    void editor_layer::open_project(const fs::path& file)
    {
        std::error_code ignored;
        const fs::path target = fs::is_directory(file, ignored) ? file / app::k_project_file_name : file;
        if (!fs::is_regular_file(target, ignored))
        {
            m_projects.message = "no project at " + core::os::path_to_utf8(file);
            return;
        }
        std::string error;
        if (!app::read_project(target, error).has_value())
        {
            m_projects.message = error;
            return;
        }
        request(document_state::pending_action::open_project, core::os::path_to_utf8(target));
    }

    bool editor_layer::relaunch_on(const fs::path& file)
    {
        const fs::path executable = executable_path();
        if (executable.empty())
        {
            m_projects.message = "cannot tell where the editor's executable is";
            return false;
        }
        std::string error;
        if (!launch_detached(relaunch_command(executable, launch_arguments(), file), {k_project_variable}, error))
        {
            m_projects.message = error;
            LOG_ERR("editor: cannot open %s: %s", core::os::path_to_utf8(file).c_str(), error.c_str());
            return false;
        }
        remember_project(m_projects.recent, file);
        save_recent(m_projects.recent);
        LOG_INF("editor: opening %s in a new editor", core::os::path_to_utf8(file).c_str());
        return true;
    }

    std::optional<fs::path> editor_layer::create_project_from_fields()
    {
        const new_project_request request{template_directory(),
                                          core::os::utf8_path(m_projects.new_parent.data()),
                                          m_projects.new_name.data(),
                                          m_projects.new_kind == 0 ? project_kind::scripted : project_kind::native};
        std::string error;
        std::optional<fs::path> file = create_project(request, error);
        if (!file.has_value())
        {
            m_projects.message = error;
            return std::nullopt;
        }
        LOG_INF("editor: made the project %s", core::os::path_to_utf8(*file).c_str());
        remember_project(m_projects.recent, *file);
        save_recent(m_projects.recent);
        return file;
    }

    void editor_layer::rehearse_new_project()
    {
        if (m_project_rehearsal_frame < 0)
        {
            return;
        }
        ++m_project_rehearsal_frame;
        if (m_project_rehearsal_frame != k_project_rehearsal_frame)
        {
            return;
        }
        load_recent_projects();
        const std::optional<std::string> parent = core::os::environment_variable("ALPHAENGINE_EDITOR_NEW_PROJECT");
        const std::optional<std::string> kind = core::os::environment_variable("ALPHAENGINE_EDITOR_NEW_PROJECT_KIND");
        copy_into(m_projects.new_parent, parent.value_or(""));
        std::snprintf(m_projects.new_name.data(), m_projects.new_name.size(), "%s", "Rehearsal Game");
        m_projects.new_kind = kind.value_or("") == "native" ? 1 : 0;
        m_show.projects = true;
        m_show.project_settings = true;
        if (!create_project_from_fields().has_value())
        {
            LOG_ERR("editor: project rehearsal: %s", m_projects.message.c_str());
        }
    }

    void editor_layer::draw_projects_window()
    {
        if (!m_show.projects)
        {
            return;
        }
        load_recent_projects();
        ImGui::SetNextWindowPos(ImVec2{240.0f, 80.0f}, ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(ImVec2{560.0f, 440.0f}, ImGuiCond_FirstUseEver);
        if (!ImGui::Begin("Projects", &m_show.projects))
        {
            ImGui::End();
            return;
        }

        const fs::path current = m_context->project().file;
        ImGui::SeparatorText("Open now");
        if (current.empty())
        {
            ImGui::TextUnformatted("No project");
        }
        else
        {
            ImGui::Text("%s", project_label(current).c_str());
            ImGui::TextDisabled("%s", core::os::path_to_utf8(current).c_str());
            const engine_check check = check_project_engine(find_project_engine(current), editor_engine());
            const bool fine = check.result == engine_compatibility::compatible ||
                              check.result == engine_compatibility::uses_editor_engine;
            if (fine)
            {
                ImGui::TextWrapped("Engine: %s", check.message.c_str());
            }
            else
            {
                ImGui::TextColored(ImVec4{1.0f, 0.7f, 0.2f, 1.0f}, "Engine: %s", check.message.c_str());
            }
            if (const std::string skipped = describe_skipped_modules(m_context->project().skipped_modules);
                !skipped.empty())
            {
                ImGui::TextColored(ImVec4{1.0f, 0.7f, 0.2f, 1.0f}, "Modules:");
                ImGui::SameLine();
                ImGui::TextWrapped("%s", skipped.c_str());
            }
        }

        ImGui::SeparatorText("Recent");
        std::optional<fs::path> chosen;
        std::error_code ignored;
        if (ImGui::BeginChild("##recent", ImVec2{0.0f, 140.0f}, ImGuiChildFlags_Borders))
        {
            for (const fs::path& project : m_projects.recent)
            {
                const bool exists = fs::is_regular_file(project, ignored);
                const std::string path = core::os::path_to_utf8(project);
                ImGui::BeginDisabled(!exists);
                const std::string label = (exists ? project_label(project) : std::string{"(missing)"}) + "  -  " +
                                          core::os::path_to_utf8(project.parent_path()) + "##" + path;
                if (ImGui::Selectable(label.c_str(), project == current, ImGuiSelectableFlags_AllowDoubleClick) &&
                    ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                {
                    chosen = project;
                }
                ImGui::EndDisabled();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                {
                    ImGui::SetTooltip("%s%s", path.c_str(), exists ? "\nDouble-click to open" : "");
                }
            }
        }
        ImGui::EndChild();

        ImGui::SeparatorText("Open");
        ImGui::SetNextItemWidth(-80.0f);
        ImGui::InputTextWithHint("##open",
                                 "a project.json, or the folder holding one",
                                 m_projects.open_path.data(),
                                 m_projects.open_path.size());
        ImGui::SameLine();
        if (ImGui::Button("Open"))
        {
            chosen = core::os::utf8_path(m_projects.open_path.data());
        }

        ImGui::SeparatorText("New");
        ImGui::InputText("Name", m_projects.new_name.data(), m_projects.new_name.size());
        ImGui::InputText("In folder", m_projects.new_parent.data(), m_projects.new_parent.size());
        ImGui::RadioButton("Scripted (Lua)", &m_projects.new_kind, 0);
        ImGui::SameLine();
        ImGui::RadioButton("Native (C++ and Lua)", &m_projects.new_kind, 1);
        const std::string directory = project_directory_name(m_projects.new_name.data());
        if (!directory.empty())
        {
            const fs::path where = core::os::utf8_path(m_projects.new_parent.data()) / directory;
            ImGui::TextDisabled("Made in %s", core::os::path_to_utf8(where).c_str());
        }
        if (m_projects.new_kind == 0)
        {
            ImGui::TextWrapped("Runs on the editor's prebuilt player: no compiler needed.");
        }
        else
        {
            ImGui::TextWrapped("Builds with CMake against the engine the editor was built from, %s (AlphaEngine %s), "
                               "unless an engine is added at alpha/ beside its CMakeLists.txt.",
                               ALPHAEDITOR_ENGINE_SOURCE_DIR,
                               to_string(editor_engine()).c_str());
        }
        ImGui::BeginDisabled(directory.empty());
        if (ImGui::Button("Create and open"))
        {
            chosen = create_project_from_fields();
        }
        ImGui::EndDisabled();

        if (!m_projects.message.empty())
        {
            ImGui::Separator();
            ImGui::TextWrapped("%s", m_projects.message.c_str());
        }
        ImGui::End();

        if (chosen.has_value())
        {
            open_project(*chosen);
        }
    }
} // namespace editor

#endif // ALPHAENGINE_HAS_IMGUI
