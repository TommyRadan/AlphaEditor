// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file editor_layer.hpp
 * @brief @ref editor::editor_layer, the editor object: the ImGui context,
 *        its backends and the state of every panel.
 *
 * Internal to the editor module and included only by its translation
 * units, which compile only with @c ALPHAENGINE_HAS_IMGUI (it names ImGui
 * and ImGuizmo types). The core — context, backends, event filter,
 * dockspace and frame — is in @c editor.cpp; each panel's drawing is in
 * a file of its own, as the member list below groups it.
 */

#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include <imgui.h>
#include <ImGuizmo.h>

#include <core/audio/audio_graph_voice.hpp>
#include <core/audio/audio_types.hpp>
#include <core/event_engine.hpp>
#include <core/log.hpp>
#include <core/math/trs.hpp>
#include <editor/ai_debugger_view.hpp>
#include <editor/asset_catalog.hpp>
#include <editor/audio_graph_document.hpp>
#include <editor/behavior_tree_view.hpp>
#include <editor/build_plan.hpp>
#include <editor/command_stack.hpp>
#include <editor/data_layers.hpp>
#include <editor/derived_data_stats.hpp>
#include <editor/editor_camera.hpp>
#include <editor/hidden_nodes.hpp>
#include <editor/hlod_preview.hpp>
#include <editor/lighting_bake_settings.hpp>
#include <editor/material_graph_document.hpp>
#include <editor/particle_effect_document.hpp>
#include <editor/play_session.hpp>
#include <editor/project_settings.hpp>
#include <editor/rig_graph_document.hpp>
#include <editor/scene_commands.hpp>
#include <editor/sequence_document.hpp>
#include <editor/sound_document.hpp>
#include <editor/state_tree_document.hpp>
#include <editor/terrain_editing.hpp>
#include <editor/ui_animation_editing.hpp>
#include <editor/ui_designer.hpp>
#include <editor/ui_inspector.hpp>
#include <editor/ui_preview.hpp>
#include <editor/ui_style_editing.hpp>
#include <editor/ui_view_models.hpp>
#include <editor/viewport_mapping.hpp>
#include <editor/visual_script_document.hpp>
#include <editor/world_map.hpp>
#include <rendering_engine/gpu/handle.hpp>
#include <rendering_engine/gpu/overlay_renderer.hpp>
#include <runtime/node_handle.hpp>
#include <runtime/reflection.hpp>
#include <runtime/scene_serializer.hpp>
#include <runtime/sound_player.hpp>
#include <runtime/tool.hpp>

namespace rendering_engine
{
    struct material;
    struct material_template;
    class render_texture;
    struct gltf_asset;
    struct gltf_model;
    struct texture_asset;
} // namespace rendering_engine

namespace assets
{
    struct world_layout;
    struct asset_database;
    struct asset_record;
} // namespace assets

namespace runtime
{
    struct camera_component;
    struct engine;
    struct node;
    struct scene;
    struct scheduler;
} // namespace runtime

namespace editor
{
    /**
     * @brief What the editor is drawn for: the lightweight overlay over a
     *        running game, or the standalone editor of @c AlphaEditor.
     */
    enum class editor_mode
    {
        overlay,
        standalone,
    };

    /** @brief The standalone editor's scene view: its camera node and the controller that moves it. */
    struct scene_view_state
    {
        // The scene the editor's own nodes live in, never saved and left
        // out of the Hierarchy; null until the first frame creates it.
        runtime::scene* scene{nullptr};
        runtime::node_handle camera;
        fly_camera controller;
        // Set while the right mouse button, pressed over the viewport,
        // is held: the fly controls own the mouse and keyboard until it
        // is released.
        bool flying{false};
    };

    /**
     * @brief The camera component behind the camera the renderer's world
     *        arbitrated, and the node carrying it, or nulls when no camera
     *        renders (gizmo.cpp).
     */
    struct camera_rig
    {
        runtime::node* owner{nullptr};
        const runtime::camera_component* camera{nullptr};
    };

    camera_rig find_active_camera(runtime::engine& engine);

    /**
     * @brief The rectangle of ImGui's main viewport, in its coordinates, that a camera with @p viewport renders
     *        into (@ref scene_rect over the main viewport and the display framebuffer scale): where the gizmo and
     *        the debug labels map the camera's clip space (gizmo.cpp).
     */
    screen_rect main_scene_rect(const rendering_engine::camera_viewport& viewport);

    /**
     * @brief Accepts an asset dragged from the Assets panel onto the ImGui
     *        item just drawn: the dropped asset's path and importer, or
     *        @c std::nullopt (asset_placement.cpp).
     */
    std::optional<std::pair<std::string, std::string>> accept_asset_drop();

    /**
     * @brief The undo history and the edits still in progress.
     *
     * A continuous edit — a gizmo drag, a dragged number in the Inspector —
     * changes the node live, frame after frame, and becomes one command
     * once no widget is active any more: the pose or value it started
     * from, and the one it ended on (@ref editor_layer::commit_edits).
     */
    struct edit_state
    {
        // A pose edit in progress: the node and the pose it started from.
        struct pending_pose
        {
            runtime::node_handle node;
            node_pose before;
        };

        // A field edit in progress: the field, its value when the edit
        // started and the latest value written.
        struct pending_property
        {
            runtime::node_handle node;
            property_target target;
            runtime::field_value before;
            runtime::field_value after;
        };

        command_stack history;
        std::optional<pending_pose> pose;
        std::vector<pending_property> properties;
        // Where deleted nodes wait for an undo: an inactive node in the
        // editor's scene. Empty in the overlay, which makes no structural
        // edits.
        runtime::node_handle trash;
    };

    /**
     * @brief The standalone editor's document: the scenes it saves, the
     *        Save As field, and an action waiting on the "save changes?"
     *        prompt.
     */
    struct document_state
    {
        // What waits for the unsaved-changes prompt to be answered.
        enum class pending_action
        {
            none,
            quit,
            open_scene,
            new_scene,
            open_project,
        };

        pending_action pending{pending_action::none};
        // The scene file an open_scene action opens, or the project file an open_project one opens.
        std::string pending_path;
        // Set once the prompt let a quit through, so the guard does too.
        bool quit_confirmed{false};
        // Opens the prompt on the next frame.
        bool show_prompt{false};
        // Opens the Save As popup on the next frame.
        bool show_save_as{false};
        std::array<char, 512> save_as_path{};
        // The node Make Prefab turns into a prefab, and the file it writes.
        runtime::node_handle prefab_node;
        bool show_make_prefab{false};
        std::array<char, 512> prefab_path{};
    };

    /** @brief The Assets panel's folder, filters, selection, field buffers and last message. */
    struct asset_browser_state
    {
        // The folder shown, relative to the content root ("" for the root).
        std::string folder;
        // The search field and the kinds the type filter lets through.
        std::array<char, 128> search{};
        uint32_t kinds{~0u};
        // The side of a tile's thumbnail, in pixels; 0 lists the entries as rows.
        float tile_size{72.0f};
        // The entry selected, whose import settings the panel edits.
        std::string selected;
        // The import settings being edited for `settings_path`, as they
        // will be written by Apply.
        std::string settings_path;
        nlohmann::json settings = nlohmann::json::object();
        // The entry being renamed or moved, and the path typed for it.
        std::string renaming;
        std::array<char, 512> rename_path{};
        std::array<char, 512> import_path{};
        std::array<char, 256> new_folder{};
        // What the last operation did, or why it failed.
        std::string message;
    };

    /**
     * @brief One asset's thumbnail: a texture's own image, or a model
     *        rendered off-screen, for the key it was made for.
     */
    struct thumbnail_entry
    {
        // The asset's thumbnail_key when the thumbnail was asked for.
        std::string key;
        // A texture's image, loaded through the asset cache.
        std::shared_ptr<rendering_engine::texture_asset> texture;
        // A model's picture, rendered by the thumbnail stage's camera.
        std::shared_ptr<rendering_engine::render_texture> target;
        bool ready{false};
        bool failed{false};
    };

    /**
     * @brief The model thumbnail being rendered: a stage far below the
     *        scene, in the editor's scene, holding the model, a camera
     *        rendering into the thumbnail's texture and a light
     *        (thumbnails.cpp).
     */
    struct thumbnail_job
    {
        std::string path;
        std::string key;
        std::shared_ptr<rendering_engine::gltf_asset> model;
        std::shared_ptr<rendering_engine::render_texture> target;
        runtime::node_handle stage;
        // Frames since the job started, and since the model was placed (-1 before).
        int frames{0};
        int frames_placed{-1};
    };

    /** @brief Every thumbnail the Assets panel asked for, by asset path, and the queue of models to render. */
    struct thumbnail_cache
    {
        std::unordered_map<std::string, thumbnail_entry> entries;
        std::deque<std::string> queue;
        std::optional<thumbnail_job> job;
        // The models of finished jobs, with the frames left until they go:
        // a stage's nodes draw with its model's materials until their
        // destroy has run.
        std::vector<std::pair<int, std::shared_ptr<rendering_engine::gltf_asset>>> retiring;
    };

