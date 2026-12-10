// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

/**
 * @file ui_view_models.hpp
 * @brief What the UI Designer binds a document's widgets to: the fields of a
 *        view model listed to pick a binding's path from, the bindings whose
 *        path a model lacks or holds a value of the wrong kind, the
 *        registered object types a C++ game binds documents to, and the live
 *        instances of a document a save reloads.
 *
 * A view model lists its fields (@c runtime::ui_view_model::fields): a
 * reflected one those of its type, a Lua one those of its table. The
 * designer reads one of two: the model a live instance of the document is
 * bound to, while the game plays (the only way to read a Lua model, which a
 * script builds), or a sample of a registered object type, value-initialised
 * (@ref make_sample_model). A widget in a collection's rows (under a widget
 * that binds its @c items) binds paths into the row's element, so its
 * bindings are checked against the first element's fields.
 *
 * Device-free and ImGui-free, so the unit tests check it with no engine;
 * the UI Designer panel (@c ui_designer_panel.cpp) draws it.
 */

#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <rendering_engine/ui/document.hpp>

namespace runtime
{
    class ui_view_model;
    class reflected_view_model;
    struct type_registry;
    struct scene_manager;
    struct ui_document_state;
} // namespace runtime

namespace editor
{
    /** @brief What a view model holds at a path. */
    enum class model_value : std::uint8_t
    {
        flag,
        number,
        text,
        /** @brief An object of fields, walked into. */
        object,
        /** @brief Elements by number, which a list's or a container's rows show. */
        collection,
    };

    /** @brief A field of a view model as the designer lists it. */
    struct model_field
    {
        /** @brief Its dotted path from the root the listing started at. */
        std::string path;
        model_value kind{model_value::text};
        /** @brief Its value now, as text, for a flag, a number or text; empty otherwise. */
        std::string value;
        /** @brief How many objects deep it is, for the listing's indent. */
        int depth{0};
    };

    /**
     * @brief Every field of @p model under @p root (the whole model for an
     *        empty one), depth first, at most @p max_depth objects deep. A
     *        collection is listed, not its elements; @ref element_root names
     *        the root its rows bind into.
     */
    std::vector<model_field>
    list_model_fields(const runtime::ui_view_model& model, std::string_view root = {}, int max_depth = 4);

    /** @brief The root a row of the collection at @p collection binds into: its first element. */
    std::string element_root(std::string_view collection);

    /** @brief Whether a binding of @p property takes a field holding @p kind (a flag where a number goes, say). */
    bool property_accepts(std::string_view property, model_value kind);

    /**
     * @brief The root the widget at @p selection (child indices from the
     *        document's top level) binds its paths under: empty at the top
     *        level, else the element root of the collection its nearest
     *        ancestors' @c items bindings name, ending in a dot
     *        (@c "party.1."), each nested collection under the one above.
     */
    std::string binding_row_root(const rendering_engine::ui::document& doc, const std::vector<std::size_t>& selection);

    /**
     * @brief The fields of @p model a binding of @p property can name from
     *        a widget bound under @p row_root (@ref binding_row_root): those
     *        holding a value it takes, each path relative to the root, as
     *        the binding's path is written.
     */
    std::vector<model_field>
    binding_choices(const runtime::ui_view_model& model, std::string_view property, std::string_view row_root);

    /** @brief A binding whose path its model lacks, or whose value its property does not take. */
    struct binding_problem
    {
        std::string widget;
        std::string property;
        std::string path;
        /** @brief Why: "the view model lacks it" or "it holds <kind>, which <property> does not take". */
        std::string reason;
    };

    /**
     * @brief The bindings of @p doc that @p model would not apply: a path it
     *        lacks, or a value of a kind the property does not take. A
     *        widget under one that binds its @c items is checked against the
     *        collection's first element, and not at all while it is empty.
     */
    std::vector<binding_problem> binding_problems(const rendering_engine::ui::document& doc,
                                                  const runtime::ui_view_model& model);

    /**
     * @brief The names of the registered object types a game can make a view
     *        model over, sorted: those that can be made, but for the
     *        engine's own, which are parts of its components (the material
     *        descriptions a mesh's material is saved as, a vehicle's axle).
     */
    std::vector<std::string> view_model_types(const runtime::type_registry& registry);

    /** @brief A value-initialised object of a registered type and a view model over it. */
    struct sample_model
    {
        std::shared_ptr<void> object;
        std::shared_ptr<runtime::reflected_view_model> model;
    };

    /** @brief A sample of the object type @p type_name of @p registry; nothing when it names none that can be made. */
    std::optional<sample_model> make_sample_model(const runtime::type_registry& registry, std::string_view type_name);

    /**
     * @brief The live instances of the document read from @p source (a VFS
     *        path) in every scene of @p scenes, in scene order.
     */
    std::vector<runtime::ui_document_state*> live_documents(runtime::scene_manager& scenes, std::string_view source);
} // namespace editor
