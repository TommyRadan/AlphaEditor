// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <editor/ui_style_editing.hpp>

#include <algorithm>
#include <array>
#include <map>
#include <utility>

#include <core/os/os.hpp>
#include <core/vfs/vfs.hpp>

namespace editor
{
    namespace
    {
        namespace ui = rendering_engine::ui;

        // The properties a widget takes from its parent when nothing sets them on it.
        constexpr std::array<std::string_view, 9> k_inherited{"color",
                                                              "font",
                                                              "font-family",
                                                              "font-size",
                                                              "font-bold",
                                                              "font-italic",
                                                              "font-bold-italic",
                                                              "icon-atlas",
                                                              "visibility"};

        bool inherits(std::string_view property)
        {
            return std::find(k_inherited.begin(), k_inherited.end(), property) != k_inherited.end();
        }

        std::string trimmed(std::string_view text)
        {
            const std::size_t begin = text.find_first_not_of(" \t\r\n");
            if (begin == std::string_view::npos)
            {
                return {};
            }
            const std::size_t end = text.find_last_not_of(" \t\r\n");
            return std::string{text.substr(begin, end - begin + 1)};
        }

        // The widgets of a document in paint order (parents before their children, as the engine lists them),
        // with each one's parent and path.
        struct flat_widget
        {
            const ui::widget* entry{nullptr};
            std::size_t parent{ui::style_node::npos};
            std::vector<std::size_t> path;
        };

        void flatten(const std::vector<ui::widget>& widgets,
                     std::size_t parent,
                     std::vector<std::size_t>& path,
                     std::vector<flat_widget>& out)
        {
            for (std::size_t index = 0; index < widgets.size(); ++index)
            {
                path.push_back(index);
                const std::size_t self = out.size();
                out.push_back(flat_widget{&widgets[index], parent, path});
                flatten(widgets[index].children, self, path, out);
                path.pop_back();
            }
        }

        // What the cascade reads of each widget, kept alive while its style nodes point into it.
        struct cascade_input
        {
            std::vector<flat_widget> widgets;
            std::vector<std::vector<std::string>> classes;
            std::vector<std::vector<ui::declaration>> inlines;
            std::vector<ui::style_node> nodes;
        };

        cascade_input
        make_input(const ui::document& doc, const std::vector<std::size_t>& forced_path, ui::state_flags forced)
        {
            cascade_input input;
            std::vector<std::size_t> path;
            flatten(doc.widgets, ui::style_node::npos, path, input.widgets);
            input.classes.reserve(input.widgets.size());
            input.inlines.reserve(input.widgets.size());
            for (const flat_widget& each : input.widgets)
            {
                input.classes.push_back(ui::widget_classes(*each.entry));
                input.inlines.push_back(ui::inline_declarations(*each.entry));
            }
            input.nodes.reserve(input.widgets.size());
            for (std::size_t index = 0; index < input.widgets.size(); ++index)
            {
                const flat_widget& each = input.widgets[index];
                ui::style_node node;
                node.type = ui::kind_name(each.entry->kind);
                node.name = each.entry->name;
                node.classes = input.classes[index];
                node.states = each.path == forced_path ? forced : 0;
                node.inline_declarations = input.inlines[index];
                node.parent = each.parent;
                input.nodes.push_back(node);
            }
            return input;
        }

        // A sheet of the cascade, in order, with how the explanation names it.
        struct named_sheet
        {
            const ui::stylesheet* sheet{nullptr};
            std::string label;
            bool named_styles{false};
        };

        // Replaces each var(--name) or var(--name, fallback) of @p value by the variable's value, a few times over
        // so a variable naming another resolves too.
        std::string resolve_variables(std::string value, const std::map<std::string, std::string>& variables)
        {
            for (int pass = 0; pass < 8; ++pass)
            {
                const std::size_t at = value.find("var(");
                if (at == std::string::npos)
                {
                    break;
                }
                const std::size_t close = value.find(')', at);
                if (close == std::string::npos)
                {
                    break;
                }
                const std::string inside = value.substr(at + 4, close - at - 4);
                const std::size_t comma = inside.find(',');
                const std::string name = trimmed(inside.substr(0, comma));
                const auto found = variables.find(name);
                std::string replacement;
                if (found != variables.end())
                {
                    replacement = found->second;
                }
                else if (comma != std::string::npos)
                {
                    replacement = trimmed(inside.substr(comma + 1));
                }
                else
                {
                    break;
                }
                value.replace(at, close - at + 1, replacement);
            }
            return value;
        }

