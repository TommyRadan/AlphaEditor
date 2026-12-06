// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file lighting_panel.cpp
 * @brief The Lighting panel: bakes a scene's lightmaps and irradiance
 *        volumes from the editor, a step each frame with its progress and a
 *        Cancel, lists the scene's volumes and draws their boxes and probes,
 *        and the lighting rehearsal for the headless runs.
 *
 * The bake is the engine's job (@c runtime::lighting_bake_job): it traces
 * for a share of each frame, so the editor keeps drawing, and as it ends it
 * writes the lightmaps and volumes under the content root, writes their
 * references into the scene's file and assigns them to the scene's
 * components, so the viewport shows the new lighting with the scene as it
 * stands. A cancelled or failed bake writes nothing. The bake needs the
 * scene's file to match the scene, so it waits for the scenes to be saved,
 * and it is cancelled before anything could unload the scene it bakes.
 */

#ifdef ALPHAENGINE_HAS_IMGUI

#include <editor/editor_layer.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#include <imgui.h>

#include <assets/asset_database.hpp>
#include <core/log.hpp>
#include <core/os/os.hpp>
#include <editor/scene_files.hpp>
#include <rendering_engine/debug_draw/debug_draw.hpp>
#include <rendering_engine/render_world.hpp>
#include <rendering_engine/renderer.hpp>
#include <rendering_engine/resources/asset_cache.hpp>
#include <runtime/components/irradiance_volume_component.hpp>
#include <runtime/components/mesh_component.hpp>
#include <runtime/engine.hpp>
#include <runtime/node.hpp>
#include <runtime/scene.hpp>
#include <runtime/scene_manager.hpp>

namespace editor
{
    namespace
    {
        // The share of a frame the bake traces for, so the editor stays responsive while it runs.
        constexpr std::chrono::milliseconds frame_budget{12};

        // The most probes drawn for one volume; a denser grid shows its first ones.
        constexpr std::size_t max_drawn_probes = 4096;

        const core::math::vec3 volume_color{0.3f, 0.8f, 1.0f};
        const core::math::vec3 baked_probe_color{1.0f, 0.85f, 0.3f};
        const core::math::vec3 unbaked_probe_color{0.6f, 0.6f, 0.6f};

        // The file under the content root @p scene was loaded from, as the panel names it.
        std::string scene_file_of(const runtime::scene& scene)
        {
            return core::os::path_to_utf8(scene.source_path().lexically_normal());
        }

        // The files directly in @p directory, as their paths; none when it does not exist.
        std::vector<std::string> files_in(const std::filesystem::path& directory)
        {
            std::vector<std::string> files;
            std::error_code error;
            for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator{directory, error})
            {
                files.push_back(core::os::path_to_utf8(entry.path()));
            }
            std::sort(files.begin(), files.end());
            return files;
        }

        // @p path's text, or empty when it cannot be read.
        std::string read_text(const std::filesystem::path& path)
        {
            std::string text;
            (void)core::os::read_text_file(path, text);
            return text;
        }

