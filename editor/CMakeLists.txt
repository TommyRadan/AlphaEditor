# SPDX-License-Identifier: MIT
# Copyright (c) 2015-2026 Tomislav Radanovic

# The editor. Every translation unit that draws compiles to nothing unless
# ALPHAENGINE_HAS_IMGUI is defined (the tools configurations, Debug and
# Development; see the root CMakeLists.txt, which links the engine's ImGui
# and ImGuizmo for those only); the device-free logic beneath the panels (the editor
# camera's controller, the undo history, the scene commands, the scene
# files, the asset files, the asset catalog, the import settings, the play
# session, the prefab edits, the UI designer's document, the behaviour tree
# view, the viewport mapping, the terrain editing, the material preview's
# stage, a world's data layers, the nodes hidden from the viewport, the
# HLOD preview of a world's cell, the build plan and the process runner
# beneath the Build window)
# compiles in every configuration, and the unit tests build on it.
target_sources(alpha_editor PRIVATE
    asset_browser_panel.cpp
    asset_catalog.cpp
    asset_catalog.hpp
    asset_files.cpp
    asset_files.hpp
    asset_placement.cpp
    audio_graph_document.cpp
    audio_graph_document.hpp
    audio_graph_panel.cpp
    ai_debugger_panel.cpp
    ai_debugger_view.cpp
    ai_debugger_view.hpp
    behavior_tree_panel.cpp
    behavior_tree_view.cpp
    behavior_tree_view.hpp
    build_panel.cpp
    build_plan.cpp
    build_plan.hpp
    command_stack.cpp
    command_stack.hpp
    console_panel.cpp
    data_layers.cpp
    data_layers.hpp
    debug_visuals.cpp
    derived_data_panel.cpp
    derived_data_stats.cpp
    derived_data_stats.hpp
    document.cpp
    editor.cpp
    editor.hpp
    editor_camera.cpp
    editor_camera.hpp
    editor_layer.hpp
    edits.cpp
    fps_overlay.cpp
    gizmo.cpp
    helpers_panel.cpp
    hidden_nodes.cpp
    hidden_nodes.hpp
    hlod_preview.cpp
    hlod_preview.hpp
    hlod_preview_panel.cpp
    hierarchy_panel.cpp
    import_settings.cpp
    import_settings.hpp
    inspector_panel.cpp
    lighting_bake_settings.cpp
    lighting_bake_settings.hpp
    lighting_panel.cpp
    material_graph_document.cpp
    material_graph_document.hpp
    material_graph_panel.cpp
    material_preview_stage.cpp
    material_preview_stage.hpp
    memory_panel.cpp
    play.cpp
    prefab_edits.cpp
    prefab_edits.hpp
    process.cpp
    process.hpp
    project_files.cpp
    project_files.hpp
    project_settings.cpp
    project_settings.hpp
    particle_effect_document.cpp
    particle_effect_document.hpp
    particle_effect_panel.cpp
    play_session.cpp
    play_session.hpp
    post_panel.cpp
    profiler_panel.cpp
    project_settings_panel.cpp
    projects_panel.cpp
    rebuild_panel.cpp
    rebuild_plan.cpp
    rebuild_plan.hpp
    render_targets_panel.cpp
    rig_graph_document.cpp
    rig_graph_document.hpp
    rig_graph_panel.cpp
    scatter_bake.cpp
    scatter_bake.hpp
    scene_commands.cpp
    scene_commands.hpp
    scene_files.cpp
    scene_files.hpp
    scene_panel.cpp
    sequence_document.cpp
    sequence_document.hpp
    sound_document.cpp
    sound_document.hpp
    sound_panel.cpp
    state_tree_document.cpp
    state_tree_panel.cpp
    state_tree_document.hpp
    sequencer_panel.cpp
    settings_panel.cpp
    standalone.cpp
    terrain_editing.cpp
    terrain_editing.hpp
    terrain_panel.cpp
    thumbnails.cpp
    timeline_panel.cpp
    ui_designer.cpp
    ui_designer.hpp
    ui_inspector.cpp
    ui_inspector.hpp
    ui_preview.cpp
    ui_preview.hpp
    ui_view_models.cpp
    ui_view_models.hpp
    ui_style_editing.cpp
    ui_style_editing.hpp
    ui_animation_editing.cpp
    ui_animation_editing.hpp
    ui_designer_panel.cpp
    viewport_mapping.cpp
    viewport_mapping.hpp
    visual_script_document.cpp
    visual_script_document.hpp
    visual_script_panel.cpp
    world_map.cpp
    world_map.hpp
    world_panel.cpp
)

# The editor's runners: the entry points of an executable that adds one
# of the editor's tools, the debug overlay (alpha_overlay_runner) or the
# standalone editor (alpha_editor_runner), in place of the game's own
# runner (see the root CMakeLists.txt). Each includes
# <alpha/application.hpp> and the editor's registration header,
# editor/editor.hpp, alone.
target_sources(alpha_overlay_runner PRIVATE
    runner/overlay_main.cpp
)
target_sources(alpha_editor_runner PRIVATE
    runner/editor_main.cpp
)
