// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file document.cpp
 * @brief The standalone editor's document: saving the project scenes,
 *        opening and starting scenes, the dirty state, and the prompt to
 *        save unsaved changes before they would be lost.
 */

#ifdef ALPHAENGINE_HAS_IMGUI

#include <editor/editor_layer.hpp>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <imgui.h>

#include <assets/asset_database.hpp>
#include <core/event.hpp>
#include <core/event_engine.hpp>
#include <core/log.hpp>
#include <core/os/os.hpp>
#include <editor/data_layers.hpp>
#include <editor/prefab_edits.hpp>
#include <editor/scene_files.hpp>
#include <runtime/engine.hpp>
#include <runtime/node.hpp>
#include <runtime/scene.hpp>
#include <runtime/scene_manager.hpp>
#include <runtime/scene_serializer.hpp>

namespace editor
{
    namespace
    {
        constexpr const char* k_prompt_popup = "Unsaved changes";
        constexpr const char* k_save_as_popup = "Save scene as";
        constexpr const char* k_make_prefab_popup = "Make prefab";
    } // namespace

    void editor_layer::save_document()
    {
        end_sequence_preview();
        commit_edits(true);
        // The terrains' edited maps are files of their own, which the scenes name.
        const bool terrains_saved = save_terrain_maps();
        // The objects of a world that could not be partitioned with its data layers as edited wait with them.
        std::vector<std::string> problems;
        std::vector<const runtime::scene*> held;
        for (runtime::scene* scene : project_scenes(*m_engine->scenes, m_scene_view.scene))
        {
            std::vector<std::string> found = scene_save_problems(*scene, scene->source_split());
            if (!found.empty())
            {
                held.push_back(scene);
                problems.insert(
                    problems.end(), std::make_move_iterator(found.begin()), std::make_move_iterator(found.end()));
            }
        }
        const save_report report = save_project_scenes(*m_engine->scenes, m_scene_view.scene, held);
        for (const std::filesystem::path& path : report.saved)
        {
            LOG_INF("editor: saved %s", core::os::path_to_utf8(path).c_str());
        }
        std::vector<std::string> found = save_worlds(report.saved, nullptr, held);
        problems.insert(problems.end(), std::make_move_iterator(found.begin()), std::make_move_iterator(found.end()));
        const bool worlds_saved = problems.empty() && layers_saved();
        report_save_problems(std::move(problems));
        if (report.saved.empty() && report.failed == 0 && held.empty())
        {
            LOG_WRN("editor: nothing to save: the project's content is built in code, in the persistent scene");
        }
        if (report.failed == 0 && terrains_saved && worlds_saved)
        {
            document_history().mark_saved();
        }
    }

    std::vector<std::string> editor_layer::scene_save_problems(runtime::scene& scene, bool split) const
    {
        std::vector<std::string> problems;
        for (const auto& [path, layers] : m_world.layers)
        {
            std::string problem =
                objects_scene_of(*layers) == &scene ? scene_save_problem(*layers, scene, split) : std::string{};
            if (!problem.empty())
            {
                LOG_ERR("editor: %s", problem.c_str());
                problems.push_back(std::move(problem));
            }
        }
        return problems;
    }

    std::vector<std::string> editor_layer::save_worlds(const std::vector<std::filesystem::path>& saved,
                                                       const runtime::scene* objects,
                                                       const std::vector<const runtime::scene*>& held)
    {
        if (m_engine->asset_database == nullptr)
        {
            return {};
        }
        const assets::asset_database& database = *m_engine->asset_database;
        std::vector<std::shared_ptr<world_layers>> worlds;
        for (const auto& [path, layers] : m_world.layers)
        {
            const runtime::scene* scene = objects_scene_of(*layers);
            const bool wanted = objects == nullptr || scene == objects;
            if (wanted && (scene == nullptr || std::find(held.begin(), held.end(), scene) == held.end()))
            {
                worlds.push_back(layers);
            }
        }
        layer_save_report report = save_world_layers(database.root(), worlds);
        // A world edited as one whose objects were just saved streams them from its cells: partition it again.
        partition_worlds_of(database, saved, report.partitioned, &report.problems);
        return std::move(report.problems);
    }

    bool editor_layer::layers_saved() const
    {
        return std::none_of(
            m_world.layers.begin(), m_world.layers.end(), [](const auto& world) { return world.second->modified(); });
    }

    void editor_layer::report_save_problems(std::vector<std::string> problems)
    {
        m_world.save_problems = std::move(problems);
        m_show.world = m_show.world || !m_world.save_problems.empty();
    }

