// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file build_panel.cpp
 * @brief The Build window: builds the opened project into a folder that runs on its own, and zips it (see
 *        editor/build_plan.hpp for how each kind of game is built), with the tools' output as it comes, without
 *        holding up the frame loop.
 */

#ifdef ALPHAENGINE_HAS_IMGUI

#define LOG_CATEGORY "editor"

#include <editor/editor_layer.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <filesystem>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

#include <imgui.h>

#include <core/log.hpp>
#include <core/os/os.hpp>
#include <platform/platform.hpp>
#include <runtime/engine.hpp>
#include <runtime/engine_settings.hpp>

namespace editor
{
    namespace
    {
        namespace fs = std::filesystem;

        constexpr std::array<const char*, 3> k_configurations{"Debug", "Development", "Release"};

        // The build rehearsal's frame: late enough that the editor is up.
        constexpr int k_build_rehearsal_frame = 5;

        // The window's log keeps this many lines, dropping the oldest.
        constexpr std::size_t k_log_lines = 5000;

#ifdef _WIN32
        constexpr const char* k_cook_executable = "alpha_cook.exe";
#else
        constexpr const char* k_cook_executable = "alpha_cook";
#endif

        template<std::size_t Size>
        void assign(std::array<char, Size>& buffer, const std::string& text)
        {
            const std::size_t count = std::min(text.size(), Size - 1);
            std::copy_n(text.begin(), count, buffer.begin());
            buffer[count] = '\0';
        }

        // The words of @p text, split at spaces.
        std::vector<std::string> split_words(const std::string& text)
        {
            std::vector<std::string> words;
            std::istringstream stream{text};
            for (std::string word; stream >> word;)
            {
                words.push_back(word);
            }
            return words;
        }

        // The tools beside the editor: the cook its build copies there, the prebuilt player in player/, and the
        // engine content the opened project reads.
        build_tools editor_tools(const runtime::engine& engine)
        {
            build_tools tools;
            const fs::path base = platform::base_path();
            tools.cook = base / k_cook_executable;
            tools.player = base / "player";
            tools.engine_content = core::os::utf8_path(engine.settings->content.engine_root);
            tools.engine_source = core::os::utf8_path(ALPHAEDITOR_ENGINE_SOURCE_DIR);
            return tools;
        }

        // Fills the window's fields, once, from the project the editor opened: its output folder is
        // Builds/<project directory's name> under the working directory.
        void initialise(build_window_state& state, const fs::path& project)
        {
            if (state.initialised)
            {
                return;
            }
            state.initialised = true;
            assign(state.project, core::os::path_to_utf8(project));
            std::error_code ignored;
            const fs::path project_directory = fs::is_directory(project, ignored) ? project : project.parent_path();
            const std::string name = project_directory.filename().empty()
                                         ? std::string{"Game"}
                                         : core::os::path_to_utf8(project_directory.filename());
            assign(state.output, core::os::path_to_utf8(fs::current_path(ignored) / "Builds" / name));
        }
    } // namespace

    void editor_layer::start_build()
    {
        if (m_build.runner != nullptr && !m_build.runner->finished())
        {
            return;
        }
        build_request request;
        request.project = core::os::utf8_path(m_build.project.data());
        request.output = core::os::utf8_path(m_build.output.data());
        request.configuration = k_configurations[static_cast<std::size_t>(m_build.configuration)];
        request.archive = m_build.archive;
        request.zip = m_build.zip;
        request.cmake_project = core::os::utf8_path(m_build.cmake_project.data());
        request.cmake_arguments = split_words(m_build.cmake_arguments.data());

        m_build.log.clear();
        std::string error;
        std::optional<build_plan> plan = plan_build(request, editor_tools(*m_engine), error);
        if (!plan.has_value())
        {
            m_build.runner.reset();
            m_build.status = "Cannot build: " + error;
            LOG_WRN("editor: cannot build %s: %s", m_build.project.data(), error.c_str());
            return;
        }
        m_build.status = std::string{"Building "} + plan->name +
                         (plan->kind == game_kind::scripted ? " (scripted, on the prebuilt player)"
                                                            : " (native, through its CMake project)");
        LOG_INF("editor: building %s into %s", plan->name.c_str(), m_build.output.data());
        m_build.runner = std::make_unique<build_runner>(std::move(*plan));
    }

    void editor_layer::update_build()
    {
        if (m_build.runner == nullptr)
        {
            return;
        }
        const bool was_finished = m_build.runner->finished();
        if (!was_finished)
        {
            m_build.runner->update();
        }
        m_build.runner->take_log(m_build.log);
        if (m_build.log.size() > k_log_lines)
        {
            m_build.log.erase(m_build.log.begin(),
                              m_build.log.begin() + static_cast<std::ptrdiff_t>(m_build.log.size() - k_log_lines));
        }
        if (!was_finished && m_build.runner->finished())
        {
            const build_plan& plan = m_build.runner->plan();
            if (m_build.runner->succeeded())
            {
                m_build.status = "Built " + plan.name + " into " + m_build.output.data();
                LOG_INF("editor: %s", m_build.status.c_str());
            }
            else
            {
                m_build.status = "The build of " + plan.name + " failed";
                LOG_WRN("editor: %s", m_build.status.c_str());
            }
        }
    }

