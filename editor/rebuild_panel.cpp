// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file rebuild_panel.cpp
 * @brief Rebuilding the open project's game code from the Build window ("Game code"): the project's game module
 *        libraries built through its CMake project in the editor's own configuration, with the editor's toolset and
 *        form of the engine, and put where the application loaded them from (rebuild_plan.hpp); the compiler's output
 *        streams to the console, its diagnostics logged as errors and warnings with their file and line; once the
 *        rebuild succeeds the editor emits @c runtime::reload_module_libraries, and the application reloads them at
 *        the next frame boundary, logging each reload or the reason it was refused (app/module_libraries.hpp).
 */

#ifdef ALPHAENGINE_HAS_IMGUI

#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <imgui.h>

#include <core/event_engine.hpp>
#include <core/log.hpp>
#include <core/os/os.hpp>
#include <editor/editor_layer.hpp>
#include <editor/rebuild_plan.hpp>
#include <editor_build.hpp>
#include <platform/platform.hpp>
#include <runtime/engine.hpp>
#include <runtime/tool.hpp>

namespace editor
{
    namespace
    {
        namespace fs = std::filesystem;

        // The frame the rehearsal rebuilds on, once the game's modules have run a few.
        constexpr int k_rebuild_rehearsal_frame = 30;

        // The words of @p text, split on white space (and on new lines).
        std::vector<std::string> split(const std::string& text)
        {
            std::vector<std::string> words;
            std::istringstream stream{text};
            for (std::string word; stream >> word;)
            {
                words.push_back(std::move(word));
            }
            return words;
        }

        // The configure arguments that build the game's code as the editor was built, one per line of the
        // generated list (a value with spaces, a compiler flag list, stays one argument).
        std::vector<std::string> editor_build_arguments()
        {
            std::vector<std::string> arguments;
            std::istringstream stream{k_editor_build_arguments};
            for (std::string line; std::getline(stream, line);)
            {
                if (!line.empty())
                {
                    arguments.push_back(line);
                }
            }
            return arguments;
        }
    } // namespace

    void editor_layer::start_rebuild()
    {
        if (m_rebuild.runner != nullptr && !m_rebuild.runner->finished())
        {
            return;
        }
        const runtime::project_info& project = m_context->project();
        rebuild_request request;
        request.project = project.file;
        request.module_libraries = project.module_libraries;
        request.configuration = k_editor_configuration;
        request.cmake_project = core::os::utf8_path(m_build.cmake_project.data());
        request.cmake_arguments = editor_build_arguments();
        for (std::string& argument : split(m_build.cmake_arguments.data()))
        {
            request.cmake_arguments.push_back(std::move(argument));
        }
        request.executable_directory = platform::base_path();
        build_tools tools;
        tools.engine_source = core::os::utf8_path(ALPHAEDITOR_ENGINE_SOURCE_DIR);

        std::string error;
        std::optional<build_plan> plan = plan_rebuild(request, tools, error);
        m_rebuild.diagnostics.clear();
        m_rebuild.errors = 0;
        m_rebuild.warnings = 0;
        if (!plan.has_value())
        {
            m_rebuild.runner.reset();
            m_rebuild.status = "Cannot rebuild the game's code: " + error;
            LOG_ERR("editor: %s", m_rebuild.status.c_str());
            return;
        }
        m_rebuild.status = "Rebuilding the game's code (" + std::string{k_editor_configuration} + ")";
        LOG_INF("editor: %s", m_rebuild.status.c_str());
        m_rebuild.runner = std::make_unique<build_runner>(std::move(*plan));
        m_rebuild.reported = false;
    }