    /** @brief The UI Designer panel: the document it edits, its field buffers and the canvas's state. */
    struct ui_designer_state
    {
        ui_designer design;
        // The file Open and Save As use, as typed.
        std::array<char, 512> path{};
        // The selected widget's text fields, as typed, and the widget they were filled from.
        std::array<char, 128> name{};
        std::array<char, 512> text{};
        std::array<char, 512> font{};
        widget_path fields_for;
        bool fields_valid{false};
        // The screens the canvas previews the document on, side by side, and the locale its text is shown in
        // (empty: each widget's own text).
        std::vector<ui_preview> previews{preview_presets()[0]};
        std::string preview_locale;
        // The registered object type the bindings' paths are picked from while no live instance is bound to a
        // model.
        std::string view_model_type;
        // The document's file as the UI binding rehearsal found it, put back once it has saved over it.
        std::string rehearsal_original;
        // The animation the timeline shows, its playhead in seconds, whether it plays and whether the canvas
        // previews it; the property a key is set on, the event name typed, the key selected (its track and index),
        // a drag of it or of the playhead, and why the last animation edit was refused.
        std::string animation;
        float animation_time{0.0f};
        bool animation_playing{false};
        bool animation_preview{true};
        std::size_t animation_property{0};
        std::array<char, 64> new_event{};
        std::optional<std::size_t> selected_track;
        std::size_t selected_key{0};
        bool key_dragging{false};
        bool animation_scrubbing{false};
        std::string animation_message;
        // A key being moved, by the timeline or the inspector's time: its track as it was when the move began and
        // the key's index there, each step of the move placed from them, so passing over another key keeps it.
        std::optional<key_move> key_moving;
        // Whether the timeline, not the hierarchy, canvas or inspector, had the focus: Delete then removes the key.
        bool timeline_focused{false};
        // Whether the canvas outlines groups and labels' boxes.
        bool show_boxes{true};
        // A drag of the selected widget on the canvas: where it started, in screen points, and the widget's position
        // then.
        bool dragging{false};
        float drag_start_x{0.0f};
        float drag_start_y{0.0f};
        core::math::vec2 drag_position{0.0f, 0.0f};
        // Screen points per UI point of the preview the drag started on.
        float drag_scale{1.0f};
        // The selected widget's bindings' text fields, as typed, one per binding, and why the last edit of one was
        // refused.
        struct binding_fields
        {
            std::array<char, 256> path{};
            std::array<char, 128> format{};
            std::array<char, 64> class_name{};
            std::array<char, 64> key{};
        };
        std::vector<binding_fields> bindings;
        std::string binding_message;
        bool bindings_stale{true};
        // The name typed for a new style.
        std::array<char, 64> new_style{};
        // The stylesheets the document lists, as read, and the list they were read for; the path, selector and
        // variable name typed for a new one; the states forced on the selection; why the last style edit was refused.
        std::vector<loaded_stylesheet> sheets;
        std::vector<std::string> sheets_for;
        bool sheets_loaded{false};
        std::array<char, 256> new_sheet{};
        std::array<char, 256> new_rule{};
        std::array<char, 64> new_variable{};
        rendering_engine::ui::state_flags forced_states{0};
        std::string style_message;
        // Frames the UI style rehearsal has counted, -1 when it is off.
        int style_rehearsal_frame{-1};
        // The content's string tables, read when a text key is first shown (and on Reload), and the locale the
        // inspector shows a label's text key in.
        std::optional<string_tables> tables;
        std::string locale{"en"};
        // Where the inspector rehearsal's widgets start among the card's children.
        std::size_t inspector_first_child{0};
        // What the last file operation did, or why it failed.
        std::string message;
    };

    /**
     * @brief The live preview of the material graph being edited: the graph
     *        written, renamed, to a file of a directory the editor mounts over
     *        the content, registered with the material library, and drawn on
     *        a sphere by a camera of the editor's scene into a render texture;
     *        beside it, on request, a standard material of the graph's
     *        defaults drawn the same way.
     *
     * Each edit that generates is written over the file, so the shader
     * library's hot reload reloads the graph's shaders, and an edit of its
     * declarations registers its template again in place: the sphere's
     * material keeps drawing through it.
     */
    struct material_graph_preview
    {
        // The directory mounted over the content, empty until the first write.
        std::filesystem::path directory;
        // The document's revision last written, and when the document last changed.
        std::size_t written_revision{0};
        bool written{false};
        // The template the preview file registered, and the sphere's material.
        std::shared_ptr<rendering_engine::material_template> graph;
        std::shared_ptr<rendering_engine::material> material;
        // The standard material drawn beside it, and whether it is shown.
        std::shared_ptr<rendering_engine::material> reference;
        bool compare{false};
        // The stage, and the views on it: the graph's sphere and its camera, and the reference's.
        runtime::node_handle stage;
        runtime::node_handle view;
        runtime::node_handle reference_view;
        std::shared_ptr<rendering_engine::render_texture> target;
        std::shared_ptr<rendering_engine::render_texture> reference_target;
        // Why the preview cannot show the graph, or empty.
        std::string problem;
    };

    /** @brief The Material Graph panel: the graph it edits, its field buffers, the canvas's state and the preview. */
    struct material_graph_state
    {
        material_graph_document document;
        // The file Open and Save As use, as typed (a path under the content root, or an absolute one).
        std::array<char, 512> path{};
        // The selected node's id and the graph's name, as typed, and the node they were filled from.
        std::array<char, 64> node_id{};
        std::array<char, 64> name{};
        std::string fields_for;
        std::size_t fields_revision{0};
        // The canvas's scroll, in canvas points.
        core::math::vec2 scroll{40.0f, 40.0f};
        // A node dragged on the canvas, and the place it started from.
        std::string dragging;
        core::math::vec2 drag_origin{0.0f, 0.0f};
        // A connection being drawn from a node's output to an input, or from an input back to an output.
        std::string link_from;
        std::string link_to;
        std::string link_input;
        // The generator's verdict on the revision checked last.
        std::size_t checked_revision{static_cast<std::size_t>(-1)};
        material_graph_diagnostic diagnostic;
        bool valid{false};
        material_graph_preview preview;
        // Where the canvas's add menu puts the node it adds, in canvas points.
        core::math::vec2 add_at{0.0f, 0.0f};
        // The rehearsal's step, the frames it waited for the preview and the frames the preview has settled.
        int rehearsal_phase{0};
        int rehearsal_waited{0};
        int rehearsal_settling{0};
        // What the last file operation did, or why it failed.
        std::string message;
    };

    /**
     * @brief The Visual Script panel: the graph it edits, its field buffers,
     *        the canvas's state, the running instance it follows while the
     *        game plays and what the rehearsal has seen.
     */
    struct visual_script_state
    {
        visual_script_document document;
        // The file Open and Save As use, as typed (a VFS path).
        std::array<char, 512> path{};
        // The selected node's id, as typed, and the node and revision the field buffers were filled from.
        std::array<char, 64> node_id{};
        std::string fields_for;
        std::size_t fields_revision{0};
        // The variables' names, as typed, by index.
        std::vector<std::array<char, 64>> variable_names;
        // The canvas's scroll, in canvas points, and where its add menu puts the node it adds.
        core::math::vec2 scroll{40.0f, 40.0f};
        core::math::vec2 add_at{0.0f, 0.0f};
        // A node dragged on the canvas, and the place it started from.
        std::string dragging;
        core::math::vec2 drag_origin{0.0f, 0.0f};
        // A connection being drawn from a pin: its node, its pin's name and what kind of pin it is.
        std::string link_node;
        std::string link_pin;
        int link_kind{0};
        // The generator's verdict on the revision checked last.
        std::size_t checked_revision{static_cast<std::size_t>(-1)};
        visual_script_diagnostic diagnostic;
        bool valid{false};
        // Follows the visual script of the node selected in the Hierarchy, reading its instance's record each
        // frame; the node followed, the record, and when each node of the graph was last seen to run (real time,
        // in seconds), for the canvas to light it up.
        bool follow{true};
        runtime::node_handle followed;
        bool has_activity{false};
        visual_script_activity activity;
        std::unordered_map<std::string, double> lit_at;
        // Frames the visual script rehearsal has counted, -1 when it is off; its stage, and the nodes it logged.
        int rehearsal_frame{-1};
        int rehearsal_stage{0};
        std::vector<std::string> rehearsal_ran;
        // What the last file operation did, or why it failed.
        std::string message;
    };

    /**
     * @brief The Sequencer panel: the sequence it edits, the time it shows,
     *        the pose it put on the edited scene to preview it, the player it
     *        follows while the game plays and what the rehearsal has seen.
     */
    struct sequencer_state
    {
        sequence_document document;
        // The file Open and Save As use, as typed (a VFS path).
        std::array<char, 512> path{};
        // The time the timeline shows, in seconds; whether the panel plays it in edit mode, looping or not.
        float time{0.0f};
        bool playing{false};
        bool loop{false};
        // A node's pose before the preview first posed it, put back when the preview ends.
        struct saved_pose
        {
            runtime::node_handle node;
            node_pose pose{};
            bool active{true};
        };
        // Poses the edited scenes at the time while on (edit mode), with what it posed and the camera it names.
        bool preview{true};
        std::vector<saved_pose> saved;
        std::size_t posed_revision{static_cast<std::size_t>(-1)};
        float posed_time{-1.0f};
        std::string camera;
        // Moves the editor's camera to the camera the sequence names at the time.
        bool look_through{false};
        // A key being dragged (its track and key), and the ruler being scrubbed.
        std::optional<std::size_t> drag_track;
        std::optional<std::size_t> drag_key;
        bool scrubbing{false};
        // The selected track's target and key's name, as typed, and the selection and revision they were filled from.
        std::array<char, 128> target{};
        std::array<char, 128> name{};
        sequence_selection fields_for;
        std::size_t fields_revision{static_cast<std::size_t>(-1)};
        // The parser's verdict on the revision checked last, and the sequence it read.
        std::size_t checked_revision{static_cast<std::size_t>(-1)};
        sequence_diagnostic diagnostic;
        std::optional<assets::sequence> parsed;
        // Follows the sequence player of the node selected in the Hierarchy (or, while the game plays, the
        // player of the sequence open in the panel), showing and driving it while the game plays.
        bool follow{true};
        runtime::node_handle player;
        // Frames the sequencer rehearsal has counted, -1 when it is off; its stage, and what it saw.
        int rehearsal_frame{-1};
        int rehearsal_stage{0};
        int rehearsal_stage_frame{0};
        std::vector<std::string> rehearsal_cuts;
        std::vector<std::string> rehearsal_events;
        core::subscription rehearsal_listener;
        bool rehearsal_finished{false};
        // What the last file operation did, or why it failed.
        std::string message;
    };