        // The declaration that wins @p property on the widget @p index among the rules of @p sheets, and its origin;
        // nothing when no rule sets it.
        struct winner
        {
            std::string value;
            std::string origin;
            std::array<int, 3> specificity{};
        };

        std::map<std::string, winner>
        rule_winners(const std::vector<named_sheet>& sheets, std::span<const ui::style_node> nodes, std::size_t index)
        {
            std::map<std::string, winner> won;
            for (const named_sheet& each : sheets)
            {
                if (each.sheet == nullptr)
                {
                    continue;
                }
                for (std::size_t rule = 0; rule < each.sheet->rules.size(); ++rule)
                {
                    const ui::style_rule& entry = each.sheet->rules[rule];
                    // The rule applies at the specificity of its most specific selector that matches.
                    std::optional<std::array<int, 3>> best;
                    for (const ui::selector& sel : entry.selectors)
                    {
                        if (ui::matches(sel, nodes, index) && (!best || sel.specificity() > *best))
                        {
                            best = sel.specificity();
                        }
                    }
                    if (!best)
                    {
                        continue;
                    }
                    std::string origin;
                    if (each.named_styles)
                    {
                        origin = "style '" + selectors_text(entry.selectors).substr(1) + "'";
                    }
                    else
                    {
                        origin = each.label + "rule " + std::to_string(rule + 1) + " (" +
                                 selectors_text(entry.selectors) + ")";
                    }
                    for (const ui::declaration& declaration : entry.declarations)
                    {
                        const auto current = won.find(declaration.property);
                        // Later rules win among equal specificity, so only a less specific earlier one loses.
                        if (current == won.end() || *best >= current->second.specificity)
                        {
                            won[declaration.property] = winner{declaration.value, origin, *best};
                        }
                    }
                }
            }
            return won;
        }

        std::string widget_label(const ui::widget& entry)
        {
            return entry.name.empty() ? std::string{ui::kind_name(entry.kind)} : entry.name;
        }
    } // namespace

    std::optional<std::vector<ui::selector>> parse_selectors(std::string_view text, std::string& error)
    {
        const std::string selector = trimmed(text);
        if (selector.empty())
        {
            error = "a rule needs a selector";
            return std::nullopt;
        }
        if (selector.find_first_of("{};") != std::string::npos)
        {
            error = "a selector holds no braces or semicolons";
            return std::nullopt;
        }
        std::string parse_error;
        std::optional<ui::stylesheet> sheet = ui::parse_stylesheet(selector + " {}", parse_error);
        if (!sheet.has_value() || sheet->rules.size() != 1)
        {
            error = parse_error.empty() ? "'" + selector + "' is not a selector" : parse_error;
            return std::nullopt;
        }
        return std::move(sheet->rules.front().selectors);
    }

    std::string selectors_text(std::span<const ui::selector> selectors)
    {
        ui::stylesheet sheet;
        sheet.rules.push_back(ui::style_rule{std::vector<ui::selector>{selectors.begin(), selectors.end()}, {}});
        const std::string text = ui::serialize_stylesheet(sheet);
        return trimmed(std::string_view{text}.substr(0, text.find('{')));
    }

    bool check_declaration(std::string_view property, std::string_view value, std::string& error)
    {
        const std::string name = trimmed(property);
        if (!ui::is_style_property(name))
        {
            error = "'" + name + "' is no property a stylesheet sets";
            return false;
        }
        if (trimmed(value).empty())
        {
            error = "'" + name + "' needs a value";
            return false;
        }
        std::string parse_error;
        if (!ui::parse_declarations(name + ": " + std::string{value}, parse_error).has_value())
        {
            error = parse_error;
            return false;
        }
        return true;
    }

