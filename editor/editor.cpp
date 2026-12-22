// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file editor.cpp
 * @brief The editor's core: the ImGui context and its backends, the
 *        window's event filter, the dockspace every panel docks into, and
 *        the per-frame build. The panels themselves are in their own files.
 */

#include <editor/editor.hpp>

#include <algorithm>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

#include <app/application.hpp>
#include <app/project.hpp>
#include <core/os/os.hpp>
#include <editor/process.hpp>

#ifdef ALPHAENGINE_HAS_IMGUI

#include <memory>
#include <string>

#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_internal.h>
#include <ImGuizmo.h>

#include <core/log.hpp>
#include <core/os/os.hpp>
#include <core/time.hpp>
#include <editor/editor_layer.hpp>
#include <platform/platform.hpp>
#include <platform/window.hpp>
#include <rendering_engine/debug_draw/infinite_grid.hpp>
#include <rendering_engine/gpu/device.hpp>
#include <rendering_engine/gpu/overlay_renderer.hpp>
#include <rendering_engine/graphics_settings.hpp>
#include <rendering_engine/renderer.hpp>
#include <runtime/engine.hpp>
#include <runtime/engine_settings.hpp>
#include <runtime/node.hpp>
#include <SDL3/SDL.h>

namespace editor
{
    namespace
    {
        // Arranges the built-in panels into a hierarchy / inspector /
        // render-targets / console layout around a central, transparent
        // dock node (so the game view shows through it). Only called once,
        // the first time this dockspace id has no node — a fresh
        // imgui.ini, or one predating this dockspace — so a user's own
        // rearrangement, once saved, is never overwritten.
        void build_default_dock_layout(ImGuiID dockspace_id)
        {
            ImGui::DockBuilderRemoveNode(dockspace_id);
            // ImGuiDockNodeFlags_DockSpace is the internal-only flag
            // DockBuilderAddNode expects for a dockspace root; the cast
            // avoids an enum-mismatch warning ORing it with the public
            // ImGuiDockNodeFlags_PassthruCentralNode.
            ImGui::DockBuilderAddNode(dockspace_id,
                                      static_cast<ImGuiDockNodeFlags>(ImGuiDockNodeFlags_DockSpace) |
                                          ImGuiDockNodeFlags_PassthruCentralNode);
            ImGui::DockBuilderSetNodeSize(dockspace_id, ImGui::GetMainViewport()->Size);

            ImGuiID main_id = dockspace_id;
            ImGuiID right_id = ImGui::DockBuilderSplitNode(main_id, ImGuiDir_Right, 0.26f, nullptr, &main_id);
            ImGuiID bottom_id = ImGui::DockBuilderSplitNode(main_id, ImGuiDir_Down, 0.28f, nullptr, &main_id);
            ImGuiID left_id = ImGui::DockBuilderSplitNode(main_id, ImGuiDir_Left, 0.2f, nullptr, &main_id);
            ImGuiID right_bottom_id = ImGui::DockBuilderSplitNode(right_id, ImGuiDir_Down, 0.5f, nullptr, &right_id);

            ImGui::DockBuilderDockWindow("Hierarchy", left_id);
            ImGui::DockBuilderDockWindow("Inspector", right_id);
            ImGui::DockBuilderDockWindow("Render Targets", right_bottom_id);
            ImGui::DockBuilderDockWindow("Console", bottom_id);
            ImGui::DockBuilderDockWindow("Assets", bottom_id);
            ImGui::DockBuilderDockWindow("Profiler", main_id);
            ImGui::DockBuilderDockWindow("Scene", main_id);
            ImGui::DockBuilderDockWindow("Settings", main_id);
            ImGui::DockBuilderDockWindow("Post", main_id);
            ImGui::DockBuilderDockWindow("Helpers", main_id);
            ImGui::DockBuilderDockWindow("###Behaviour Tree", main_id);
            ImGui::DockBuilderFinish(dockspace_id);
        }
    } // namespace

    // Defined here, where the overlay renderer it holds is a complete type.
    editor_layer::editor_layer(editor_mode mode) : m_mode{mode} {}

    editor_layer::~editor_layer()
    {
        shutdown();
    }