    /**
     * @brief The State Tree panel: the tree it edits, the parser's verdict,
     *        the node it follows and what it reads of that node's running
     *        tree, and what the rehearsal has done.
     */
    struct state_tree_panel_state
    {
        state_tree_document document;
        // The file Open and Save As use, as typed (a VFS path).
        std::array<char, 512> path{};
        // The parser's verdict on the revision checked last.
        std::size_t checked_revision{static_cast<std::size_t>(-1)};
        state_tree_diagnostic diagnostic;
        bool parses{false};
        // Follows the node selected in the Hierarchy that carries a state tree: opens its tree (in edit mode) and
        // shows its live state (while the game plays).
        bool follow{true};
        runtime::node_handle node;
        // The followed node's tree reference the panel opened last, so it is opened once per selection.
        std::string opened_reference;
        // What the panel read of the followed node's running tree this frame; none without one.
        std::optional<state_tree_live> live;
        std::string live_path;
        // Frames the state tree rehearsal has counted, -1 when it is off; its stage, and the active leaf states the
        // panel showed, in the order it showed them.
        int rehearsal_frame{-1};
        int rehearsal_stage{0};
        int rehearsal_stage_frame{0};
        std::vector<std::string> rehearsal_seen;
        // What the last file operation did, or why it failed.
        std::string message;
    };

    /**
     * @brief The Rig Graph panel: the rig graph it edits, the parser's
     *        verdict and the rig it parsed to, the preview on the selected
     *        character (the animator it runs on, the rig it had, and the
     *        inputs the panel drives), and what the rehearsal has done.
     */
    struct rig_graph_panel_state
    {
        rig_graph_document document;
        // The file Open and Save As use, as typed (a VFS path).
        std::array<char, 512> path{};
        // The parser's verdict on the revision checked last, and the rig it read.
        std::size_t checked_revision{static_cast<std::size_t>(-1)};
        rig_graph_diagnostic diagnostic;
        std::shared_ptr<const runtime::animation::rig_graph> parsed;
        // The kind of node and of input the toolbar adds, and the new input's name.
        int new_node_type{0};
        int new_input_type{0};
        std::array<char, 64> new_input_name{};
        // A field the inspector adds to the selected node, and its value as JSON.
        std::array<char, 64> new_field_key{};
        std::array<char, 256> new_field_value{};
        // A field edited as JSON text (a list of effectors or colliders): its node and key, and its text.
        rig_json_field_text json_field;
        // Whether the preview runs, the node whose animator it runs on, the rig that animator had before it, and
        // the revision it last gave the animator.
        bool preview{false};
        runtime::node_handle preview_node;
        std::shared_ptr<const runtime::animation::rig_graph> preview_saved;
        // The input values the animator's rig had as the preview started, given back with it.
        std::vector<std::pair<std::string, runtime::animation::rig_value>> preview_saved_inputs;
        bool preview_active{false};
        std::size_t previewed_revision{static_cast<std::size_t>(-1)};
        // The inputs the panel drives while previewing (the rest are left to the game), with their values: a
        // scalar's, a vector's in the skeleton's model space, a point's in the world.
        std::map<std::string, bool> driven;
        std::map<std::string, float> scalars;
        std::map<std::string, std::array<double, 3>> vectors;
        // Frames the rig graph rehearsal has counted, -1 when it is off, and its stage.
        int rehearsal_frame{-1};
        int rehearsal_stage{0};
        int rehearsal_stage_frame{0};
        // What the last action did, or why it failed.
        std::string message;
    };

    /**
     * @brief The Sound panel: the sound container it edits, the parser's
     *        verdict, the instance it auditions with the parameters and
     *        switch values it plays with, and what the rehearsal has done.
     */
    struct sound_panel_state
    {
        sound_document document;
        // The file Open and Save As use, as typed (a VFS path).
        std::array<char, 512> path{};
        // The parser's verdict on the revision checked last.
        std::size_t checked_revision{static_cast<std::size_t>(-1)};
        std::string error;
        bool parses{false};
        // The container being auditioned, kept while it plays, and its instance in the engine's sound player.
        std::shared_ptr<const assets::sound_container> audition_container;
        runtime::sound_instance_id audition;
        // The blend parameters' values and the switches' values the audition plays with (empty for the default).
        std::map<std::string, float> parameters;
        std::map<std::string, std::string> switch_values;
        // Frames the sound rehearsal has counted, -1 when it is off, and its stage.
        int rehearsal_frame{-1};
        int rehearsal_stage{0};
        int rehearsal_stage_frame{0};
        // What the last action did, or why it failed.
        std::string message;
    };

    /**
     * @brief The Audio Graph panel: the graph it edits, its field buffers,
     *        the canvas's state, the compile's verdict, the voice it
     *        auditions with the parameter values it plays with, and what the
     *        rehearsal has done.
     */
    struct audio_graph_state
    {
        audio_graph_document document;
        // The file Open and Save As use, as typed (a VFS path).
        std::array<char, 512> path{};
        // The selected node's id as typed, and the node and revision it was filled from.
        std::array<char, 64> node_id{};
        std::string fields_for;
        std::size_t fields_revision{0};
        // The canvas's scroll, in canvas points.
        core::math::vec2 scroll{40.0f, 40.0f};
        // A node dragged on the canvas, and the place it started from.
        std::string dragging;
        core::math::vec2 drag_origin{0.0f, 0.0f};
        // A connection being drawn from a node's output to an input, or from an input back to an output.
        std::string link_from;
        std::string link_from_output;
        std::string link_to;
        std::string link_input;
        // Where the canvas's add menu puts the node it adds, in canvas points.
        core::math::vec2 add_at{0.0f, 0.0f};
        // The compile's verdict on the revision checked last.
        std::size_t checked_revision{static_cast<std::size_t>(-1)};
        audio_graph_diagnostic diagnostic;
        bool valid{false};
        // The program being auditioned, kept while it plays, and its voice in the engine's mixer.
        std::shared_ptr<const core::audio_graph_program> audition_program;
        core::audio_voice_id audition;
        // The parameters' values the audition plays with (a parameter's default until moved).
        std::map<std::string, float> parameters;
        // Frames the audio graph rehearsal has counted, -1 when it is off, and its stage.
        int rehearsal_frame{-1};
        int rehearsal_stage{0};
        int rehearsal_stage_frame{0};
        // The loudest the master bus was while the rehearsal auditioned, and the mix's frame when it started.
        float rehearsal_peak{0.0f};
        std::uint64_t rehearsal_mix_frame{0};
        // What the last action did, or why it failed.
        std::string message;
    };

    /**
     * @brief The Particle Effect panel: the effect it edits, the parser's
     *        verdict, the live preview of the effect (a stage far below the
     *        scene: the effect's node, a ground, a light and a camera that
     *        renders into a render texture) and what the rehearsal has done.
     */
    struct particle_effect_state
    {
        particle_effect_document document;
        // The file Open and Save As use, as typed (a VFS path).
        std::array<char, 512> path{};
        // The parser's verdict on the revision checked last, and the effect it read.
        std::size_t checked_revision{static_cast<std::size_t>(-1)};
        particle_effect_diagnostic diagnostic;
        std::optional<assets::particle_effect> parsed;
        // The name and kind typed for a new parameter.
        std::array<char, 64> new_parameter{};
        int new_parameter_kind{0};
        // A curve key dragged on a curve's canvas: the curve (-1 for none) and the key's index.
        int drag_curve{-1};
        std::size_t drag_key{0};
        // The preview: its stage, the render texture its camera draws into, the effect's node and the revision
        // it plays; whether it plays, plays the effect again once it has died, and the parameters' values it
        // plays with (by name), set apart from the defaults.
        runtime::node_handle stage;
        runtime::node_handle effect_node;
        std::shared_ptr<rendering_engine::render_texture> target;
        std::size_t previewed_revision{static_cast<std::size_t>(-1)};
        bool preview{true};
        bool repeat{true};
        float dead_for{0.0f};
        std::unordered_map<std::string, core::math::vec4> parameters;
        // Applies each edit that parses to the scenes' nodes that play the effect's file.
        bool apply_to_scene{true};
        // Frames the particle rehearsal has counted, -1 when it is off; its step, the frames it has waited, the
        // effects it rebuilds (VFS paths) and the one it is on.
        int rehearsal_frame{-1};
        int rehearsal_step{0};
        int rehearsal_waited{0};
        std::vector<std::string> rehearsal_files;
        std::size_t rehearsal_file{0};
        bool rehearsal_finished{false};
        // What the last file operation did, or why it failed.
        std::string message;
    };

    /** @brief The World panel: the world it shows, its map, how the map is looked at and the cell selected. */
    struct world_panel_state
    {
        // The world file shown, as the content names it; empty for the world the streamer streams.
        std::string path;
        // Whether a world was chosen in the panel, which keeps it even when another starts streaming.
        bool chosen{false};
        // The world file the map was read from, read again when it changes on disk; none for the world streaming.
        world_file file;
        world_map map;
        map_view view;
        // Set when the view is to fit the whole map at the next frame.
        bool fit{true};
        // The grid shown, or every grid.
        std::optional<std::size_t> grid;
        std::optional<std::size_t> selected;
        // Why no map is shown.
        std::string message;
        // The data layers of each world file shown since the scenes were opened, by its path: as edited, for the next
        // save, and which are hidden.
        std::map<std::string, std::shared_ptr<world_layers>> layers;
        // The name of the layer to add.
        std::array<char, 128> new_layer{};
        // The layer whose removal waits for a yes, since objects are in it.
        std::uint64_t removing{0};
        // Why the last edit of the layers was not made.
        std::string layers_message;
        // Why the last save did not save, or partition, all it was to.
        std::vector<std::string> save_problems;
    };