    void editor_layer::update_rebuild()
    {
        if (m_rebuild.runner == nullptr)
        {
            return;
        }
        if (!m_rebuild.runner->finished())
        {
            m_rebuild.runner->update();
        }
        std::vector<std::string> lines;
        m_rebuild.runner->take_log(lines);
        for (const std::string& line : lines)
        {
            const std::optional<compiler_diagnostic> diagnostic = parse_diagnostic(line);
            if (!diagnostic.has_value() || diagnostic->severity == diagnostic_severity::note)
            {
                LOG_INF("build: %s", line.c_str());
                continue;
            }
            const std::string where = diagnostic->file + ":" + std::to_string(diagnostic->line) +
                                      (diagnostic->column > 0 ? ":" + std::to_string(diagnostic->column) : "");
            m_rebuild.diagnostics.push_back(where + ": " + diagnostic->message);
            if (diagnostic->severity == diagnostic_severity::error)
            {
                ++m_rebuild.errors;
                LOG_ERR("build: %s: error: %s", where.c_str(), diagnostic->message.c_str());
            }
            else
            {
                ++m_rebuild.warnings;
                LOG_WRN("build: %s: warning: %s", where.c_str(), diagnostic->message.c_str());
            }
        }
        if (m_rebuild.reported || !m_rebuild.runner->finished())
        {
            return;
        }
        m_rebuild.reported = true;
        if (m_rebuild.runner->succeeded())
        {
            m_rebuild.status = "Rebuilt the game's code (" + std::to_string(m_rebuild.warnings) +
                               " warning(s)); reloading its module libraries";
            LOG_INF("editor: %s", m_rebuild.status.c_str());
            // The application reloads them between this frame and the next, and logs each reload or why it was
            // refused.
            m_engine->events->emit<runtime::reload_module_libraries>();
        }
        else
        {
            m_rebuild.status = "The rebuild of the game's code failed (" + std::to_string(m_rebuild.errors) +
                               " error(s)); the game keeps the code it runs";
            LOG_ERR("editor: %s", m_rebuild.status.c_str());
        }
    }

    void editor_layer::draw_rebuild_section()
    {
        if (!ImGui::CollapsingHeader("Game code", ImGuiTreeNodeFlags_DefaultOpen))
        {
            return;
        }
        const std::vector<std::string>& libraries = m_context->project().module_libraries;
        if (libraries.empty())
        {
            ImGui::TextWrapped("The project names no game module library: its game code, if any, is built into "
                               "the executable, and the Build button above builds it.");
            return;
        }
        std::string names;
        for (const std::string& name : libraries)
        {
            names += (names.empty() ? "" : ", ") + name;
        }
        ImGui::TextWrapped("Module libraries: %s. Rebuilt in %s with the editor's toolset (configured once into the "
                           "CMake project's build/editor-%s), then reloaded into the running game.",
                           names.c_str(),
                           k_editor_configuration,
                           k_editor_configuration);
        const bool running = m_rebuild.runner != nullptr && !m_rebuild.runner->finished();
        if (running)
        {
            const build_runner& runner = *m_rebuild.runner;
            const std::size_t step = runner.current_step();
            ImGui::Text(
                "Step %zu of %zu: %s", step + 1, runner.plan().steps.size(), runner.plan().steps[step].title.c_str());
            if (ImGui::Button("Cancel rebuild"))
            {
                m_rebuild.runner->cancel();
            }
        }
        else if (ImGui::Button("Rebuild game code"))
        {
            start_rebuild();
        }
        if (!m_rebuild.status.empty())
        {
            ImGui::TextWrapped("%s", m_rebuild.status.c_str());
        }
        if (!m_rebuild.diagnostics.empty() &&
            ImGui::TreeNode("diagnostics", "Diagnostics (%zu)", m_rebuild.diagnostics.size()))
        {
            for (const std::string& diagnostic : m_rebuild.diagnostics)
            {
                ImGui::TextWrapped("%s", diagnostic.c_str());
            }
            ImGui::TreePop();
        }
    }

    void editor_layer::rehearse_rebuild()
    {
        if (m_rebuild_rehearsal_frame < 0)
        {
            return;
        }
        ++m_rebuild_rehearsal_frame;
        if (m_rebuild_rehearsal_frame != k_rebuild_rehearsal_frame)
        {
            return;
        }
        if (const std::optional<std::string> arguments =
                core::os::environment_variable("ALPHAENGINE_EDITOR_REBUILD_CMAKE_ARGUMENTS"))
        {
            std::snprintf(m_build.cmake_arguments.data(), m_build.cmake_arguments.size(), "%s", arguments->c_str());
        }
        m_show.build = true;
        start_rebuild();
        if (m_rebuild.runner == nullptr)
        {
            return;
        }
        LOG_INF("editor: rebuild rehearsal: rebuilding the game's code");
        m_rebuild.runner->run_to_end();
        update_rebuild();
    }
} // namespace editor

#endif // ALPHAENGINE_HAS_IMGUI