    std::optional<std::size_t> add_rule(ui::stylesheet& sheet, std::string_view selector_text, std::string& error)
    {
        std::optional<std::vector<ui::selector>> selectors = parse_selectors(selector_text, error);
        if (!selectors.has_value())
        {
            return std::nullopt;
        }
        sheet.rules.push_back(ui::style_rule{std::move(*selectors), {}});
        return sheet.rules.size() - 1;
    }

    bool remove_rule(ui::stylesheet& sheet, std::size_t rule)
    {
        if (rule >= sheet.rules.size())
        {
            return false;
        }
        sheet.rules.erase(sheet.rules.begin() + static_cast<std::ptrdiff_t>(rule));
        return true;
    }

    bool move_rule(ui::stylesheet& sheet, std::size_t rule, std::size_t to)
    {
        if (rule >= sheet.rules.size() || to >= sheet.rules.size() || rule == to)
        {
            return false;
        }
        ui::style_rule moved = std::move(sheet.rules[rule]);
        sheet.rules.erase(sheet.rules.begin() + static_cast<std::ptrdiff_t>(rule));
        sheet.rules.insert(sheet.rules.begin() + static_cast<std::ptrdiff_t>(to), std::move(moved));
        return true;
    }

    bool set_rule_selectors(ui::stylesheet& sheet, std::size_t rule, std::string_view text, std::string& error)
    {
        if (rule >= sheet.rules.size())
        {
            error = "no such rule";
            return false;
        }
        std::optional<std::vector<ui::selector>> selectors = parse_selectors(text, error);
        if (!selectors.has_value())
        {
            return false;
        }
        sheet.rules[rule].selectors = std::move(*selectors);
        return true;
    }

    bool set_declaration(ui::stylesheet& sheet,
                         std::size_t rule,
                         std::size_t index,
                         std::string_view property,
                         std::string_view value,
                         std::string& error)
    {
        if (rule >= sheet.rules.size() || index > sheet.rules[rule].declarations.size())
        {
            error = "no such declaration";
            return false;
        }
        if (!check_declaration(property, value, error))
        {
            return false;
        }
        ui::declaration declaration{trimmed(property), trimmed(value)};
        std::vector<ui::declaration>& declarations = sheet.rules[rule].declarations;
        if (index == declarations.size())
        {
            declarations.push_back(std::move(declaration));
        }
        else
        {
            declarations[index] = std::move(declaration);
        }
        return true;
    }

    bool remove_declaration(ui::stylesheet& sheet, std::size_t rule, std::size_t index)
    {
        if (rule >= sheet.rules.size() || index >= sheet.rules[rule].declarations.size())
        {
            return false;
        }
        std::vector<ui::declaration>& declarations = sheet.rules[rule].declarations;
        declarations.erase(declarations.begin() + static_cast<std::ptrdiff_t>(index));
        return true;
    }

    bool set_variable(ui::stylesheet& sheet, std::string_view name, std::string_view value, std::string& error)
    {
        std::string key = trimmed(name);
        if (!key.starts_with("--"))
        {
            key = "--" + key;
        }
        if (key.size() <= 2 || key.find_first_of(" \t:;{}()") != std::string::npos)
        {
            error = "a variable is named --name, with no spaces or punctuation";
            return false;
        }
        const std::string text = trimmed(value);
        if (text.empty() || text.find_first_of(";{}") != std::string::npos)
        {
            error = "'" + key + "' needs a value";
            return false;
        }
        sheet.variables[key] = text;
        return true;
    }

    bool rename_variable(ui::stylesheet& sheet, std::string_view name, std::string_view to)
    {
        std::string target = trimmed(to);
        if (!target.starts_with("--"))
        {
            target = "--" + target;
        }
        const auto found = sheet.variables.find(std::string{name});
        if (found == sheet.variables.end() || target.size() <= 2 || sheet.variables.contains(target))
        {
            return false;
        }
        std::string value = std::move(found->second);
        sheet.variables.erase(found);
        sheet.variables[target] = std::move(value);
        return true;
    }