    /** @brief The preview of a cell's HLOD, and the node that draws it. */
    struct hlod_view_state
    {
        hlod_preview preview;
        // In the editor's scene; none until an HLOD is shown.
        runtime::node_handle drawn;
        // How many were drawn so far, which names each one's mesh and textures apart.
        std::uint64_t drawn_count{0};
    };

    /** @brief The Derived Data panel: the counts its Reset read, the local store's size and when it was measured. */
    struct derived_data_state
    {
        derived_data_counts baseline;
        // Empty until measured, and again whenever the panel closes, so it is measured as the panel opens.
        std::optional<std::uint64_t> local_bytes;
        std::chrono::steady_clock::time_point measured_at;
        // What the last Trim did.
        std::string last_trim;
        // The frame of ALPHAENGINE_EDITOR_DERIVED_DATA_REHEARSAL, or -1 without it.
        int rehearsal_frame{-1};
    };

    /** @brief The Projects window: the recent projects, the Open and New fields, and its last message. */
    struct projects_window_state
    {
        bool loaded{false};
        // Newest first, as the recent list in the preference directory holds them.
        std::vector<std::filesystem::path> recent;
        std::array<char, 512> open_path{};
        std::array<char, 128> new_name{};
        std::array<char, 512> new_parent{};
        // 0 for a scripted game, 1 for a native one.
        int new_kind{0};
        // Why the last action failed, or what it did.
        std::string message;
    };

    /** @brief The Project Settings window: the open project's file as edited, the typed fields, and its message. */
    struct project_settings_state
    {
        bool loaded{false};
        std::filesystem::path file;
        // The document as edited, and as last read or written, for Revert and the unsaved mark.
        std::optional<project_document> document;
        std::optional<project_document> saved;
        std::array<char, 128> name{};
        std::array<char, 512> content_root{};
        std::array<char, 512> startup_scene{};
        // One name per line.
        std::array<char, 1024> modules{};
        std::array<char, 1024> module_libraries{};
        std::array<char, 128> filter{};
        std::array<char, 128> setting_key{};
        std::array<char, 512> setting_value{};
        std::string message;
    };

    /** @brief Rebuilding the open project's game code: the rebuild in progress, its diagnostics, and its outcome. */
    struct rebuild_state
    {
        std::unique_ptr<build_runner> runner;
        // Whether the running rebuild's outcome has been reported (and the reload asked for).
        bool reported{false};
        // The diagnostics the last rebuild's compiler wrote, as "file:line: message".
        std::vector<std::string> diagnostics;
        std::size_t errors{0};
        std::size_t warnings{0};
        // Why the last rebuild could not start, or how it ended.
        std::string status;
    };

    /** @brief The Build window: what it builds and how, as typed, and the build in progress with its log. */
    struct build_window_state
    {
        // Filled from the project the editor opened on first show.
        bool initialised{false};
        std::array<char, 1024> project{};
        std::array<char, 1024> output{};
        std::array<char, 1024> cmake_project{};
        // Extra CMake configure arguments, separated by spaces.
        std::array<char, 1024> cmake_arguments{};
        // An index into the window's list of configurations.
        int configuration{2};
        bool archive{false};
        bool zip{true};
        std::unique_ptr<build_runner> runner;
        std::vector<std::string> log;
        // Why the last build could not start, or how it ended.
        std::string status;
    };

    /**
     * @brief The Behaviour Tree panel: what it shows this frame (the selected
     *        node's tree, or a tree asset opened from the Assets panel), the
     *        Add Key fields, and what the rehearsal last logged.
     */
    struct ai_debugger_panel_state
    {
        // Whether the panel shows the engine's live recording, else the one read from a file.
        bool live{true};
        // In a live recording, whether the panel shows its last frame as it grows.
        bool follow{true};
        // The recording read from a file, the file, and the path typed in the panel's field.
        std::optional<runtime::ai::ai_recording> loaded;
        std::string file;
        std::array<char, 256> path{};
        // The agent and the frame shown, and the view of them this frame (empty without one).
        std::uint32_t agent{0};
        std::uint64_t frame{0};
        std::optional<ai_frame_view> view;
        // The tree assets the recorded agents ran, by reference, read once; null for one that cannot be read.
        std::map<std::string, std::shared_ptr<const assets::behavior_tree>, std::less<>> trees;
        // What the last open or save said.
        std::string message;
        // Brings the panel to the front the next time it is drawn.
        bool focus{false};
        // Frames the AI debugger rehearsal has counted, -1 when it is off; the frame the guard first saw the
        // intruder on and how the game showed it then, the frames played since, the file it writes the recording
        // to, and whether it is done.
        int rehearsal_frame{-1};
        std::optional<std::uint64_t> rehearsal_seen;
        std::string rehearsal_live;
        int rehearsal_wait{0};
        std::string rehearsal_file;
        bool rehearsal_done{false};
    };

    struct behavior_tree_panel_state
    {
        // The tree asset shown in place of the selection's (a VFS path), and its view; empty to follow the
        // selection.
        std::string asset_path;
        behavior_tree_view asset_view;
        // The selected node and the view of its tree this frame, read from its instance; has_view is false
        // when the selection carries no behaviour tree.
        runtime::node_handle node;
        behavior_tree_view view;
        bool has_view{false};
        // The key typed for a new blackboard entry, and its kind as an index into the editable kinds.
        std::array<char, 64> new_key{};
        int new_kind{0};
        // Why opening a tree file or adding a key failed.
        std::string message;
        // Brings the panel to the front the next time it is drawn (its tab, when docked).
        bool focus{false};
        // Frames the behaviour tree rehearsal has counted, -1 when it is off; the node it last logged and
        // its view then.
        int rehearsal_frame{-1};
        runtime::node_handle logged_node;
        behavior_tree_view logged;
    };

    /**
     * @brief The Lighting panel: the bake's settings, the bake running (a
     *        step each frame), how the last one ended, the volumes' drawing,
     *        and the rehearsal's progress.
     */
    struct lighting_panel_state
    {
        lighting_bake_settings settings;
        // The scene the next bake bakes, by its file under the content root; empty for the active scene.
        std::string scene_file;
        // The bake running, the scene it bakes (by its file) and when it started; null when none runs.
        std::unique_ptr<runtime::lighting_bake_job> job;
        std::string baking_file;
        std::chrono::steady_clock::time_point started;
        // How the last bake ended, and whether it failed.
        std::string status;
        bool failed{false};
        // Draws every irradiance volume's box, and the probes of the selected one (of every one with
        // all_probes).
        bool show_volumes{true};
        bool all_probes{false};
        // Frames the lighting rehearsal has counted, -1 when it is off; its stage, and the scene file and the
        // output directory's files as they stood before the bake it cancels, then after the bake it ran.
        int rehearsal_frame{-1};
        int rehearsal_stage{0};
        std::string rehearsal_scene_text;
        std::vector<std::string> rehearsal_output;
        // The meshes the full bake lit, and the copy of one the rehearsal destroys under the next bake.
        std::size_t rehearsal_lit{0};
        runtime::node_handle rehearsal_copy;
    };

    /**
     * @brief The Terrain panel: its brush, whether the brush has the
     *        viewport, the stroke under way and where the brush stands, what
     *        the last save said, and the rehearsal's progress.
     */
    struct terrain_panel_state
    {
        terrain_tool_settings tool;
        // Whether the left mouse button over the viewport sculpts or paints the selected terrain, in place of
        // the gizmo.
        bool active{false};
        // The stroke while the button is held, on the terrain of stroke_owner.
        std::optional<terrain_stroke> stroke;
        runtime::node_handle stroke_owner;
        // Where the mouse's ray meets the selected terrain this frame, if it does.
        std::optional<core::math::vec3> hover;
        // What the last save of the maps said, and whether it failed.
        std::string status;
        bool failed{false};
        // Frames the terrain rehearsal has counted, -1 when it is off.
        int rehearsal_frame{-1};
    };

    /** @brief The command line @ref add_editor saw, without @c argv[0]: the one the editor starts again with. */
    const std::vector<std::string>& launch_arguments();

    /** @brief Which of the optional panels are open; toggled from the FPS overlay's context menu. */
    struct panel_visibility
    {
        bool settings{true};
        bool profiler{true};
        bool timeline{false};
        bool demo{false};
        bool helpers{true};
        bool scene{true};
        bool post{true};
        bool render_targets{true};
        bool console{true};
        bool hierarchy{true};
        bool inspector{true};
        bool memory{true};
        bool derived_data{false};
        bool assets{false};
        bool ui_designer{false};
        bool behavior_tree{false};
        bool ai_debugger{false};
        bool material_graph{false};
        bool visual_script{false};
        bool sequencer{false};
        bool sound{false};
        bool rig_graph{false};
        bool audio_graph{false};
        bool state_tree{false};
        bool particle_effect{false};
        bool build{false};
        bool projects{false};
        bool project_settings{false};
        bool lighting{false};
        bool terrain{false};
        bool world{false};
    };

    /**
     * @brief The transform gizmo's mode, shared between the Inspector's
     *        controls, the W/E/R shortcuts and the gizmo drawn over the
     *        viewport, so all three agree on what is shown.
     */
    struct gizmo_state
    {
        ImGuizmo::OPERATION operation{ImGuizmo::TRANSLATE};
        ImGuizmo::MODE mode{ImGuizmo::WORLD};
        bool snap_enabled{false};
        float snap_translate{1.0f};
        float snap_rotate_degrees{15.0f};
        float snap_scale{0.1f};
    };

    /**
     * @brief Which built-in visualisations the editor draws each frame
     *        through the debug-draw functions; toggled from the Helpers
     *        panel. The ground grid's toggle is the grid's own visibility
     *        (@c renderer::editor_grid).
     */
    struct debug_visuals
    {
        // The world axes at the origin.
        bool axes{true};
        // The physics world's colliders and contacts.
        bool physics{true};
        // A gizmo per enabled directional, point and spot light.
        bool lights{false};
        // The view frustum of every enabled camera but the one rendering.
        bool cameras{false};
    };