    void editor_layer::init(runtime::tool_context& context)
    {
        if (m_live)
        {
            return;
        }

        m_context = &context;
        m_engine = &context.engine();

        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
        m_ini_path = core::os::path_to_utf8(platform::pref_path("AlphaEngine", "AlphaEngine") / "imgui.ini");
        io.IniFilename = m_ini_path.c_str();
        ImGui::StyleColorsDark();

        if (!init_backends())
        {
            ImGui::DestroyContext();
            return;
        }

        m_live = true;

        // The renderer's ground grid starts hidden in a game run; the editor shows it, and the Helpers panel's
        // Grid toggle hides and shows it from there.
        if (rendering_engine::debug_draw::infinite_grid* const grid = m_engine->renderer->editor_grid())
        {
            grid->set_visible(true);
        }

        if (m_mode == editor_mode::standalone)
        {
            // Edit mode: the scene is authored, not played, so the game's
            // clock stands still; the editor runs on real time.
            context.set_play_mode(runtime::play_mode::edit);
            // Unsaved changes hold a quit until the prompt is answered.
            context.set_quit_guard([this] { return allow_quit(); });
            if (core::os::environment_variable("ALPHAENGINE_EDITOR_PLAY_REHEARSAL").has_value())
            {
                m_rehearsal_frame = 0;
            }
            if (core::os::environment_variable("ALPHAENGINE_EDITOR_ASSET_REHEARSAL").has_value())
            {
                m_asset_rehearsal_frame = 0;
            }
            if (core::os::environment_variable("ALPHAENGINE_EDITOR_BUILD_REHEARSAL").has_value())
            {
                m_build_rehearsal_frame = 0;
            }
            if (core::os::environment_variable("ALPHAENGINE_EDITOR_NEW_PROJECT").has_value())
            {
                m_project_rehearsal_frame = 0;
            }
            if (core::os::environment_variable("ALPHAENGINE_EDITOR_REBUILD_REHEARSAL").has_value())
            {
                m_rebuild_rehearsal_frame = 0;
            }
            if (core::os::environment_variable("ALPHAENGINE_EDITOR_DERIVED_DATA_REHEARSAL").has_value())
            {
                m_derived_data.rehearsal_frame = 0;
            }
            if (core::os::environment_variable("ALPHAENGINE_EDITOR_BEHAVIOR_TREE_REHEARSAL").has_value())
            {
                m_behavior_tree.rehearsal_frame = 0;
            }
            if (const std::optional<std::string> file =
                    core::os::environment_variable("ALPHAENGINE_EDITOR_AI_DEBUGGER_REHEARSAL"))
            {
                m_ai_debugger.rehearsal_frame = 0;
                m_ai_debugger.rehearsal_file = *file;
            }
            if (core::os::environment_variable("ALPHAENGINE_EDITOR_MATERIAL_GRAPH_REHEARSAL").has_value())
            {
                m_material_graph_rehearsal_frame = 0;
            }
            if (core::os::environment_variable("ALPHAENGINE_EDITOR_VISUAL_SCRIPT_REHEARSAL").has_value())
            {
                m_visual_script.rehearsal_frame = 0;
                m_show.visual_script = true;
            }
            if (core::os::environment_variable("ALPHAENGINE_EDITOR_SEQUENCER_REHEARSAL").has_value())
            {
                m_sequencer.rehearsal_frame = 0;
                m_show.sequencer = true;
            }
            if (core::os::environment_variable("ALPHAENGINE_EDITOR_UI_STYLE_REHEARSAL").has_value())
            {
                m_ui_designer.style_rehearsal_frame = 0;
            }
            if (core::os::environment_variable("ALPHAENGINE_EDITOR_STATE_TREE_REHEARSAL").has_value())
            {
                m_state_tree.rehearsal_frame = 0;
            }
            if (core::os::environment_variable("ALPHAENGINE_EDITOR_SOUND_REHEARSAL").has_value())
            {
                m_sound.rehearsal_frame = 0;
            }
            if (core::os::environment_variable("ALPHAENGINE_EDITOR_RIG_GRAPH_REHEARSAL").has_value())
            {
                m_rig_graph.rehearsal_frame = 0;
            }
            if (core::os::environment_variable("ALPHAENGINE_EDITOR_AUDIO_GRAPH_REHEARSAL").has_value())
            {
                m_audio_graph.rehearsal_frame = 0;
            }
            if (core::os::environment_variable("ALPHAENGINE_EDITOR_PARTICLE_REHEARSAL").has_value())
            {
                m_particle_effect.rehearsal_frame = 0;
                m_show.particle_effect = true;
            }
            if (core::os::environment_variable("ALPHAENGINE_EDITOR_LIGHTING_REHEARSAL").has_value())
            {
                m_lighting.rehearsal_frame = 0;
                m_show.lighting = true;
            }
            if (core::os::environment_variable("ALPHAENGINE_EDITOR_TERRAIN_REHEARSAL").has_value())
            {
                m_terrain.rehearsal_frame = 0;
            }
            m_show.assets = true;
            // Opened on a project nobody named: the editor starts at the project list as well.
            const runtime::project_source source = m_context->project().source;
            m_show.projects =
                source != runtime::project_source::command_line && source != runtime::project_source::environment;
            load_recent_projects();
            LOG_INF("editor: standalone editor initialised, in edit mode");
            return;
        }
        LOG_INF("editor: ImGui overlay initialised (SDL3 + %s)",
                rendering_engine::graphics_backend_name(m_engine->settings->graphics.backend));
    }

