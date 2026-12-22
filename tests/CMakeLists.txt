# SPDX-License-Identifier: MIT
# Copyright (c) 2015-2026 Tomislav Radanovic

# The editor's unit tests: one file per area of the editor's device-free
# logic, plus the runner's entry point and the helpers the tests share
# (support/). Every file builds into the one alpha_editor_tests executable
# (see the root CMakeLists.txt), which links the editor and doctest.
target_sources(alpha_editor_tests PRIVATE
    main.cpp
    support/test_support.cpp
    support/test_support.hpp
    editor/ai_debugger_view_tests.cpp
    editor/asset_catalog_tests.cpp
    editor/asset_files_tests.cpp
    editor/asset_workflow_tests.cpp
    editor/audio_graph_document_tests.cpp
    editor/behavior_tree_view_tests.cpp
    editor/build_plan_tests.cpp
    editor/command_stack_tests.cpp
    editor/data_layers_tests.cpp
    editor/derived_data_stats_tests.cpp
    editor/editor_camera_tests.cpp
    editor/hidden_nodes_tests.cpp
    editor/hlod_preview_tests.cpp
    editor/import_settings_tests.cpp
    editor/lighting_bake_settings_tests.cpp
    editor/material_graph_document_tests.cpp
    editor/material_preview_stage_tests.cpp
    editor/particle_effect_document_tests.cpp
    editor/play_session_tests.cpp
    editor/prefab_edits_tests.cpp
    editor/process_tests.cpp
    editor/project_files_tests.cpp
    editor/project_settings_tests.cpp
    editor/rebuild_plan_tests.cpp
    editor/rig_graph_document_tests.cpp
    editor/scatter_bake_tests.cpp
    editor/scene_commands_tests.cpp
    editor/scene_files_tests.cpp
    editor/terrain_editing_tests.cpp
    editor/ui_designer_tests.cpp
    editor/ui_animation_editing_tests.cpp
    editor/ui_inspector_tests.cpp
    editor/ui_preview_tests.cpp
    editor/ui_view_models_tests.cpp
    editor/ui_style_editing_tests.cpp
    editor/viewport_mapping_tests.cpp
    editor/world_map_tests.cpp
    editor/sequence_document_tests.cpp
    editor/sound_document_tests.cpp
    editor/state_tree_document_tests.cpp
    editor/visual_script_document_tests.cpp
)

# The CMake the build ran with: the process and build-plan tests run it
# (cmake -E) as a child process every platform has. The engine's and the
# samples' checkouts, whose graphs some tests read.
target_compile_definitions(alpha_editor_tests PRIVATE ALPHAEDITOR_TEST_CMAKE="${CMAKE_COMMAND}"
                                                    ALPHAEDITOR_TEST_ENGINE_DIR="${PROJECT_SOURCE_DIR}/alpha"
                                                    ALPHAEDITOR_TEST_SAMPLES_DIR="${PROJECT_SOURCE_DIR}/samples")