    /** @brief The Console panel's filters. */
    struct console_state
    {
        // Minimum level shown, as a core::logging::verbosity value.
        int level_filter{static_cast<int>(core::logging::verbosity::trace)};
        // Only records whose category contains this text are shown.
        std::array<char, 64> category_filter{};
        bool auto_scroll{true};
    };

    /** @brief The Inspector panel's name field and the outcome of its last scatter bake. */
    struct inspector_state
    {
        // The node whose name name_buffer was filled from; the buffer is
        // refilled when the selection changes.
        runtime::node_handle name_node;
        std::array<char, 128> name_buffer{};
        // The node the last scatter bake was of, and why it failed (empty
        // when it did not).
        runtime::node_handle scatter_bake_node;
        std::string scatter_bake_error;
    };

    /** @brief The Profiler panel's rolling frame-time history. */
    struct profiler_state
    {
        static constexpr int frame_history = 120;
        // Milliseconds per frame, used as a ring buffer.
        std::array<float, frame_history> frame_times{};
        int frame_cursor{0};
    };

    /**
     * @brief CPU time of the latest complete frame's scheduler stages, in
     *        milliseconds: every stage's time summed (profiler_panel.cpp).
     */
    double cpu_stage_milliseconds(const runtime::scheduler& systems);

    /** @brief The CPU Timeline panel's settings and its last export's outcome. */
    struct timeline_state
    {
        static constexpr int max_frames_shown = 8;
        // How many of the last complete frames the timeline spans.
        int frames_shown{1};
        // What the last "Export trace" wrote, or why it could not.
        std::string export_message;
    };

    /**
     * @brief Edit buffer of the Post panel's colour-grading LUT path. It
     *        mirrors the live path while the field is not being edited,
     *        and an edit is applied when committed with Enter.
     */
    struct post_panel_state
    {
        std::array<char, 512> grading_lut_input{};
        bool grading_lut_editing{false};
    };

    /**
     * @brief The debug editor, as a tool the engine drives
     *        (runtime/tool.hpp).
     *
     * @ref init creates the ImGui context, brings up the SDL3 platform
     * backend and the GPU device's overlay renderer, which it attaches to
     * the renderer's debug pass to record every frame; @ref handle_event
     * feeds every OS event to ImGui and captures the input classes a
     * focused panel wants; @ref begin_frame starts the ImGui frame and builds
     * every panel; @ref end_frame, once the render extraction has written
     * the frame's proxies, draws the debug visualisations and the
     * debug-draw text labels and ends in @c ImGui::Render; @ref shutdown
     * undoes @ref init in reverse. Every piece of panel state lives in this
     * object.
     */
    struct editor_layer final : runtime::tool
    {
        explicit editor_layer(editor_mode mode = editor_mode::overlay);
        ~editor_layer() override;

        editor_layer(const editor_layer&) = delete;
        editor_layer& operator=(const editor_layer&) = delete;

        void init(runtime::tool_context& context) override;
        platform::input_capture handle_event(const void* native_event) override;
        void begin_frame() override;
        void end_frame() override;
        void shutdown() override;

    private:
        // -- Core (editor.cpp) --------------------------------------------

        // Brings the SDL3 platform backend and the device's overlay
        // renderer up; false, with the reason logged, when either failed.
        bool init_backends();
        // True while a focused panel captures the keyboard / mouse.
        bool wants_keyboard() const;
        bool wants_mouse() const;
        // Hosts the full-viewport dockspace every panel docks into, and
        // returns its id (the gizmo draws over its central node).
        ImGuiID setup_dockspace();
        void build_panels();

        // -- Standalone editor (standalone.cpp) ---------------------------

        // The main menu bar: File (save, quit) and View (the panels).
        void draw_main_menu();
        // Creates the editor's scene and its camera on the first frame,
        // placed where the game's rendering camera stands.
        void ensure_scene_view();
        // Moves the editor camera by the viewport's fly controls.
        void update_scene_view(ImGuiID dockspace_id);
        // True for a scene the editor owns rather than the project.
        bool is_editor_scene(const runtime::scene& scene) const noexcept;

        // -- Document (document.cpp) ----------------------------------------

        // The File menu's items: new, save, save as, split or join, quit.
        void draw_file_menu_items();
        // Saves every project scene and the edited data layers of the worlds, and marks the history saved.
        void save_document();
        // Why @p scene is not to be saved now, as one file per object with @p split: a world whose objects it holds
        // could not be partitioned with its data layers as edited. Nothing when it can be.
        std::vector<std::string> scene_save_problems(runtime::scene& scene, bool split) const;
        // Saves the edited data layers of the worlds, or with @p objects only of those whose objects it holds, but not
        // of those whose objects scene is in @p held; then partitions the worlds whose objects scene is among
        // @p saved. Returns why each that failed did.
        std::vector<std::string> save_worlds(const std::vector<std::filesystem::path>& saved,
                                             const runtime::scene* objects = nullptr,
                                             const std::vector<const runtime::scene*>& held = {});
        // True when no world has edited data layers left to save.
        bool layers_saved() const;
        // Shows @p problems, why the last save did not save all it was to, over the World panel, opened for them.
        void report_save_problems(std::vector<std::string> problems);
        // Saves the active scene in the form @p layout, which its later
        // saves keep: File > Split scene into object files, and back.
        void convert_active_scene(runtime::scene_layout layout);
        // Runs @p action now when nothing is unsaved, otherwise after the
        // "save changes?" prompt; @p path is the scene an open names.
        void request(document_state::pending_action action, std::string path = {});
        // Carries out @p action, saved or not.
        void perform(document_state::pending_action action, const std::string& path);
        // The quit guard: lets a quit through when nothing is unsaved.
        bool allow_quit();
        // The unsaved-changes prompt and the Save As popup.
        void draw_document_popups();

        // asset_browser_panel.cpp
        void draw_asset_browser_window();
        // The folder tree, the entries of the shown folder or search as
        // tiles or rows, and the selected asset's import settings.
        void draw_asset_folder_tree(assets::asset_database& database);
        void draw_asset_entries(assets::asset_database& database);
        void draw_asset_entry(assets::asset_database& database, const folder_entry& entry);
        void draw_asset_entry_menu(assets::asset_database& database, const folder_entry& entry);
        void draw_import_settings(assets::asset_database& database);
        // Reimports the asset at @p path and drops its thumbnail.
        void reimport(assets::asset_database& database, const std::string& path);
        // Moves the asset or folder @p from to @p to, keeping every GUID.
        void move_asset_to(assets::asset_database& database, const std::string& from, const std::string& to);
        // With ALPHAENGINE_EDITOR_ASSET_REHEARSAL set, shows the models'
        // and the textures' thumbnails, places the crate model in the
        // active scene and undoes it on fixed frames, so a headless smoke
        // run renders thumbnails and places a model.
        void rehearse_assets();

        // -- Thumbnails (thumbnails.cpp) ------------------------------------

        // The thumbnail of @p record, asking for one when it has none or
        // its file or settings changed; null while there is none to show.
        const thumbnail_entry* request_thumbnail(const assets::asset_database& database,
                                                 const assets::asset_record& record);
        // Starts, advances and finishes the model thumbnail being rendered.
        void update_thumbnails();
        // Ends the job in progress, its stage destroyed.
        void end_thumbnail_job();
        // Drops every thumbnail and the job in progress.
        void release_thumbnails();
        // @p handle as ImGui's image widgets draw it, kept registered for
        // this frame (see m_shown_textures).
        rendering_engine::gpu::overlay_texture show_texture(rendering_engine::gpu::texture handle);

        // -- Asset placement and drops (asset_placement.cpp) ----------------

        // Places the asset at @p path under @p parent through the history:
        // a model as its node tree, at its import scale; a prefab as an
        // instance. @p position, when set, is where the new node stands in
        // @p parent's space. False, with a warning, for an asset that is
        // not placed so.
        bool place_asset(const std::string& path, runtime::node& parent, const core::math::vec3* position = nullptr);
        // Takes an asset dropped on the viewport: placed in the active
        // scene in front of the editor camera, or, for a scene, opened.
        void handle_viewport_drop(ImGuiID dockspace_id);

        // -- Projects window (projects_panel.cpp) ---------------------------

        void draw_projects_window();
        // Reads the recent list once and puts the opened project at its front.
        void load_recent_projects();
        // Opens the project @p file in a new editor once the scenes are saved or their changes dropped.
        void open_project(const std::filesystem::path& file);
        // Starts the editor again on @p file and quits this one; false, with the reason shown, when it could not.
        bool relaunch_on(const std::filesystem::path& file);
        // Makes the project the New fields describe from the template; its file, or nothing with the reason shown.
        std::optional<std::filesystem::path> create_project_from_fields();
        // With ALPHAENGINE_EDITOR_NEW_PROJECT set to a folder, makes the project "Rehearsal Game" in it on a fixed
        // frame (native with ALPHAENGINE_EDITOR_NEW_PROJECT_KIND=native, else scripted), logging an error when it
        // cannot, so a headless run makes a project the next runs build, run and open.
        void rehearse_new_project();

        // -- Project Settings window (project_settings_panel.cpp) ----------

        void draw_project_settings_window();
        // Reads the open project's file into the window's document and fields.
        void load_project_settings();

        // -- Build window (build_panel.cpp) ---------------------------------

        // -- Rebuilding game code (rebuild_panel.cpp, in the Build window) --

        // Starts rebuilding the open project's game module libraries, unless a rebuild is running.
        void start_rebuild();
        // Moves the running rebuild on, streams its output to the console with the diagnostics picked out, and
        // asks the application to reload the libraries once it succeeds.
        void update_rebuild();
        // The Build window's "Game code" section.
        void draw_rebuild_section();
        // With ALPHAENGINE_EDITOR_REBUILD_REHEARSAL set, rebuilds the game code on a fixed frame, to its end
        // (blocking the frame), and asks for the reload, so a headless run rebuilds and reloads a game's code.
        void rehearse_rebuild();