    // Brings up the SDL3 platform backend on the live window and the GPU
    // device's overlay renderer, which draws into the debug pass's
    // swapchain render pass. The platform backend is told which graphics
    // API the window presents through (Metal, Vulkan, or, for a window with
    // neither, Direct3D's), which it needs to know for any window of its
    // own it creates.
    bool editor_layer::init_backends()
    {
        SDL_Window* const window = m_engine->window->sdl_window();
        const bool metal = m_engine->settings->graphics.backend == rendering_engine::graphics_backend::metal;
        const bool vulkan = (SDL_GetWindowFlags(window) & SDL_WINDOW_VULKAN) != 0;
        const bool initialised = metal    ? ImGui_ImplSDL3_InitForMetal(window)
                                 : vulkan ? ImGui_ImplSDL3_InitForVulkan(window)
                                          : ImGui_ImplSDL3_InitForOther(window);
        if (!initialised)
        {
            LOG_ERR("editor: the ImGui SDL3 platform backend failed to initialise");
            return false;
        }

        // The editor's ImGui context and allocator, which the renderer makes current in the engine's own ImGui
        // when the engine is a shared library with a copy of ImGui apart from the editor's.
        rendering_engine::gpu::overlay_context imgui_context{};
        imgui_context.imgui_context = ImGui::GetCurrentContext();
        ImGui::GetAllocatorFunctions(
            &imgui_context.alloc_func, &imgui_context.free_func, &imgui_context.allocator_user_data);
        m_overlay = m_context->create_overlay_renderer(imgui_context);
        if (m_overlay == nullptr)
        {
            LOG_ERR("editor: the GPU device has no overlay renderer for ImGui");
            ImGui_ImplSDL3_Shutdown();
            return false;
        }
        if (!m_overlay->init())
        {
            m_overlay.reset();
            ImGui_ImplSDL3_Shutdown();
            return false;
        }

        m_context->attach_overlay(m_overlay.get());
        return true;
    }