        // The lighting rehearsal's stages.
        enum rehearsal_stage : int
        {
            rehearsal_start_cancelled,
            rehearsal_cancel,
            rehearsal_start_full,
            rehearsal_wait,
            rehearsal_start_destroyed,
            rehearsal_destroy,
            rehearsal_wait_destroyed,
            rehearsal_done,
        };
    } // namespace

    runtime::scene* editor_layer::lighting_bake_scene()
    {
        runtime::scene_manager& scenes = *m_engine->scenes;
        const std::vector<runtime::scene*> candidates = project_scenes(scenes, m_scene_view.scene);
        for (runtime::scene* scene : candidates)
        {
            if (scene->source_path().empty())
            {
                continue;
            }
            if (m_lighting.scene_file.empty() ? scene == &scenes.active_scene()
                                              : scene_file_of(*scene) == m_lighting.scene_file)
            {
                return scene;
            }
        }
        return nullptr;
    }

    bool editor_layer::start_lighting_bake()
    {
        const auto refuse = [this](const char* reason)
        {
            m_lighting.status = reason;
            m_lighting.failed = true;
            LOG_WRN("editor: the lighting bake cannot start: %s", reason);
            return false;
        };
        if (m_lighting.job != nullptr)
        {
            return refuse("a bake is running");
        }
        if (playing())
        {
            return refuse("stop playing first");
        }
        commit_edits(true);
        if (m_edits.history.is_dirty())
        {
            return refuse("save the scenes first: the bake writes its lightmaps into the scene's file");
        }
        runtime::scene* scene = lighting_bake_scene();
        if (scene == nullptr || m_engine->asset_database == nullptr)
        {
            return refuse("the scene has no file under the content root to write the bake into");
        }
        // Every asset the scene loads asynchronously is resident first, so
        // the bake sees the scene as it is drawn.
        while (m_engine->assets->pending_count() > 0)
        {
            m_engine->assets->wait_pending();
            m_engine->assets->pump();
        }

        const runtime::lighting_bake_options options =
            make_lighting_bake_options(m_lighting.settings, m_engine->asset_database->root(), scene->source_path());
        std::string error;
        m_lighting.job = runtime::lighting_bake_job::start(*scene, options, error);
        if (m_lighting.job == nullptr)
        {
            m_lighting.status = error;
            m_lighting.failed = true;
            LOG_ERR(
                "editor: the lighting bake of %s could not start: %s", scene_file_of(*scene).c_str(), error.c_str());
            return false;
        }
        m_lighting.baking_file = scene_file_of(*scene);
        m_lighting.started = std::chrono::steady_clock::now();
        m_lighting.status.clear();
        m_lighting.failed = false;
        LOG_INF("editor: baking the lighting of %s (%u x %u lightmaps, %u samples, %u bounces, seed %u)",
                m_lighting.baking_file.c_str(),
                m_lighting.settings.resolution,
                m_lighting.settings.resolution,
                m_lighting.settings.samples,
                m_lighting.settings.bounces,
                m_lighting.settings.seed);
        return true;
    }

    void editor_layer::step_lighting_bake()
    {
        if (m_lighting.job == nullptr)
        {
            return;
        }
        const runtime::lighting_bake_job::status state = m_lighting.job->step(frame_budget);
        if (state == runtime::lighting_bake_job::status::running)
        {
            return;
        }
        const double seconds =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - m_lighting.started).count();
        if (state == runtime::lighting_bake_job::status::finished && m_lighting.job->result().has_value())
        {
            const runtime::lighting_bake_result& result = *m_lighting.job->result();
            char text[256];
            std::snprintf(text,
                          sizeof(text),
                          "Baked %zu meshes (%zu texels) into %zu lightmaps and %zu volumes (%zu probes) in %.1f s",
                          result.meshes,
                          result.texels,
                          result.lightmaps.size(),
                          result.volumes.size(),
                          result.probes,
                          seconds);
            m_lighting.status = text;
            m_lighting.failed = false;
            LOG_INF("editor: %s, written into %s", text, m_lighting.baking_file.c_str());
        }
        else
        {
            m_lighting.status = m_lighting.job->error();
            m_lighting.failed = true;
            LOG_WRN("editor: the lighting bake of %s ended without writing anything: %s",
                    m_lighting.baking_file.c_str(),
                    m_lighting.status.c_str());
        }
        m_lighting.job.reset();
    }

    void editor_layer::cancel_lighting_bake(const char* reason)
    {
        if (m_lighting.job == nullptr)
        {
            return;
        }
        // The job fails at once, writing nothing and letting go of its GPU
        // resources; it is dropped, so the scene it holds may go.
        m_lighting.job->cancel();
        m_lighting.job.reset();
        m_lighting.status = std::string{"Cancelled: "} + reason;
        m_lighting.failed = true;
        LOG_INF("editor: the lighting bake of %s was cancelled (%s); nothing was written",
                m_lighting.baking_file.c_str(),
                reason);
    }

    void editor_layer::shutdown_lighting()
    {
        cancel_lighting_bake("the editor shuts down");
        if (m_lighting.rehearsal_frame >= 0 && m_lighting.rehearsal_stage != rehearsal_done)
        {
            LOG_ERR("editor: the run ended before the lighting rehearsal finished its bake");
        }
    }

    void editor_layer::draw_lighting_window()
    {
        if (!m_show.lighting)
        {
            return;
        }
        ImGui::SetNextWindowSize(ImVec2(360.0f, 420.0f), ImGuiCond_FirstUseEver);
        if (!ImGui::Begin("Lighting", &m_show.lighting))
        {
            ImGui::End();
            return;
        }
        const bool baking = m_lighting.job != nullptr;
        lighting_bake_settings& settings = m_lighting.settings;

        ImGui::SeparatorText("Bake");
        ImGui::BeginDisabled(baking);
        const runtime::scene* target = lighting_bake_scene();
        const std::string shown = target != nullptr ? scene_file_of(*target) : std::string{"(no scene file)"};
        if (ImGui::BeginCombo("Scene", shown.c_str()))
        {
            if (ImGui::Selectable("The active scene", m_lighting.scene_file.empty()))
            {
                m_lighting.scene_file.clear();
            }
            for (runtime::scene* scene : project_scenes(*m_engine->scenes, m_scene_view.scene))
            {
                if (scene->source_path().empty())
                {
                    continue;
                }
                const std::string file = scene_file_of(*scene);
                if (ImGui::Selectable(file.c_str(), m_lighting.scene_file == file))
                {
                    m_lighting.scene_file = file;
                }
            }
            ImGui::EndCombo();
        }
        const std::string resolution = std::to_string(settings.resolution);
        if (ImGui::BeginCombo("Resolution", resolution.c_str()))
        {
            for (const uint32_t side : lighting_bake_resolutions())
            {
                const std::string label = std::to_string(side);
                if (ImGui::Selectable(label.c_str(), side == settings.resolution))
                {
                    settings.resolution = side;
                }
            }
            ImGui::EndCombo();
        }
        ImGui::DragFloat("Texels per unit", &settings.texels_per_unit, 0.25f, 0.25f, 256.0f, "%.2f");
        int samples = static_cast<int>(settings.samples);
        if (ImGui::DragInt("Samples", &samples, 1.0f, 1, 4096))
        {
            settings.samples = static_cast<uint32_t>(std::max(samples, 1));
        }
        int bounces = static_cast<int>(settings.bounces);
        if (ImGui::DragInt("Bounces", &bounces, 0.1f, 0, 8))
        {
            settings.bounces = static_cast<uint32_t>(std::max(bounces, 0));
        }
        int seed = static_cast<int>(settings.seed);
        if (ImGui::InputInt("Seed", &seed))
        {
            settings.seed = static_cast<uint32_t>(std::max(seed, 0));
        }
        std::array<char, 128> directory{};
        settings.directory.copy(directory.data(), directory.size() - 1);
        if (ImGui::InputText("Directory", directory.data(), directory.size()))
        {
            settings.directory = directory.data();
        }
        ImGui::EndDisabled();

        if (baking)
        {
            const double seconds =
                std::chrono::duration<double>(std::chrono::steady_clock::now() - m_lighting.started).count();
            char overlay[64];
            std::snprintf(overlay, sizeof(overlay), "%.0f%% (%.1f s)", m_lighting.job->fraction() * 100.0f, seconds);
            ImGui::ProgressBar(m_lighting.job->fraction(), ImVec2(-1.0f, 0.0f), overlay);
            if (ImGui::Button("Cancel"))
            {
                cancel_lighting_bake("cancelled from the Lighting panel");
            }
        }
        else
        {
            ImGui::BeginDisabled(target == nullptr || playing());
            if (ImGui::Button("Bake lighting"))
            {
                (void)start_lighting_bake();
            }
            ImGui::EndDisabled();
            if (playing())
            {
                ImGui::SameLine();
                ImGui::TextDisabled("Stop playing to bake");
            }
        }
        if (!m_lighting.status.empty())
        {
            const ImVec4 color = m_lighting.failed ? ImVec4(1.0f, 0.55f, 0.4f, 1.0f) : ImVec4(0.6f, 0.9f, 0.6f, 1.0f);
            ImGui::PushStyleColor(ImGuiCol_Text, color);
            ImGui::TextWrapped("%s", m_lighting.status.c_str());
            ImGui::PopStyleColor();
        }

        ImGui::SeparatorText("Irradiance volumes");
        ImGui::Checkbox("Show volumes", &m_lighting.show_volumes);
        ImGui::SameLine();
        ImGui::Checkbox("Every volume's probes", &m_lighting.all_probes);
        if (runtime::scene* scene = target != nullptr ? lighting_bake_scene() : nullptr; scene != nullptr)
        {
            int listed = 0;
            scene->each<runtime::irradiance_volume_component>(
                [this, &listed](runtime::node& owner, const runtime::irradiance_volume_component& volume)
                {
                    const std::array<uint32_t, 3> counts = volume.probe_counts();
                    char label[192];
                    std::snprintf(label,
                                  sizeof(label),
                                  "%s: %u x %u x %u probes%s##volume%d",
                                  owner.name().empty() ? "(unnamed)" : owner.name().c_str(),
                                  counts[0],
                                  counts[1],
                                  counts[2],
                                  volume.baked() != nullptr ? ", baked" : ", not baked",
                                  listed++);
                    if (ImGui::Selectable(label, m_selection.get() == &owner))
                    {
                        m_selection = owner.handle();
                        m_gizmo.operation = ImGuizmo::BOUNDS;
                    }
                });
            if (listed == 0)
            {
                ImGui::TextDisabled("No irradiance volume in the scene");
            }
            else
            {
                ImGui::TextDisabled("Select one and size its box with the gizmo (B)");
            }
        }
        ImGui::End();
    }

    void editor_layer::draw_irradiance_volumes()
    {
        if (!m_lighting.show_volumes || m_mode != editor_mode::standalone)
        {
            return;
        }
        rendering_engine::render_world& world = m_engine->renderer->world();
        const runtime::node* selected = m_selection.get();
        runtime::scene_manager& scenes = *m_engine->scenes;
        for (std::size_t i = 0; i < scenes.scene_count(); ++i)
        {
            runtime::scene& scene = scenes.scene_at(i);
            if (&scene == m_scene_view.scene || !scenes.is_enabled(scene))
            {
                continue;
            }
            scene.each<runtime::irradiance_volume_component>(
                [&](runtime::node& owner, const runtime::irradiance_volume_component& volume)
                {
                    if (!owner.is_effective_active())
                    {
                        return;
                    }
                    const core::math::mat4 node_world = owner.world_matrix();
                    const core::math::aabb unit{core::math::vec3{-0.5f, -0.5f, -0.5f},
                                                core::math::vec3{0.5f, 0.5f, 0.5f}};
                    rendering_engine::debug_draw::box(
                        world, unit, volume_box_matrix(node_world, volume.size()), volume_color);
                    if (!m_lighting.all_probes && &owner != selected)
                    {
                        return;
                    }
                    // A baked volume shows the probes it was baked with, which
                    // keep their own box until it is baked again; an unbaked one
                    // the probes the next bake places.
                    const bool baked = volume.baked() != nullptr;
                    const std::array<uint32_t, 3> counts =
                        baked ? volume.baked()->volume.counts : volume.probe_counts();
                    const core::math::vec3 size = baked ? volume.baked()->volume.size : volume.size();
                    const std::vector<core::math::vec3> probes = volume_probe_positions(node_world, counts, size);
                    const float radius = 0.08f * std::min(volume.spacing(), 1.0f);
                    const std::size_t drawn = std::min(probes.size(), max_drawn_probes);
                    for (std::size_t probe = 0; probe < drawn; ++probe)
                    {
                        rendering_engine::debug_draw::sphere(
                            world, probes[probe], radius, baked ? baked_probe_color : unbaked_probe_color);
                    }
                });
        }
    }

    void editor_layer::rehearse_lighting()
    {
        if (m_lighting.rehearsal_frame < 0 || m_lighting.rehearsal_stage == rehearsal_done)
        {
            return;
        }
        ++m_lighting.rehearsal_frame;
        runtime::scene* scene = lighting_bake_scene();
        if (scene == nullptr || m_engine->asset_database == nullptr)
        {
            LOG_ERR("editor: the lighting rehearsal has no scene with a file to bake");
            m_lighting.rehearsal_stage = rehearsal_done;
            return;
        }
        const std::filesystem::path root = m_engine->asset_database->root();
        const std::filesystem::path scene_file = root / scene->source_path();
        const std::filesystem::path output = root / core::os::utf8_path(m_lighting.settings.directory);
        switch (m_lighting.rehearsal_stage)
        {
        case rehearsal_start_cancelled:
            // Once the scene has settled: its file and the output directory
            // as they stand, then a bake to cancel partway.
            if (m_lighting.rehearsal_frame < 30)
            {
                return;
            }
            m_lighting.rehearsal_scene_text = read_text(scene_file);
            m_lighting.rehearsal_output = files_in(output);
            m_lighting.rehearsal_stage = start_lighting_bake() ? rehearsal_cancel : rehearsal_done;
            return;
        case rehearsal_cancel:
            if (m_lighting.job == nullptr)
            {
                LOG_ERR("editor: the lighting rehearsal's first bake ended before it could be cancelled");
                m_lighting.rehearsal_stage = rehearsal_done;
                return;
            }
            if (m_lighting.job->fraction() <= 0.0f)
            {
                return;
            }
            {
                const float fraction = m_lighting.job->fraction();
                cancel_lighting_bake("the lighting rehearsal cancels it partway");
                const bool scene_kept = read_text(scene_file) == m_lighting.rehearsal_scene_text;
                const bool output_kept = files_in(output) == m_lighting.rehearsal_output;
                if (!scene_kept || !output_kept)
                {
                    LOG_ERR("editor: the lighting rehearsal's cancelled bake changed %s",
                            !scene_kept ? "the scene file" : "the lightmap directory");
                    m_lighting.rehearsal_stage = rehearsal_done;
                    return;
                }
                LOG_INF("editor: lighting rehearsal: cancelled the bake at %.0f%%; the scene file and the lightmap "
                        "directory are as they were",
                        fraction * 100.0f);
            }
            m_lighting.rehearsal_stage = rehearsal_start_full;
            return;
        case rehearsal_start_full:
            m_lighting.rehearsal_stage = start_lighting_bake() ? rehearsal_wait : rehearsal_done;
            return;
        case rehearsal_wait:
        {
            if (m_lighting.job != nullptr)
            {
                return;
            }
            m_lighting.rehearsal_stage = rehearsal_done;
            if (m_lighting.failed)
            {
                LOG_ERR("editor: the lighting rehearsal's bake failed: %s", m_lighting.status.c_str());
                return;
            }
            // The scene baked is the one loaded, its components holding the
            // new lightmaps and volumes: the viewport draws them from the
            // next frame on, with nothing reloaded.
            std::size_t lit = 0;
            std::size_t volumes = 0;
            std::size_t baked_volumes = 0;
            scene->each<runtime::mesh_component>(
                [&lit](runtime::node&, const runtime::mesh_component& mesh)
                {
                    if (mesh.lightmap() != nullptr)
                    {
                        ++lit;
                    }
                });
            scene->each<runtime::irradiance_volume_component>(
                [&volumes, &baked_volumes](runtime::node&, const runtime::irradiance_volume_component& volume)
                {
                    ++volumes;
                    if (volume.baked() != nullptr)
                    {
                        ++baked_volumes;
                    }
                });
            const std::string text_now = read_text(scene_file);
            const bool written = text_now != m_lighting.rehearsal_scene_text;
            if (lit == 0 || baked_volumes != volumes || !written)
            {
                LOG_ERR("editor: the lighting rehearsal's bake did not take: %zu meshes lit, %zu of %zu volumes "
                        "baked, the scene file %s",
                        lit,
                        baked_volumes,
                        volumes,
                        written ? "rewritten" : "unchanged");
                return;
            }
            LOG_INF("editor: lighting rehearsal: rebaked %s in place: %zu meshes lit by lightmaps and %zu "
                    "irradiance volumes baked, without reloading the scene",
                    scene_file_of(*scene).c_str(),
                    lit,
                    baked_volumes);
            m_lighting.rehearsal_scene_text = text_now;
            m_lighting.rehearsal_output = files_in(output);
            m_lighting.rehearsal_lit = lit;
            m_lighting.rehearsal_stage = rehearsal_start_destroyed;
            return;
        }
        case rehearsal_start_destroyed:
        {
            // A copy of a lit mesh, which the next bake traces and which goes
            // while it runs: the bake fails as it ends, writing nothing.
            runtime::node* lit_mesh = nullptr;
            scene->each<runtime::mesh_component>(
                [&lit_mesh](runtime::node& owner, const runtime::mesh_component& mesh)
                {
                    if (lit_mesh == nullptr && mesh.lightmap() != nullptr)
                    {
                        lit_mesh = &owner;
                    }
                });
            if (lit_mesh == nullptr)
            {
                LOG_ERR("editor: the lighting rehearsal found no lit mesh to copy");
                m_lighting.rehearsal_stage = rehearsal_done;
                return;
            }
            m_lighting.rehearsal_copy = scene->clone(*lit_mesh, lit_mesh->parent()).handle();
            m_lighting.rehearsal_stage = start_lighting_bake() ? rehearsal_destroy : rehearsal_done;
            return;
        }
        case rehearsal_destroy:
            if (m_lighting.job == nullptr)
            {
                LOG_ERR("editor: the lighting rehearsal's third bake ended before its copied mesh could go");
                m_lighting.rehearsal_stage = rehearsal_done;
                return;
            }
            if (m_lighting.job->fraction() <= 0.0f)
            {
                return;
            }
            if (runtime::node* copy = m_lighting.rehearsal_copy.get(); copy != nullptr)
            {
                scene->destroy_node(*copy);
            }
            m_lighting.rehearsal_stage = rehearsal_wait_destroyed;
            return;
        case rehearsal_wait_destroyed:
        {
            if (m_lighting.job != nullptr)
            {
                return;
            }
            m_lighting.rehearsal_stage = rehearsal_done;
            std::size_t lit = 0;
            scene->each<runtime::mesh_component>(
                [&lit](runtime::node&, const runtime::mesh_component& mesh)
                {
                    if (mesh.lightmap() != nullptr)
                    {
                        ++lit;
                    }
                });
            const bool kept = read_text(scene_file) == m_lighting.rehearsal_scene_text &&
                              files_in(output) == m_lighting.rehearsal_output && lit == m_lighting.rehearsal_lit;
            if (!m_lighting.failed || m_lighting.status.find("destroyed") == std::string::npos || !kept)
            {
                LOG_ERR("editor: the lighting rehearsal's bake with a mesh destroyed under it %s",
                        !m_lighting.failed ? "succeeded" : "changed the scene, its file or the lightmaps");
                return;
            }
            LOG_INF("editor: lighting rehearsal: the bake whose copied mesh was destroyed failed (%s) and left the "
                    "scene, its file and the lightmaps as they were",
                    m_lighting.status.c_str());
            return;
        }
        default:
            return;
        }
    }
} // namespace editor

#endif // ALPHAENGINE_HAS_IMGUI