        void draw_build_window();
        // Starts building what the window names, unless a build is running.
        void start_build();
        // Moves the running build on and its log into the window's.
        void update_build();
        // With ALPHAENGINE_EDITOR_BUILD_REHEARSAL set to an output folder,
        // builds the opened project into it on a fixed frame, to its end
        // (blocking the frame), logging every line, and logs an error when
        // the build fails, so a headless run builds and packages the game.
        void rehearse_build();

        // -- Behaviour Tree panel (behavior_tree_panel.cpp) ------------------

        void draw_behavior_tree_window();
        // Reads the selected node's tree into the panel's view, from its instance, and with the rehearsal on
        // logs what changed since the last frame.
        void update_behavior_tree_view();
        // Shows the tree file @p path (a VFS path) in the panel, without an instance, until the panel follows
        // the selection again.
        void open_behavior_tree_asset(const std::string& path);
        // The tree view: a row per node, coloured by its last status, the active path highlighted.
        void draw_behavior_tree_rows(const behavior_tree_view& view);
        void draw_behavior_tree_row(const behavior_tree_view& view, std::size_t row);
        // The blackboard's keys and values, edited in @p board when non-null (while the game runs).
        void draw_behavior_tree_blackboard(const behavior_tree_view& view, runtime::ai::blackboard* board);
        // With ALPHAENGINE_EDITOR_BEHAVIOR_TREE_REHEARSAL set, opens the content's first tree file in the panel,
        // then presses Play on a fixed frame, selects the first node carrying a behaviour tree and shows its
        // tree, logging each change of its active path and blackboard, so a headless run shows the panel
        // following a tree as it runs.
        void rehearse_behavior_tree();

        // -- AI Debugger panel (ai_debugger_panel.cpp) -----------------------

        void draw_ai_debugger_window();
        // A line per recorded agent with its changes and events along the frames kept, scrubbed by dragging.
        void draw_ai_debugger_timeline(const runtime::ai::ai_recording& recording);
        // Draws the shown frame's navigation path and recorded shapes in the viewport.
        void draw_ai_debugger_shapes();
        // The engine's AI recorder, or null (a build without one).
        runtime::ai::ai_recorder* ai_recorder() const;
        // The recording the panel shows: the live one or the one read from a file; null for none.
        const runtime::ai::ai_recording* ai_debugger_recording() const;
        // The tree asset @p reference names, read once; null when it names none or cannot be read.
        const assets::behavior_tree* ai_debugger_tree(const std::string& reference);
        // The view of @p agent of @p recording on @p frame, its tree read from the asset it ran.
        std::optional<ai_frame_view>
        ai_debugger_view_of(const runtime::ai::ai_recording& recording, std::uint32_t agent, std::uint64_t frame);
        // Reads the recording file @p path and shows it; false, with the reason in the panel's message, when it
        // cannot.
        bool open_ai_recording(const std::string& path);
        // With ALPHAENGINE_EDITOR_AI_DEBUGGER_REHEARSAL set (to a file, or empty), presses Play on a fixed frame,
        // logs the guard's active path and blackboard mode on the frame it first sees the intruder, and a while
        // later scrubs the live recording back to that frame, and the recording written to the file and read
        // again, logging what each shows there and an error where it differs from what the game showed.
        void rehearse_ai_debugger();

        // -- Lighting panel (lighting_panel.cpp) -----------------------------

        void draw_lighting_window();
        // Starts a bake of the scene the panel names with its settings, once every pending asset is loaded;
        // false, with the reason in the panel's status, when it cannot start.
        bool start_lighting_bake();
        // Runs the bake a step, for a share of the frame, and reports how it ended once it has.
        void step_lighting_bake();
        // Stops the bake, writing nothing, and drops it: before the scene it bakes may go (an open, a new
        // scene, Play, a quit).
        void cancel_lighting_bake(const char* reason);
        // Cancels the bake as the editor shuts down, and fails a rehearsal the run ended before.
        void shutdown_lighting();
        // The scene the next bake bakes: the one the panel names, else the active scene; null when it has no
        // file to write the bake into.
        runtime::scene* lighting_bake_scene();
        // Draws every irradiance volume's box and the probes of the selected one (debug_visuals.cpp's pass).
        void draw_irradiance_volumes();
        // The gizmo over the selected node's irradiance volume box: moves the node and sizes the box.
        void draw_volume_gizmo(runtime::node& node,
                               const core::math::dvec3& eye,
                               const core::math::mat4& view,
                               const core::math::mat4& projection);
        // With ALPHAENGINE_EDITOR_LIGHTING_REHEARSAL set, starts a bake of the active scene on a fixed frame and
        // cancels it partway, checks that nothing was written, then bakes it to the end and checks that its
        // meshes and volumes took the new lighting in place, logging each step, so a headless run rebakes a
        // level from the editor.
        void rehearse_lighting();

        // -- Terrain panel (terrain_panel.cpp) ------------------------------

        void draw_terrain_window();
        // The selected node's terrain, or null.
        runtime::terrain_component* selected_terrain();
        // Whether the Terrain panel's brush has the viewport: it is on and the selected node has a terrain, so
        // the gizmo stands down.
        bool terrain_brush_active();
        // While the brush has the viewport, finds the terrain under the mouse, draws the brush's ring there and,
        // while the left button is held over the viewport, lays the stroke's dabs.
        void update_terrain_brush(ImGuiID dockspace_id);
        // Ends the stroke under way, recording what it changed as one command.
        void end_terrain_stroke();
        // Draws the brush's ring where it stands on the terrain (debug_visuals.cpp's pass).
        void draw_terrain_brush();
        // Writes the edited maps of every project scene's terrains back to their files, with the status in the
        // panel; false when one could not be written.
        bool save_terrain_maps();
        // With ALPHAENGINE_EDITOR_TERRAIN_REHEARSAL set, selects the first terrain on a fixed frame, raises it
        // under a ray from above with a stroke, undoes and redoes it, checking the height each time, and logs
        // each step, so a headless run sculpts a terrain through the panel's stroke and the history.
        void rehearse_terrain();

        // ui_designer_panel.cpp
        void draw_ui_designer_window();
        // Opens the UI document @p path (a VFS path) in the UI Designer and shows it.
        void open_ui_document(const std::string& path);
        // The designer's parts: its hierarchy (false once an edit changed the tree it walks), canvas, inspector and
        // styles.
        bool draw_ui_designer_hierarchy(const std::vector<rendering_engine::ui::widget>& widgets, widget_path& path);
        void draw_ui_designer_canvas();
        // The previews' screens (each a size, a scale and a safe area) and the locale their text is shown in.
        void draw_ui_designer_previews();
        // The animation timeline under the designer: its animations, their tracks and keys, events and playhead.
        void draw_ui_designer_animations();
        // Keys @p property of the selected widget at the playhead, as the canvas shows it now.
        void key_ui_designer_widget(const std::string& property);
        // The styles the canvas draws the document with, one per widget in paint order: the selection's forced
        // states, and the timeline's animation at its playhead while it previews it.
        std::vector<rendering_engine::ui::computed_style> ui_designer_canvas_styles();
        // Moves the selected key of the timeline's animation to @p time, from the track as the move found it.
        void move_ui_designer_key(float time);
        // What a save of the designer's document says: the file, and the live instances that took it in place.
        std::string saved_ui_document();
        // The view model the bindings' paths are picked from and checked against, and whose it is: a live
        // instance's while the game runs the document, else a sample of the type chosen, which it holds.
        struct ui_designer_model
        {
            const runtime::ui_view_model* model{nullptr};
            std::string source;
            bool live{false};
            std::optional<sample_model> sample;
        };
        ui_designer_model ui_designer_view_model();
        void draw_ui_designer_inspector();
        void draw_ui_designer_bindings();
        // The selected widget's kind's own fields (a value and range, a caption, a placeholder, items, an image)
        // and a label's text key with its text in a chosen locale; and its layout properties, its own declarations.
        void draw_ui_designer_widget_fields(rendering_engine::ui::widget& edited);
        void draw_ui_designer_layout(rendering_engine::ui::widget& edited);
        void draw_ui_designer_styles();
        // The document's stylesheets, its own rules and variables, and the selection's computed style with its
        // origins and the states forced on it.
        void draw_ui_designer_stylesheets();
        void draw_ui_designer_computed_style();
        // Reads the stylesheets the document lists again when the list changed, or always with @p force.
        void load_ui_designer_stylesheets(bool force);
        // With ALPHAENGINE_EDITOR_UI_STYLE_REHEARSAL set: opens AlphaSamples' widgets document, forces :hover on its
        // card, checks where its computed style comes from, adds a rule for the forced state and undoes it, checking
        // the preview each time.
        void rehearse_ui_styles();
        // Then adds a widget of every kind under the card and selects each in turn, lays the card out as a flex
        // column and gives a label a text key, checking its German text, and undoes it all.
        void rehearse_ui_inspector();
        // The UI style rehearsal's third part, on the frames after the inspector's: three previews side by side, the
        // card kept to a phone's safe area and a label's text shown in Arabic, checked and undone.
        void rehearse_ui_previews(int step);
        // Its fourth part: presses Play, lists the running game's view model and checks the document's bindings
        // against it, saves an edit and checks that the live instances took it in place, then puts the file back.
        void rehearse_ui_bindings(int step);
        // Its fifth part: keys the card's opacity and translation on a new animation, previews it at a time and
        // checks the canvas's styles against the engine's sampling and the document's file, and undoes it.
        void rehearse_ui_animations(int step);

        // -- Visual Script panel (visual_script_panel.cpp) ------------------