    void editor_layer::draw_build_window()
    {
        initialise(m_build, m_context->project().file);

        // The build and the rebuild move on whether the window is shown or not.
        update_build();
        update_rebuild();
        if (!m_show.build)
        {
            return;
        }

        ImGui::SetNextWindowSize(ImVec2{560.0f, 480.0f}, ImGuiCond_FirstUseEver);
        if (!ImGui::Begin("Build", &m_show.build))
        {
            ImGui::End();
            return;
        }

        const bool running = m_build.runner != nullptr && !m_build.runner->finished();
        ImGui::BeginDisabled(running);
        ImGui::InputText("Project", m_build.project.data(), m_build.project.size());
        ImGui::SetItemTooltip("The project.json, or the directory holding it");
        ImGui::InputText("Output folder", m_build.output.data(), m_build.output.size());
        ImGui::SetItemTooltip("Cleared, then filled with the game; the zip goes beside it");
        ImGui::Checkbox("Pack the content into one archive", &m_build.archive);
        ImGui::SetItemTooltip("A scripted game's content as content.apak (a native game's package decides its own)");
        ImGui::Checkbox("Zip the folder", &m_build.zip);
        if (ImGui::CollapsingHeader("Native game"))
        {
            ImGui::Combo("Configuration",
                         &m_build.configuration,
                         k_configurations.data(),
                         static_cast<int>(k_configurations.size()));
            ImGui::InputText("CMake project", m_build.cmake_project.data(), m_build.cmake_project.size());
            ImGui::SetItemTooltip("Empty: the first directory above the project whose CMakeLists.txt declares a "
                                  "project()");
            ImGui::InputText("CMake arguments", m_build.cmake_arguments.data(), m_build.cmake_arguments.size());
            ImGui::SetItemTooltip("Added to the configure, separated by spaces (-G Ninja, -DNAME=value)");
        }
        ImGui::EndDisabled();

        if (running)
        {
            const build_runner& runner = *m_build.runner;
            const std::size_t step = runner.current_step();
            const std::size_t count = runner.plan().steps.size();
            ImGui::Text("Step %zu of %zu: %s", step + 1, count, runner.plan().steps[step].title.c_str());
            if (ImGui::Button("Cancel"))
            {
                m_build.runner->cancel();
            }
        }
        else if (ImGui::Button("Build"))
        {
            start_build();
        }
        if (!m_build.status.empty())
        {
            ImGui::TextWrapped("%s", m_build.status.c_str());
        }
        draw_rebuild_section();

        ImGui::Separator();
        if (ImGui::BeginChild(
                "build_log", ImVec2{0.0f, 0.0f}, ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar))
        {
            ImGuiListClipper clipper;
            clipper.Begin(static_cast<int>(m_build.log.size()));
            while (clipper.Step())
            {
                for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
                {
                    ImGui::TextUnformatted(m_build.log[static_cast<std::size_t>(i)].c_str());
                }
            }
            if (running && ImGui::GetScrollY() >= ImGui::GetScrollMaxY())
            {
                ImGui::SetScrollHereY(1.0f);
            }
        }
        ImGui::EndChild();
        ImGui::End();
    }

    void editor_layer::rehearse_build()
    {
        if (m_build_rehearsal_frame < 0)
        {
            return;
        }
        ++m_build_rehearsal_frame;
        if (m_build_rehearsal_frame != k_build_rehearsal_frame)
        {
            return;
        }
        initialise(m_build, m_context->project().file);
        const std::optional<std::string> output = core::os::environment_variable("ALPHAENGINE_EDITOR_BUILD_REHEARSAL");
        assign(m_build.output, output.value_or(""));
        if (const std::optional<std::string> arguments =
                core::os::environment_variable("ALPHAENGINE_EDITOR_BUILD_CMAKE_ARGUMENTS"))
        {
            assign(m_build.cmake_arguments, *arguments);
        }
        m_build.archive = core::os::environment_variable("ALPHAENGINE_EDITOR_BUILD_ARCHIVE").has_value();
        m_show.build = true;
        start_build();
        if (m_build.runner == nullptr)
        {
            LOG_ERR("editor: build rehearsal: %s", m_build.status.c_str());
            return;
        }
        LOG_INF("editor: build rehearsal: building into %s", m_build.output.data());
        const bool built = m_build.runner->run_to_end();
        std::vector<std::string> lines;
        m_build.runner->take_log(lines);
        for (const std::string& line : lines)
        {
            LOG_INF("build: %s", line.c_str());
        }
        m_build.log = std::move(lines);
        if (built)
        {
            m_build.status = "Built " + m_build.runner->plan().name + " into " + m_build.output.data();
            LOG_INF("editor: build rehearsal: built %s", m_build.runner->plan().name.c_str());
        }
        else
        {
            m_build.status = "The build of " + m_build.runner->plan().name + " failed";
            LOG_ERR("editor: build rehearsal: the build of %s failed", m_build.runner->plan().name.c_str());
        }
    }
} // namespace editor

#endif // ALPHAENGINE_HAS_IMGUI