    bool remove_variable(ui::stylesheet& sheet, std::string_view name)
    {
        return sheet.variables.erase(std::string{name}) > 0;
    }

    std::vector<loaded_stylesheet> load_stylesheets(const ui::document& doc)
    {
        std::vector<loaded_stylesheet> loaded;
        for (const std::string& path : doc.stylesheets)
        {
            loaded_stylesheet entry;
            entry.path = path;
            std::string text;
            std::string read_error;
            if (!core::default_vfs().read_text_file(core::os::utf8_path(path), text, &read_error))
            {
                entry.error = "could not be read: " + read_error;
            }
            else
            {
                std::string parse_error;
                entry.sheet = ui::parse_stylesheet(text, parse_error);
                if (!entry.sheet.has_value())
                {
                    entry.error = parse_error;
                }
            }
            loaded.push_back(std::move(entry));
        }
        return loaded;
    }

    std::vector<style_explanation> explain_style(const ui::document& doc,
                                                 std::span<const loaded_stylesheet> sheets,
                                                 const std::vector<std::size_t>& path,
                                                 ui::state_flags forced)
    {
        const cascade_input input = make_input(doc, path, forced);
        const auto target = std::find_if(
            input.widgets.begin(), input.widgets.end(), [&path](const flat_widget& each) { return each.path == path; });
        if (path.empty() || target == input.widgets.end())
        {
            return {};
        }

        // The cascade's sheets in order, and the variables they define, later ones replacing earlier ones.
        const ui::stylesheet named = ui::named_style_rules(doc);
        std::vector<named_sheet> cascade{named_sheet{&named, {}, true}};
        std::map<std::string, std::string> variables = named.variables;
        for (const loaded_stylesheet& each : sheets)
        {
            if (each.sheet.has_value())
            {
                cascade.push_back(named_sheet{&*each.sheet, each.path + ", ", false});
                for (const auto& [name, value] : each.sheet->variables)
                {
                    variables[name] = value;
                }
            }
        }
        cascade.push_back(named_sheet{&doc.rules, {}, false});
        for (const auto& [name, value] : doc.rules.variables)
        {
            variables[name] = value;
        }

        // Each widget from the target up to the root: what its rules and its own declarations set.
        std::map<std::string, style_explanation> rows;
        std::size_t index = static_cast<std::size_t>(target - input.widgets.begin());
        bool own = true;
        while (index != ui::style_node::npos)
        {
            std::map<std::string, winner> won = rule_winners(cascade, input.nodes, index);
            for (const ui::declaration& declaration : input.inlines[index])
            {
                won[declaration.property] = winner{declaration.value, "the widget's own", {}};
            }
            for (auto& [property, entry] : won)
            {
                if (rows.contains(property) || (!own && !inherits(property)))
                {
                    continue;
                }
                const std::string origin =
                    own ? entry.origin
                        : "inherited from '" + widget_label(*input.widgets[index].entry) + "' (" + entry.origin + ")";
                rows[property] = style_explanation{property, resolve_variables(entry.value, variables), origin};
            }
            own = false;
            index = input.widgets[index].parent;
        }

        std::vector<style_explanation> explained;
        explained.reserve(rows.size());
        for (auto& [property, row] : rows)
        {
            explained.push_back(std::move(row));
        }
        return explained;
    }

    std::vector<ui::computed_style> preview_styles(const ui::document& doc,
                                                   std::span<const loaded_stylesheet> sheets,
                                                   const std::vector<std::size_t>& path,
                                                   ui::state_flags forced)
    {
        const cascade_input input = make_input(doc, path, forced);
        std::vector<const ui::stylesheet*> loaded;
        for (const loaded_stylesheet& each : sheets)
        {
            loaded.push_back(each.sheet.has_value() ? &*each.sheet : nullptr);
        }
        std::vector<ui::state_flags> states;
        states.reserve(input.nodes.size());
        for (const ui::style_node& node : input.nodes)
        {
            states.push_back(node.states);
        }
        ui::document_style_sources sources;
        sources.stylesheets = loaded;
        sources.states = states;
        return ui::style_document(doc, sources);
    }
} // namespace editor