        void draw_visual_script_window();
        // Opens the visual script @p path (a VFS path) in the panel and shows it.
        void open_visual_script(const std::string& path);
        void draw_visual_script_toolbar();
        void draw_visual_script_canvas();
        void draw_visual_script_inspector();
        void draw_visual_script_variables();
        // Checks the graph with the generator when it changed since the last check.
        void check_visual_script();
        // Follows the visual script of the node selected in the Hierarchy: opens its file when the panel's graph is
        // not it (and is not dirty) and reads its instance's record of the nodes it ran.
        void follow_visual_script();
        // With ALPHAENGINE_EDITOR_VISUAL_SCRIPT_REHEARSAL set to a node's name, opens that node's visual script,
        // presses Play on a fixed frame, follows the node and logs the nodes its graph runs, as the panel lights
        // them up, failing the run when its graph ran none of them, for the headless runs.
        void rehearse_visual_script();

        // -- State Tree panel (state_tree_panel.cpp) -------------------------

        void draw_state_tree_window();
        // Opens the state tree @p path (a VFS path) in the panel and shows it.
        void open_state_tree(const std::string& path);
        void draw_state_tree_toolbar();
        void draw_state_tree_states();
        void draw_state_tree_inspector();
        void draw_state_tree_tree_settings();
        void draw_state_tree_live();
        // Parses the tree when it changed since the last check.
        void check_state_tree();
        // Follows the selected node's state tree: its file opened in edit mode, its instance read while playing.
        void follow_state_tree();
        // With ALPHAENGINE_EDITOR_STATE_TREE_REHEARSAL set to a file: authors a three-state tree from an empty one,
        // undoes and redoes each edit, saves it to the file, gives it to a node of its own in the active scene and
        // plays it, failing the run unless the panel shows the active state change through each of its states.
        void rehearse_state_tree();

        // -- Rig Graph panel (rig_graph_panel.cpp) -----------------------------
        // Edits a rig graph and previews it on the selected character.
        void draw_rig_graph_window();
        // Opens the rig graph @p path (a VFS path) in the panel and shows it.
        void open_rig_graph(const std::string& path);
        void draw_rig_graph_toolbar();
        void draw_rig_graph_nodes();
        void draw_rig_graph_inspector();
        void draw_rig_graph_inputs();
        void draw_rig_graph_preview();
        // The parser's verdict on the document's revision, kept until it changes.
        void check_rig_graph();
        // Runs the rig as edited on the animator of the selected node, or the first below it, while the game plays,
        // and drives the inputs the panel drives; ends the preview when it can run on none.
        void update_rig_graph_preview();
        // Gives the animator the preview ran on back the rig it had.
        void end_rig_graph_preview();
        // With ALPHAENGINE_EDITOR_RIG_GRAPH_REHEARSAL set to a file: opens AlphaSamples' pointer rig, edits a node,
        // undoes and redoes it, saves it to the file and checks it reopens unchanged, then presses Play and previews
        // it on the robot, checking that the robot's animator runs the edited rig and gets its own back after.
        void rehearse_rig_graph();

        // -- Sound panel (sound_panel.cpp) -----------------------------------

        void draw_sound_window();
        // Opens the sound container @p path (a VFS path) in the panel and shows it.
        void open_sound(const std::string& path);
        void draw_sound_toolbar();
        void draw_sound_tree();
        void draw_sound_inspector();
        void draw_sound_audition();
        // Parses the container when it changed since the last check.
        void check_sound();
        // Plays the container as edited through the engine's sound player, with the panel's parameters and switches.
        void start_sound_audition();
        void stop_sound_audition();
        bool sound_auditioning() const;
        // With ALPHAENGINE_EDITOR_SOUND_REHEARSAL set to a file: authors a sound from a new one, undoes and redoes
        // each edit, saves it to the file and checks it reads back unchanged, then auditions it, moves a blend
        // parameter while it plays and stops it.
        void rehearse_sound();

        // -- Audio Graph panel (audio_graph_panel.cpp) -----------------------

        void draw_audio_graph_window();
        // Opens the audio graph @p path (a VFS path) in the panel and shows it.
        void open_audio_graph(const std::string& path);
        void draw_audio_graph_toolbar();
        void draw_audio_graph_canvas();
        void draw_audio_graph_inspector();
        void draw_audio_graph_audition();
        // Compiles the graph when it changed since the last check.
        void check_audio_graph();
        // Plays the graph as edited through the engine's mixer, with the panel's parameter values.
        void start_audio_graph_audition();
        void stop_audio_graph_audition();
        bool audio_graph_auditioning() const;
        // Moves the parameter @p name of the voice auditioned, or fires its trigger @p name; false when it has none.
        bool set_audio_graph_parameter(const std::string& name, float value);
        bool fire_audio_graph_trigger(const std::string& name);
        // With ALPHAENGINE_EDITOR_AUDIO_GRAPH_REHEARSAL set to a file: builds AlphaSamples' click from a new graph,
        // undoes and redoes each edit, shows a compile error on the node it names and undoes it, saves the graph to
        // the file and checks that it reads back unchanged, compiles and is the content's click, then auditions it,
        // moves its pitch and fires its click while it plays, and stops it.
        void rehearse_audio_graph();

        // -- Sequencer panel (sequencer_panel.cpp) ---------------------------

        void draw_sequencer_window();
        // Opens the sequence @p path (a VFS path) in the panel and shows it.
        void open_sequence(const std::string& path);
        void draw_sequencer_toolbar();
        void draw_sequencer_transport();
        void draw_sequencer_timeline();
        void draw_sequencer_inspector();
        // Parses the sequence when it changed since the last check.
        void check_sequence();
        // The node the sequence is posed and keyed from: the player followed, or a node of the edited scenes one
        // of its tracks names; null when there is none.
        runtime::node* sequence_anchor();
        // Follows the sequence player of the selection, or of the playing copy, opening its sequence.
        void follow_sequence_player();
        // Poses the edited scenes at the panel's time when it or the sequence changed (edit mode, preview on).
        void pose_sequence_preview();
        // Puts the nodes the preview posed back as they were; before Play, a save or a new sequence.
        void end_sequence_preview();
        // Records the selected node's local transform at the panel's time, in its transform track (made if needed).
        void key_sequence_selection();
        // With ALPHAENGINE_EDITOR_SEQUENCER_REHEARSAL set to a file, authors a cutscene in the panel on AlphaSamples'
        // cutscene project (a camera cut, a moving and a shown node, an event), scrubs it in edit mode, saves it to
        // the file, gives it to the scene's sequence player and presses Play, checking that it plays to its end in
        // the game, for the headless runs.
        void rehearse_sequencer();

        // -- Particle Effect panel (particle_effect_panel.cpp) ---------------

        void draw_particle_effect_window();
        // Opens the particle effect @p path (a VFS path) in the panel and shows it.
        void open_particle_effect(const std::string& path);
        void draw_particle_effect_toolbar();
        void draw_particle_effect_list();
        void draw_particle_emitter_inspector();
        void draw_particle_effect_preview();
        // Parses the effect when it changed since the last check, and applies it to the scenes' nodes playing its
        // file when that is on.
        void check_particle_effect();
        // Builds the preview's stage while the panel is shown, gives its node the effect as it parses once no
        // widget is held, and moves the effect on by real time while the game's clock does not; releases the stage
        // once the panel is hidden.
        void update_particle_effect_preview();
        void release_particle_effect_preview();
        // With ALPHAENGINE_EDITOR_PARTICLE_REHEARSAL set to a directory, rebuilds every particle effect of the
        // content in the panel from an empty one, saves each to the directory, checks that it reads back as the
        // effect it was rebuilt from and that the preview plays it, for the headless runs.
        void rehearse_particle_effect();

        // -- Material Graph panel (material_graph_panel.cpp) ----------------

        void draw_material_graph_window();
        // Opens the material graph @p path (a VFS path) in the Material Graph panel and shows it.
        void open_material_graph(const std::string& path);
        // The panel's parts: its toolbar, the node canvas, the selected node's fields and the preview.
        void draw_material_graph_toolbar();
        void draw_material_graph_canvas();
        void draw_material_graph_inspector();
        void draw_material_graph_preview();
        // Checks the graph again when it changed since it was last checked.
        void check_material_graph();
        // Writes the graph for the preview when it changed and generates, registers it, and builds and keeps the
        // preview's stages, while the panel is shown; releases them once it is not.
        void update_material_graph_preview();
        // Destroys the preview's stages and drops its materials.
        void release_material_graph_preview();
        // With ALPHAENGINE_EDITOR_MATERIAL_GRAPH_REHEARSAL set to a file, builds the standard material as a graph
        // from an empty one, previews it beside a standard material, edits a default and back, compares the two
        // pictures, and saves the graph to the file, logging an error at any step that fails, so a headless run
        // builds, previews and saves a graph.
        void rehearse_material_graph();

        // -- Play mode (play.cpp) -------------------------------------------

        // Play / Stop, Pause / Resume and Step, in the main menu bar.
        void draw_play_controls();
        // Plays the edited scenes as copies, through the game's cameras.
        void start_play();
        // Goes back to the edited scenes as they were before Play.
        void stop_play();
        // With ALPHAENGINE_EDITOR_PLAY_REHEARSAL set, presses Play, Pause,
        // Step, Resume and Stop on fixed frames, twice over, so a headless
        // smoke run goes through play mode.
        void rehearse_play();
        bool playing() const noexcept
        {
            return m_play.playing();
        }
        // Whether the game runs (plays or is paused) rather than being held for editing: the standalone editor's
        // play session, or the game under the overlay.
        bool game_running() const noexcept
        {
            return m_context != nullptr && m_context->get_play_mode() != runtime::play_mode::edit;
        }
        // The history of the edited scenes, the one saving marks: set aside
        // while playing.
        command_stack& document_history() noexcept
        {
            return playing() ? m_edit_history : m_edits.history;
        }

        // -- Undo (edits.cpp) -----------------------------------------------