    void editor_layer::shutdown()
    {
        if (!m_live)
        {
            return;
        }
        m_context->set_quit_guard(nullptr);
        shutdown_lighting();

        // The debug pass stops recording the overlay before its renderer
        // releases its GPU resources, which waits for every frame in
        // flight that could still read them.
        m_context->attach_overlay(nullptr);
        m_overlay->shutdown();
        m_overlay.reset();
        ImGui_ImplSDL3_Shutdown();
        ImGui::DestroyContext();
        m_live = false;
        m_selection.reset();
        m_scene_view = scene_view_state{};
        // The history goes with the editor; a command holding a deleted
        // node destroys it as it goes.
        m_edits = edit_state{};
        m_document = document_state{};
        m_play = play_session{};
        m_edit_history = command_stack{};
        m_world = world_panel_state{};
        m_hidden_nodes = hidden_nodes{};
        // A job still building the HLOD ends by itself, with all it reads its own.
        m_hlod.preview.turn_off();
        m_hlod.drawn = {};
        m_assets = asset_browser_state{};
        release_thumbnails();
        release_material_graph_preview();
        m_material_graph = material_graph_state{};
        if (m_visual_script.rehearsal_frame >= 0 && m_visual_script.rehearsal_ran.empty())
        {
            LOG_ERR("editor: the run ended before the visual script rehearsal saw its graph run a node");
        }
        m_visual_script = visual_script_state{};
        if (m_sequencer.rehearsal_frame >= 0 && !m_sequencer.rehearsal_finished)
        {
            LOG_ERR("editor: the run ended before the sequencer rehearsal saw its sequence play to its end");
        }
        m_sequencer = sequencer_state{};
        release_particle_effect_preview();
        if (m_particle_effect.rehearsal_frame >= 0 && !m_particle_effect.rehearsal_finished)
        {
            LOG_ERR("editor: the run ended before the particle rehearsal rebuilt every effect");
        }
        m_particle_effect = particle_effect_state{};
        m_shown_textures.clear();
        LOG_INF("editor: ImGui overlay shut down");
    }

    // Every OS event reaches ImGui before the engine; while a focused panel
    // captures the keyboard or the mouse, that input class is withheld from
    // the game.
    platform::input_capture editor_layer::handle_event(const void* native_event)
    {
        if (!m_live || native_event == nullptr)
        {
            return {};
        }
        ImGui_ImplSDL3_ProcessEvent(static_cast<const SDL_Event*>(native_event));
        return platform::input_capture{wants_keyboard(), wants_mouse()};
    }

    bool editor_layer::wants_keyboard() const
    {
        return m_live && ImGui::GetIO().WantCaptureKeyboard;
    }

    bool editor_layer::wants_mouse() const
    {
        return m_live && ImGui::GetIO().WantCaptureMouse;
    }

    void editor_layer::begin_frame()
    {
        if (!m_live)
        {
            return;
        }

        m_overlay->new_frame();
        ImGui_ImplSDL3_NewFrame();
        ImGui::NewFrame();
        ImGuizmo::BeginFrame();

        build_panels();
    }

    void editor_layer::end_frame()
    {
        if (!m_live)
        {
            return;
        }

        draw_debug_visuals();
        draw_debug_text();

        ImGui::Render();
    }

    // Hosts a full-viewport, passthrough dockspace so every panel can
    // dock against the window edges and against each other. Built
    // once with a stable id so ImGui's own ini persistence
    // (platform::pref_path, set up in init) remembers whatever
    // arrangement the user leaves it in across runs. Returns the
    // dockspace id so the caller can locate the central node — the
    // passthrough game view the transform gizmo draws over.
    ImGuiID editor_layer::setup_dockspace()
    {
        const ImGuiID dockspace_id = ImGui::GetID("AlphaEngineDockSpace");
        if (ImGui::DockBuilderGetNode(dockspace_id) == nullptr)
        {
            build_default_dock_layout(dockspace_id);
        }
        ImGui::DockSpaceOverViewport(dockspace_id, ImGui::GetMainViewport(), ImGuiDockNodeFlags_PassthruCentralNode);
        return dockspace_id;
    }

