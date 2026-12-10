// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <editor/ui_view_models.hpp>

#include <algorithm>
#include <array>
#include <variant>

#include <runtime/components/ui_document_component.hpp>
#include <runtime/reflection.hpp>
#include <runtime/scene.hpp>
#include <runtime/scene_manager.hpp>
#include <runtime/ui_binding.hpp>

namespace editor
{
    namespace
    {
        namespace ui = rendering_engine::ui;

        std::string joined(std::string_view root, std::string_view name)
        {
            return root.empty() ? std::string{name} : std::string{root} + "." + std::string{name};
        }

        // What @p model holds at @p path: a value a binding reads, a collection, an object of fields, or nothing.
        std::optional<model_value>
        kind_at(const runtime::ui_view_model& model, std::string_view path, std::string* text)
        {
            if (const std::optional<runtime::ui_value> value = model.get(path))
            {
                if (text != nullptr)
                {
                    *text = runtime::ui_value_text(*value);
                }
                if (std::holds_alternative<bool>(*value))
                {
                    return model_value::flag;
                }
                if (std::holds_alternative<double>(*value))
                {
                    return model_value::number;
                }
                if (std::holds_alternative<std::string>(*value))
                {
                    return model_value::text;
                }
            }
            // A table a script holds counts its elements even when it has none, so a path that lists a named field
            // is an object, and one that counts its elements otherwise a collection.
            const std::vector<std::string> names = model.fields(path);
            const bool named = std::any_of(
                names.begin(),
                names.end(),
                [](const std::string& name)
                {
                    return name.empty() ||
                           !std::all_of(name.begin(), name.end(), [](char each) { return each >= '0' && each <= '9'; });
                });
            if (named)
            {
                return model_value::object;
            }
            if (model.count(path).has_value())
            {
                return model_value::collection;
            }
            return std::nullopt;
        }

        void list(const runtime::ui_view_model& model,
                  std::string_view root,
                  int depth,
                  int max_depth,
                  std::vector<model_field>& out)
        {
            for (const std::string& name : model.fields(root))
            {
                const std::string path = joined(root, name);
                std::string text;
                const std::optional<model_value> kind = kind_at(model, path, &text);
                if (!kind.has_value())
                {
                    continue;
                }
                const bool held =
                    *kind == model_value::flag || *kind == model_value::number || *kind == model_value::text;
                out.push_back(model_field{path, *kind, held ? text : std::string{}, depth});
                if (*kind == model_value::object && depth + 1 < max_depth)
                {
                    list(model, path, depth + 1, max_depth, out);
                }
            }
        }

        const char* kind_name(model_value kind)
        {
            switch (kind)
            {
            case model_value::flag:
                return "a flag";
            case model_value::number:
                return "a number";
            case model_value::text:
                return "text";
            case model_value::object:
                return "an object";
            case model_value::collection:
                return "a collection";
            }
            return "a value";
        }

        // Each binding of @p widgets and their children against @p model, a row's under @p scope (the element root, a
        // path ending in a dot); nothing is checked under an empty collection's rows.
        void check(const std::vector<ui::widget>& widgets,
                   const runtime::ui_view_model& model,
                   const std::optional<std::string>& scope,
                   std::vector<binding_problem>& out)
        {
            for (const ui::widget& entry : widgets)
            {
                std::optional<std::string> inner = scope;
                for (const ui::widget_binding& binding : entry.bindings)
                {
                    if (!scope.has_value())
                    {
                        continue;
                    }
                    const std::string path = *scope + binding.path;
                    const std::optional<model_value> kind = kind_at(model, path, nullptr);
                    if (!kind.has_value())
                    {
                        out.push_back(binding_problem{entry.name, binding.property, path, "the view model lacks it"});
                        if (binding.property == "items")
                        {
                            inner = std::nullopt;
                        }
                    }
                    else if (!property_accepts(binding.property, *kind))
                    {
                        if (binding.property == "items")
                        {
                            inner = std::nullopt;
                        }
                        out.push_back(binding_problem{entry.name,
                                                      binding.property,
                                                      path,
                                                      std::string{"it holds "} + kind_name(*kind) + ", which " +
                                                          binding.property + " does not take"});
                    }
                    else if (binding.property == "items")
                    {
                        const std::optional<std::size_t> count = model.count(path);
                        inner =
                            count.value_or(0) > 0 ? std::optional<std::string>{element_root(path) + "."} : std::nullopt;
                    }
                }
                check(entry.children, model, inner, out);
            }
        }
    } // namespace