        // The Edit menu's items: undo and redo, with what they would do.
        void draw_edit_menu_items();
        // Ctrl+Z, Ctrl+Y / Ctrl+Shift+Z and Delete, while no text field
        // takes the keys.
        void handle_edit_shortcuts();
        // Called by a panel with an undo history of its own while it is drawn: when its window has the focus, the
        // next handle_edit_shortcuts leaves Ctrl+Z, Ctrl+Y and Delete to it (the panels are drawn after the
        // shortcuts are handled, so the claim made on one frame holds on the next).
        void claim_edit_shortcuts();
        // Notes that @p node's pose is about to change, so the edit in
        // progress starts from @p before.
        void note_pose_edit(runtime::node& node, const node_pose& before);
        // Notes that a field of @p node changed from @p before to @p after
        // (written already); one edit until no widget is active.
        void note_property_edit(runtime::node& node,
                                const property_target& target,
                                const runtime::field_value& before,
                                const runtime::field_value& after);
        // Records the edits in progress as commands once no widget or gizmo
        // is active; with @p force, at once, as before anything acts on the
        // scenes or saves them: the nodes hidden in the viewport get their
        // own active flags back then, until the frame ends.
        void commit_edits(bool force);
        // Executes @p edit through the history, after the edits in progress.
        void execute(std::unique_ptr<command> edit);
        void undo();
        void redo();
        // Deletes @p node through the history (into the trash).
        void delete_node(runtime::node& node);
        // Creates a node under @p parent through the history and selects it.
        void create_node(runtime::node& parent);
        // True when structural edits can be undone: the trash exists.
        bool can_edit_structure() const noexcept;
        // The prefab workflow, through the history (prefab_edits.hpp): ask
        // for the file to make @p node a prefab in, apply or revert the
        // instance @p root, place an instance of @p reference in the active
        // scene.
        void request_make_prefab(runtime::node& node);
        void apply_prefab_instance(runtime::node& root);
        void revert_prefab_instance(runtime::node& root);
        void place_prefab_instance(const std::string& reference);
        // The prefab menu items for @p node: make, and for an instance apply and revert.
        void draw_prefab_menu_items(runtime::node& node);

        // -- Panels, one file each ----------------------------------------

        // fps_overlay.cpp
        void draw_fps_overlay();
        // A toggle per optional panel, for the overlay's context menu and
        // the standalone editor's View menu.
        void draw_panel_menu_items();

        // hierarchy_panel.cpp
        void draw_node_row(runtime::node& node);
        void draw_node_drag_and_drop(runtime::node& node);
        void draw_node_context_menu(runtime::node& node);
        void draw_save_button(runtime::scene& scene, std::string_view name);
        void draw_hierarchy_window();

        // inspector_panel.cpp
        void draw_inspector_window();
        // The selected node's scatter component's bake state, Bake and Clear bake (scatter_bake.hpp).
        void draw_scatter_bake(runtime::node& node);

        // gizmo.cpp
        void draw_gizmo_controls();
        void handle_gizmo_shortcuts();
        void draw_gizmo(ImGuiID dockspace_id);

        // console_panel.cpp
        void draw_console_window();

        // render_targets_panel.cpp
        void draw_render_targets_window();

        // profiler_panel.cpp
        void draw_profiler_window();

        // timeline_panel.cpp
        void draw_timeline_window();

        // scene_panel.cpp
        void draw_scene_window();

        // memory_panel.cpp
        void draw_memory_window();

        // derived_data_panel.cpp
        void draw_derived_data_window();
        // With ALPHAENGINE_EDITOR_DERIVED_DATA_REHEARSAL set: shows the panel, then logs what it shows and fails the
        // run when there is no cache or the project's loads made no lookup.
        void rehearse_derived_data();

        // world_panel.cpp
        void draw_world_window();
        // The data layers of the world shown, @p streamed when that is the one streaming: their list, with its edits
        // in the standalone editor while nothing plays.
        void draw_world_layers(const assets::world_layout* streamed);
        // The table of @p layers, whose objects are in the open scene @p objects, or null. Returns the edit made.
        std::unique_ptr<command> draw_layer_table(const std::shared_ptr<world_layers>& layers, runtime::scene* objects);
        // What is said and offered under the table: the selection, the layers objects name that the world has not, a
        // new one. Returns the edit made.
        std::unique_ptr<command> draw_layer_notes(const std::shared_ptr<world_layers>& layers, runtime::scene* objects);
        // Asks before a layer with objects in it is removed. Returns the edit made.
        std::unique_ptr<command> draw_layer_removal(const std::shared_ptr<world_layers>& layers,
                                                    runtime::scene* objects);
        // The open scene holding the objects of the world of @p layers; null for none.
        runtime::scene* objects_scene_of(const world_layers& layers) const;
        // Hides the objects of the data layers hidden and those an HLOD is shown for, and no others: the last thing a
        // frame does to the scenes. What reads or edits them goes through commit_edits(true), which shows them first.
        void update_hidden_nodes();

        // hlod_preview_panel.cpp
        // The preview of a cell's HLOD in the World panel: the one shown or building, and what is offered for the
        // cell selected on the map.
        void draw_hlod_preview();
        void draw_hlod_offer(const map_cell& cell);
        // Has a job build the HLOD of @p cell from the open scene of its objects.
        void build_hlod_preview(const map_cell& cell);
        // Shows an HLOD once built and drops one whose cell has changed; before update_hidden_nodes.
        void update_hlod_preview();
        void draw_hlod(assets::cell_hlod hlod);
        // Destroys the node that draws the HLOD.
        void release_hlod();
        // The world file shown as it is edited, without its cells.
        assets::world_layout world_as_edited() const;
        // The open scene of the file @p path of the content; null for none.
        runtime::scene* open_scene_of(const std::string& path) const;

        // settings_panel.cpp
        void draw_settings_window();

        // post_panel.cpp
        void draw_post_window();

        // helpers_panel.cpp
        void draw_helpers_window();

        // debug_visuals.cpp
        void draw_debug_visuals();
        void draw_debug_text();

        // -- State --------------------------------------------------------

        // The engine init was handed; null before init.
        runtime::engine* m_engine{nullptr};
        // What the engine offers its tools: the overlay, the play mode and
        // the quit guard (runtime/tool.hpp).
        runtime::tool_context* m_context{nullptr};
        // Whether a panel with its own history had the focus on the last frame (claim_edit_shortcuts).
        bool m_edit_shortcuts_claimed{false};

        editor_mode m_mode;
        scene_view_state m_scene_view;
        edit_state m_edits;
        document_state m_document;
        play_session m_play;
        // The edit history, set aside while playing: edits made in play
        // go to a history of their own, dropped on Stop.
        command_stack m_edit_history;
        // Frames the play rehearsal has counted; -1 when it is off.
        int m_rehearsal_frame{-1};
        // Frames the asset rehearsal has counted; -1 when it is off.
        int m_asset_rehearsal_frame{-1};
        asset_browser_state m_assets;
        thumbnail_cache m_thumbnails;
        // The models placed in a scene, kept as long as the nodes spawned
        // from them may live.
        std::vector<std::shared_ptr<rendering_engine::gltf_model>> m_placed_models;
        // The textures the panels draw this frame, which the overlay
        // renderer keeps registered (and drops the rest) once they are built.
        std::vector<uint64_t> m_shown_textures;
        ui_designer_state m_ui_designer;
        behavior_tree_panel_state m_behavior_tree;
        ai_debugger_panel_state m_ai_debugger;
        lighting_panel_state m_lighting;
        terrain_panel_state m_terrain;
        material_graph_state m_material_graph;
        visual_script_state m_visual_script;
        sequencer_state m_sequencer;
        sound_panel_state m_sound;
        rig_graph_panel_state m_rig_graph;
        audio_graph_state m_audio_graph;
        particle_effect_state m_particle_effect;
        // Frames the material graph rehearsal has counted; -1 when it is off.
        int m_material_graph_rehearsal_frame{-1};
        build_window_state m_build;
        rebuild_state m_rebuild;
        // Frames the rebuild rehearsal has counted; -1 when it is off.
        int m_rebuild_rehearsal_frame{-1};
        projects_window_state m_projects;
        project_settings_state m_project_settings;
        // Frames the project rehearsal has counted; -1 when it is off.
        int m_project_rehearsal_frame{-1};
        // Frames the build rehearsal has counted; -1 when it is off.
        int m_build_rehearsal_frame{-1};

        // Set once init succeeds, so every entry point early-outs when
        // ImGui is not live.
        bool m_live{false};

        // The GPU backend's half of the overlay: it opens each frame,
        // registers the render-target viewer's textures and records the
        // draw data inside the debug pass (see renderer::set_overlay).
        // Live exactly while m_live is set.
        std::unique_ptr<rendering_engine::gpu::overlay_renderer> m_overlay;

        // Where ImGui persists window / dock layout (imgui.ini): the
        // per-user preference directory rather than beside the
        // executable, matching the shader cache's use of the same pref
        // path. ImGui stores io.IniFilename as a raw pointer rather than
        // copying it, so the backing string must outlive the context;
        // this object does.
        std::string m_ini_path;

        panel_visibility m_show;

        // The scene-graph node currently selected in the Hierarchy panel
        // and shown by the Inspector panel and the gizmo. Held by handle,
        // so a node destroyed since it was selected reads as no selection,
        // even when a later node reuses its slot or its address.
        runtime::node_handle m_selection;

        gizmo_state m_gizmo;
        console_state m_console;
        derived_data_state m_derived_data;
        world_panel_state m_world;
        hidden_nodes m_hidden_nodes;
        hlod_view_state m_hlod;
        state_tree_panel_state m_state_tree;
        inspector_state m_inspector;
        profiler_state m_profiler;
        timeline_state m_timeline;
        post_panel_state m_post;
        debug_visuals m_visuals;

        // The texture the Render Targets panel shows, as an index into
        // its slot list.
        int m_render_target_selected{0};
    };
} // namespace editor