    void editor_layer::build_panels()
    {
        // Push this frame's real time, in milliseconds, into the rolling
        // history first so the profiler reflects the live cadence, paused
        // or not.
        const auto& time = *m_engine->time;
        m_profiler.frame_times[m_profiler.frame_cursor] = static_cast<float>(time.unscaled_delta_time() * 1000.0);
        m_profiler.frame_cursor = (m_profiler.frame_cursor + 1) % profiler_state::frame_history;

        if (m_mode == editor_mode::standalone)
        {
            // The menu bar takes its height off the viewport's work area
            // before the dockspace fills what is left.
            draw_main_menu();
            ensure_scene_view();
            update_thumbnails();
            update_material_graph_preview();
            handle_edit_shortcuts();
            rehearse_play();
            rehearse_assets();
            rehearse_build();
            rehearse_new_project();
            rehearse_rebuild();
            rehearse_behavior_tree();
            rehearse_ai_debugger();
            rehearse_derived_data();
            rehearse_material_graph();
            rehearse_visual_script();
            rehearse_sequencer();
            rehearse_sound();
            rehearse_rig_graph();
            rehearse_audio_graph();
            rehearse_state_tree();
            rehearse_ui_styles();
            rehearse_particle_effect();
            rehearse_lighting();
            step_lighting_bake();
            rehearse_terrain();
        }
        // A selection in the trash was deleted.
        if (const runtime::node *selected = m_selection.get(), *trash = m_edits.trash.get();
            selected != nullptr && trash != nullptr && is_in_trash(*selected, *trash))
        {
            m_selection.reset();
        }
        const ImGuiID dockspace_id = setup_dockspace();
        if (m_mode == editor_mode::standalone)
        {
            update_scene_view(dockspace_id);
        }
        handle_gizmo_shortcuts();

        draw_fps_overlay();
        draw_render_targets_window();
        draw_console_window();
        draw_hierarchy_window();
        draw_inspector_window();
        draw_profiler_window();
        draw_timeline_window();
        draw_scene_window();
        draw_memory_window();
        draw_derived_data_window();
        draw_world_window();
        draw_settings_window();
        draw_post_window();
        draw_helpers_window();
        draw_asset_browser_window();
        draw_ui_designer_window();
        draw_behavior_tree_window();
        draw_ai_debugger_window();
        draw_ai_debugger_shapes();
        draw_material_graph_window();
        draw_visual_script_window();
        draw_sequencer_window();
        draw_sound_window();
        draw_rig_graph_window();
        draw_audio_graph_window();
        draw_state_tree_window();
        draw_particle_effect_window();
        draw_build_window();
        if (m_mode == editor_mode::standalone)
        {
            draw_projects_window();
            draw_project_settings_window();
            draw_lighting_window();
            draw_terrain_window();
        }
        // The terrain brush takes the viewport's left button from the gizmo while it is on.
        if (m_mode != editor_mode::standalone || !terrain_brush_active())
        {
            draw_gizmo(dockspace_id);
        }
        if (m_mode == editor_mode::standalone)
        {
            update_terrain_brush(dockspace_id);
            handle_viewport_drop(dockspace_id);
            draw_document_popups();
        }
        if (m_show.demo)
        {
            ImGui::ShowDemoWindow(&m_show.demo);
        }
        // An edit the panels finished this frame becomes a command.
        commit_edits(false);
        if (m_mode == editor_mode::standalone)
        {
            update_hlod_preview();
            update_hidden_nodes();
        }
        // The overlay renderer keeps registered exactly the textures the
        // panels draw this frame.
        m_overlay->retain_textures(m_shown_textures);
        m_shown_textures.clear();
    }

    std::unique_ptr<runtime::tool> create_overlay()
    {
        return std::make_unique<editor_layer>();
    }

    std::unique_ptr<runtime::tool> create_editor()
    {
        return std::make_unique<editor_layer>(editor_mode::standalone);
    }
} // namespace editor

#endif // ALPHAENGINE_HAS_IMGUI

namespace editor
{
    namespace
    {
        // The command line add_editor saw, without argv[0]: the one the editor starts again with.
        std::vector<std::string> g_arguments;
    } // namespace

    const std::vector<std::string>& launch_arguments()
    {
        return g_arguments;
    }

    void add_overlay(app::application& application)
    {
#ifdef ALPHAENGINE_HAS_IMGUI
        application.add_tool([] { return create_overlay(); });
#else
        static_cast<void>(application);
#endif
    }

    void add_editor(app::application& application)
    {
        // The editor opens a game's project to edit it whether or not this executable holds the game's code.
        application.allow_missing_modules(true);
#ifdef ALPHAENGINE_HAS_IMGUI
        application.add_tool([] { return create_editor(); });
#else
        application.add_tool(
            []() -> std::unique_ptr<runtime::tool>
            { throw std::runtime_error{"the editor is part of the tools builds (Debug and Development) only"}; });
#endif
    }

    void add_editor(app::application& application, int argc, char* argv[])
    {
        g_arguments.assign(argv + std::min(argc, 1), argv + argc);
        add_editor(application);
    }
} // namespace editor