    void editor_layer::convert_active_scene(runtime::scene_layout layout)
    {
        end_sequence_preview();
        commit_edits(true);
        runtime::scene_manager& scenes = *m_engine->scenes;
        runtime::scene& active = scenes.active_scene();
        const char* form = layout == runtime::scene_layout::split ? "one file per object" : "one file";
        if (std::vector<std::string> problems = scene_save_problems(active, layout == runtime::scene_layout::split);
            !problems.empty())
        {
            report_save_problems(std::move(problems));
            return;
        }
        const std::optional<std::filesystem::path> path = convert_scene(scenes, active, layout);
        if (!path.has_value())
        {
            LOG_WRN("editor: could not save the active scene as %s", form);
            return;
        }
        LOG_INF("editor: saved %s as %s", core::os::path_to_utf8(*path).c_str(), form);
        // The file holds the scene as it stands, as Save leaves it.
        report_save_problems(save_worlds({}, &active));
        if (m_world.save_problems.empty() && layers_saved() && project_scenes(scenes, m_scene_view.scene).size() == 1)
        {
            m_edits.history.mark_saved();
        }
    }

    void editor_layer::request(document_state::pending_action action, std::string path)
    {
        if (playing())
        {
            if (action != document_state::pending_action::quit)
            {
                LOG_WRN("editor: stop playing before opening or starting a scene");
                return;
            }
            stop_play();
        }
        commit_edits(true);
        if (!m_edits.history.is_dirty())
        {
            perform(action, path);
            return;
        }
        m_document.pending = action;
        m_document.pending_path = std::move(path);
        m_document.show_prompt = true;
    }

    void editor_layer::perform(document_state::pending_action action, const std::string& path)
    {
        using pending_action = document_state::pending_action;
        runtime::scene_manager& scenes = *m_engine->scenes;
        if (action != pending_action::none)
        {
            cancel_lighting_bake("the scenes it bakes are closing");
        }
        switch (action)
        {
        case pending_action::quit:
            m_document.quit_confirmed = true;
            m_engine->events->emit<core::quit_requested>();
            return;
        case pending_action::open_scene:
            m_selection.reset();
            if (open_scene(scenes, core::os::utf8_path(path), m_scene_view.scene) == nullptr)
            {
                return;
            }
            break;
        case pending_action::new_scene:
            m_selection.reset();
            new_scene(scenes, "untitled", m_scene_view.scene);
            break;
        case pending_action::open_project:
            if (relaunch_on(core::os::utf8_path(path)))
            {
                m_document.quit_confirmed = true;
                m_engine->events->emit<core::quit_requested>();
            }
            return;
        case pending_action::none:
            return;
        }
        // The history named nodes of the scenes just unloaded, and edited the data layers of the worlds they are of.
        m_hidden_nodes = hidden_nodes{};
        m_hlod.preview.turn_off();
        m_world.layers.clear();
        m_world.layers_message.clear();
        m_world.save_problems.clear();
        const runtime::node_handle trash = m_edits.trash;
        m_edits = edit_state{};
        m_edits.trash = trash;
        m_edits.history.mark_saved();
    }

    bool editor_layer::allow_quit()
    {
        if (m_document.quit_confirmed || !m_live)
        {
            return true;
        }
        stop_play();
        commit_edits(true);
        if (!m_edits.history.is_dirty())
        {
            return true;
        }
        m_document.pending = document_state::pending_action::quit;
        m_document.show_prompt = true;
        return false;
    }