    std::vector<model_field>
    list_model_fields(const runtime::ui_view_model& model, std::string_view root, int max_depth)
    {
        std::vector<model_field> out;
        list(model, root, 0, std::max(max_depth, 1), out);
        return out;
    }

    std::string element_root(std::string_view collection)
    {
        return std::string{collection} + ".1";
    }

    bool property_accepts(std::string_view property, model_value kind)
    {
        if (property == "items")
        {
            return kind == model_value::collection;
        }
        if (property == "text")
        {
            return kind == model_value::flag || kind == model_value::number || kind == model_value::text;
        }
        // The value, visible, disabled and class bindings take a number or a flag.
        return kind == model_value::flag || kind == model_value::number;
    }

    std::string binding_row_root(const ui::document& doc, const std::vector<std::size_t>& selection)
    {
        std::string root;
        const std::vector<ui::widget>* level = &doc.widgets;
        for (std::size_t depth = 0; depth + 1 < selection.size(); ++depth)
        {
            if (selection[depth] >= level->size())
            {
                break;
            }
            const ui::widget& ancestor = (*level)[selection[depth]];
            for (const ui::widget_binding& binding : ancestor.bindings)
            {
                if (binding.property == "items")
                {
                    root += binding.path;
                    root = element_root(root);
                    root += '.';
                }
            }
            level = &ancestor.children;
        }
        return root;
    }

    std::vector<model_field>
    binding_choices(const runtime::ui_view_model& model, std::string_view property, std::string_view row_root)
    {
        const std::string_view root = row_root.empty() ? row_root : row_root.substr(0, row_root.size() - 1);
        std::vector<model_field> out;
        for (model_field& field : list_model_fields(model, root))
        {
            if (property_accepts(property, field.kind) && field.path.size() > row_root.size())
            {
                field.path.erase(0, row_root.size());
                out.push_back(std::move(field));
            }
        }
        return out;
    }

    std::vector<binding_problem> binding_problems(const ui::document& doc, const runtime::ui_view_model& model)
    {
        std::vector<binding_problem> out;
        check(doc.widgets, model, std::string{}, out);
        return out;
    }

    std::vector<std::string> view_model_types(const runtime::type_registry& registry)
    {
        std::vector<std::string> out;
        for (const runtime::type_info* type : registry.types())
        {
            // The engine's own object types are parts of its components, which no game binds a document to.
            static constexpr std::array<std::string_view, 7> engine_parts{
                "basic", "eye", "eye_occlusion", "graph", "phong", "standard", "vehicle_axle"};
            const bool engine_part =
                std::find(engine_parts.begin(), engine_parts.end(), type->name) != engine_parts.end();
            if (type->category == runtime::type_category::object && type->create && !engine_part)
            {
                out.push_back(type->name);
            }
        }
        std::sort(out.begin(), out.end());
        return out;
    }

    std::optional<sample_model> make_sample_model(const runtime::type_registry& registry, std::string_view type_name)
    {
        const runtime::type_info* type = registry.find(type_name);
        if (type == nullptr || type->category != runtime::type_category::object || !type->create)
        {
            return std::nullopt;
        }
        sample_model out;
        out.object = type->create();
        if (out.object == nullptr)
        {
            return std::nullopt;
        }
        out.model = std::make_shared<runtime::reflected_view_model>(out.object.get(), *type);
        return out;
    }

    std::vector<runtime::ui_document_state*> live_documents(runtime::scene_manager& scenes, std::string_view source)
    {
        std::vector<runtime::ui_document_state*> out;
        for (std::size_t index = 0; index < scenes.scene_count(); ++index)
        {
            scenes.scene_at(index).each<runtime::ui_document_component>(
                [&out, source](runtime::node&, runtime::ui_document_component& component)
                {
                    for (const std::shared_ptr<runtime::ui_document_state>& state : component.documents)
                    {
                        if (state != nullptr && state->source == source)
                        {
                            out.push_back(state.get());
                        }
                    }
                });
        }
        return out;
    }
} // namespace editor