    void editor_layer::draw_file_menu_items()
    {
        using pending_action = document_state::pending_action;
        const bool editing = !playing();
        ImGui::MenuItem("Projects...", nullptr, &m_show.projects);
        ImGui::MenuItem("Project settings...", nullptr, &m_show.project_settings);
        ImGui::Separator();
        if (ImGui::MenuItem("New scene", nullptr, false, editing))
        {
            request(pending_action::new_scene);
        }
        ImGui::MenuItem("Open scene...", nullptr, &m_show.assets);
        if (ImGui::IsItemHovered())
        {
            ImGui::SetTooltip("Open a .scene.json from the Assets panel (double-click it)");
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Save", "Ctrl+S", false, editing))
        {
            save_document();
        }
        runtime::scene& active = m_engine->scenes->active_scene();
        const bool can_save_as = editing && &active != &m_engine->scenes->persistent_scene();
        if (ImGui::MenuItem("Save active scene as...", nullptr, false, can_save_as))
        {
            const std::string current =
                core::os::path_to_utf8(runtime::default_scene_path(active, m_engine->scenes->name_of(active).view()));
            std::snprintf(m_document.save_as_path.data(), m_document.save_as_path.size(), "%s", current.c_str());
            m_document.show_save_as = true;
        }
        // The active scene's form: one file, or one file per object, which
        // the scene's saves keep writing.
        const bool split = active.source_split();
        if (ImGui::MenuItem(
                split ? "Join scene into one file" : "Split scene into object files", nullptr, false, can_save_as))
        {
            convert_active_scene(split ? runtime::scene_layout::whole : runtime::scene_layout::split);
        }
        if (ImGui::IsItemHovered())
        {
            ImGui::SetTooltip("%s",
                              split ? "Save the active scene as one file holding every node"
                                    : "Save the active scene as a scene file and one file per top-level node, "
                                      "so an edit to one object touches only that object's file");
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Quit"))
        {
            request(pending_action::quit);
        }
    }

    void editor_layer::draw_document_popups()
    {
        if (m_document.show_prompt)
        {
            ImGui::OpenPopup(k_prompt_popup);
            m_document.show_prompt = false;
        }
        if (m_document.show_save_as)
        {
            ImGui::OpenPopup(k_save_as_popup);
            m_document.show_save_as = false;
        }
        if (m_document.show_make_prefab)
        {
            ImGui::OpenPopup(k_make_prefab_popup);
            m_document.show_make_prefab = false;
        }

        if (ImGui::BeginPopupModal(k_make_prefab_popup, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
        {
            ImGui::TextUnformatted("The prefab file, under the content root or absolute:");
            ImGui::InputText("##prefab", m_document.prefab_path.data(), m_document.prefab_path.size());
            runtime::node* node = m_document.prefab_node.get();
            runtime::node* trash = m_edits.trash.get();
            ImGui::BeginDisabled(node == nullptr || trash == nullptr);
            if (ImGui::Button("Make prefab") && node != nullptr && trash != nullptr)
            {
                commit_edits(true);
                std::string error;
                runtime::node* instance = nullptr;
                std::unique_ptr<command> made =
                    make_prefab(*node, core::os::utf8_path(m_document.prefab_path.data()), *trash, instance, error);
                if (made != nullptr)
                {
                    LOG_INF("editor: made the prefab %s", m_document.prefab_path.data());
                    m_edits.history.record(std::move(made));
                    m_selection = instance->handle();
                    // The new file gets its meta and GUID, so a scene names it by GUID.
                    if (m_engine->asset_database != nullptr)
                    {
                        m_engine->asset_database->scan();
                    }
                }
                else
                {
                    LOG_WRN("editor: cannot make the prefab: %s", error.c_str());
                }
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::Button("Cancel"))
            {
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }

        if (ImGui::BeginPopupModal(k_prompt_popup, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
        {
            ImGui::TextUnformatted("The scenes have unsaved changes. Save them first?");
            const document_state::pending_action action = m_document.pending;
            const std::string path = m_document.pending_path;
            bool close = false;
            if (ImGui::Button("Save"))
            {
                save_document();
                close = !m_edits.history.is_dirty();
                if (close)
                {
                    perform(action, path);
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("Don't save"))
            {
                close = true;
                perform(action, path);
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel"))
            {
                close = true;
            }
            if (close)
            {
                m_document.pending = document_state::pending_action::none;
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }

        if (ImGui::BeginPopupModal(k_save_as_popup, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
        {
            ImGui::TextUnformatted("A path under the content root, or an absolute path:");
            ImGui::InputText("##path", m_document.save_as_path.data(), m_document.save_as_path.size());
            if (ImGui::Button("Save"))
            {
                end_sequence_preview();
                commit_edits(true);
                runtime::scene& active = m_engine->scenes->active_scene();
                const std::filesystem::path path = core::os::utf8_path(m_document.save_as_path.data());
                // Saved elsewhere, the scene leaves the world the file it has, whose objects are as they were.
                const bool in_place =
                    path == runtime::default_scene_path(active, m_engine->scenes->name_of(active).view());
                std::vector<std::string> problems =
                    in_place ? scene_save_problems(active, active.source_split()) : std::vector<std::string>{};
                if (!problems.empty())
                {
                    report_save_problems(std::move(problems));
                }
                else if (save_scene_as(active, path))
                {
                    LOG_INF("editor: saved %s", m_document.save_as_path.data());
                    report_save_problems(save_worlds({path}, &active));
                    if (m_world.save_problems.empty() && layers_saved() &&
                        project_scenes(*m_engine->scenes, m_scene_view.scene).size() == 1)
                    {
                        m_edits.history.mark_saved();
                    }
                }
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel"))
            {
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
    }
} // namespace editor

#endif // ALPHAENGINE_HAS_IMGUI
