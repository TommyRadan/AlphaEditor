// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <editor/project_files.hpp>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <regex>
#include <system_error>
#include <utility>

#include <nlohmann/json.hpp>

#include <app/project.hpp>
#include <core/os/os.hpp>
#include <editor/build_plan.hpp>

namespace editor
{
    namespace
    {
        namespace fs = std::filesystem;

        std::optional<std::string> read_text(const fs::path& path)
        {
            std::ifstream stream{path, std::ios::binary};
            if (!stream)
            {
                return std::nullopt;
            }
            return std::string{std::istreambuf_iterator<char>{stream}, std::istreambuf_iterator<char>{}};
        }

        bool write_text(const fs::path& path, const std::string& text, std::string& error)
        {
            std::ofstream stream{path, std::ios::binary | std::ios::trunc};
            stream << text;
            if (!stream)
            {
                error = "cannot write " + core::os::path_to_utf8(path);
                return false;
            }
            return true;
        }

        // The absolute, normalised spelling of a project file, or of the project file in a directory.
        fs::path project_file(const fs::path& project)
        {
            std::error_code ignored;
            fs::path file = fs::is_directory(project, ignored) ? project / app::k_project_file_name : project;
            fs::path absolute = fs::absolute(file, ignored);
            return (absolute.empty() ? file : absolute).lexically_normal();
        }

        bool is_word_character(char character)
        {
            return std::isalnum(static_cast<unsigned char>(character)) != 0;
        }

        // The runs of letters and digits in @p name.
        std::vector<std::string> words(std::string_view name)
        {
            std::vector<std::string> result;
            std::string word;
            for (const char character : name)
            {
                if (is_word_character(character))
                {
                    word.push_back(character);
                }
                else if (!word.empty())
                {
                    result.push_back(std::move(word));
                    word.clear();
                }
            }
            if (!word.empty())
            {
                result.push_back(std::move(word));
            }
            return result;
        }

        // Copies the tree @p from to @p to, leaving out the entries of @p from's top level @p skip names.
        bool
        copy_tree(const fs::path& from, const fs::path& to, const std::vector<std::string>& skip, std::string& error)
        {
            std::error_code code;
            for (const fs::directory_entry& entry : fs::directory_iterator{from, code})
            {
                const std::string name = core::os::path_to_utf8(entry.path().filename());
                if (std::find(skip.begin(), skip.end(), name) != skip.end())
                {
                    continue;
                }
                fs::copy(entry.path(), to / entry.path().filename(), fs::copy_options::recursive, code);
                if (code)
                {
                    error = "cannot copy " + core::os::path_to_utf8(entry.path()) + ": " + code.message();
                    return false;
                }
            }
            if (code)
            {
                error = "cannot read the template " + core::os::path_to_utf8(from) + ": " + code.message();
                return false;
            }
            return true;
        }

        // The template's game target: the first argument of its alpha_add_game().
        std::optional<std::string> template_target(const std::string& cmake)
        {
            static const std::regex add_game{R"(alpha_add_game[ \t]*\([ \t\r\n]*([A-Za-z_][A-Za-z0-9_]*))"};
            std::smatch match;
            if (std::regex_search(cmake, match, add_game))
            {
                return match[1].str();
            }
            return std::nullopt;
        }

        // @p text with every whole-word @p from replaced by @p to.
        std::string replace_word(const std::string& text, const std::string& from, const std::string& to)
        {
            std::string result;
            std::size_t start = 0;
            for (std::size_t at = text.find(from); at != std::string::npos; at = text.find(from, at + from.size()))
            {
                const bool starts_word = at == 0 || (!is_word_character(text[at - 1]) && text[at - 1] != '_');
                const std::size_t end = at + from.size();
                const bool ends_word = end == text.size() || (!is_word_character(text[end]) && text[end] != '_');
                if (starts_word && ends_word)
                {
                    result.append(text, start, at - start);
                    result.append(to);
                    start = end;
                }
            }
            result.append(text, start, std::string::npos);
            return result;
        }
    } // namespace

    std::vector<fs::path> read_recent_projects(const fs::path& file)
    {
        std::vector<fs::path> projects;
        const std::optional<std::string> text = read_text(file);
        if (!text.has_value())
        {
            return projects;
        }
        const nlohmann::json document = nlohmann::json::parse(*text, nullptr, false);
        if (!document.is_object() || !document.contains("projects") || !document["projects"].is_array())
        {
            return projects;
        }
        for (const nlohmann::json& entry : document["projects"])
        {
            if (entry.is_string() && projects.size() < k_recent_project_limit)
            {
                projects.push_back(core::os::utf8_path(entry.get<std::string>()));
            }
        }
        return projects;
    }

    bool write_recent_projects(const fs::path& file, const std::vector<fs::path>& projects, std::string& error)
    {
        nlohmann::json list = nlohmann::json::array();
        for (const fs::path& project : projects)
        {
            list.push_back(core::os::path_to_utf8(project));
        }
        const nlohmann::json document{{"format", "alphaeditor.recent_projects"}, {"version", 1}, {"projects", list}};
        std::error_code code;
        if (file.has_parent_path())
        {
            fs::create_directories(file.parent_path(), code);
        }
        return write_text(file, document.dump(4) + "\n", error);
    }

    void remember_project(std::vector<fs::path>& projects, const fs::path& project)
    {
        const fs::path file = project_file(project);
        std::erase_if(projects, [&file](const fs::path& entry) { return project_file(entry) == file; });
        projects.insert(projects.begin(), file);
        if (projects.size() > k_recent_project_limit)
        {
            projects.resize(k_recent_project_limit);
        }
    }

    std::string project_directory_name(std::string_view name)
    {
        std::string result;
        for (const std::string& word : words(name))
        {
            if (!result.empty())
            {
                result.push_back('_');
            }
            for (const char character : word)
            {
                result.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(character))));
            }
        }
        return result;
    }

    std::string project_target_name(std::string_view name)
    {
        std::string result;
        for (std::string word : words(name))
        {
            word[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(word[0])));
            result += word;
        }
        if (!result.empty() && std::isdigit(static_cast<unsigned char>(result[0])) != 0)
        {
            result.insert(result.begin(), '_');
        }
        return result;
    }

    std::optional<fs::path> create_project(const new_project_request& request, std::string& error)
    {
        const std::string directory_name = project_directory_name(request.name);
        if (directory_name.empty())
        {
            error = "a project's name needs a letter or a digit";
            return std::nullopt;
        }
        const fs::path template_project = request.template_directory / app::k_project_file_name;
        const std::optional<std::string> project_text = read_text(template_project);
        if (!project_text.has_value())
        {
            error = "no project template at " + core::os::path_to_utf8(request.template_directory);
            return std::nullopt;
        }
        nlohmann::ordered_json project = nlohmann::ordered_json::parse(*project_text, nullptr, false);
        if (!project.is_object())
        {
            error = "the template's project file is not a JSON object";
            return std::nullopt;
        }
        std::optional<std::string> cmake;
        std::optional<std::string> old_target;
        if (request.kind == project_kind::native)
        {
            cmake = read_text(request.template_directory / "CMakeLists.txt");
            old_target = cmake.has_value() ? template_target(*cmake) : std::nullopt;
            if (!old_target.has_value())
            {
                error = "the template has no CMake project that defines its game with alpha_add_game()";
                return std::nullopt;
            }
        }

        const fs::path directory = request.parent / directory_name;
        std::error_code code;
        if (fs::exists(directory, code))
        {
            error = core::os::path_to_utf8(directory) + " already exists";
            return std::nullopt;
        }
        fs::create_directories(directory, code);
        if (code)
        {
            error = "cannot create " + core::os::path_to_utf8(directory) + ": " + code.message();
            return std::nullopt;
        }

        // A scripted project is the template's content and project file alone; a native one all of it but the
        // build directories a template that was built in place may hold.
        const std::vector<std::string> skip =
            request.kind == project_kind::native
                ? std::vector<std::string>{"build", app::k_project_file_name}
                : std::vector<std::string>{
                      "build", "src", "CMakeLists.txt", "CMakeUserPresets.json", app::k_project_file_name};
        if (!copy_tree(request.template_directory, directory, skip, error))
        {
            return std::nullopt;
        }

        project["name"] = request.name;
        if (request.kind == project_kind::scripted)
        {
            project.erase("modules");
            project.erase("module_libraries");
        }
        if (!write_text(directory / app::k_project_file_name, project.dump(4) + "\n", error))
        {
            return std::nullopt;
        }
        if (cmake.has_value() && old_target.has_value())
        {
            const std::string target = project_target_name(request.name);
            if (!write_text(directory / "CMakeLists.txt", replace_word(*cmake, *old_target, target), error))
            {
                return std::nullopt;
            }
        }
        return project_file(directory);
    }

    std::string to_string(const engine_version& version)
    {
        return std::to_string(version.major) + "." + std::to_string(version.minor) + "." +
               std::to_string(version.patch);
    }

    std::optional<engine_version> parse_engine_version(std::string_view text)
    {
        static const std::regex form{R"(^([0-9]+)(?:\.([0-9]+))?(?:\.([0-9]+))?$)"};
        const std::string owned{text};
        std::smatch match;
        if (!std::regex_match(owned, match, form))
        {
            return std::nullopt;
        }
        const auto number = [&match](std::size_t index)
        { return match[index].matched ? std::stoi(match[index].str()) : 0; };
        return engine_version{number(1), number(2), number(3)};
    }

    std::optional<engine_version> read_engine_version(const fs::path& engine_directory)
    {
        static const std::regex declares{R"(project[ \t]*\([ \t\r\n]*AlphaEngine[ \t\r\n]+VERSION[ \t\r\n]+([0-9.]+))",
                                         std::regex::icase};
        const std::optional<std::string> text = read_text(engine_directory / "CMakeLists.txt");
        std::smatch match;
        if (!text.has_value() || !std::regex_search(*text, match, declares))
        {
            return std::nullopt;
        }
        return parse_engine_version(match[1].str());
    }

    project_engine find_project_engine(const fs::path& project_file)
    {
        project_engine engine;
        std::string ignored_error;
        const std::optional<app::project> project = app::read_project(project_file, ignored_error);
        if (!project.has_value() || (project->modules.empty() && project->module_libraries.empty()))
        {
            return engine;
        }
        engine.native = true;
        const std::optional<fs::path> cmake_project = find_cmake_project(project_file.parent_path());
        if (!cmake_project.has_value())
        {
            return engine;
        }
        engine.cmake_project = *cmake_project;
        std::error_code ignored;
        for (const fs::path& candidate : {*cmake_project / "alpha", cmake_project->parent_path() / "alpha"})
        {
            if (fs::is_regular_file(candidate / "CMakeLists.txt", ignored))
            {
                engine.engine_directory = candidate.lexically_normal();
                engine.pinned = read_engine_version(candidate);
                break;
            }
        }
        static const std::regex minimum{R"(MIN_VERSION[ \t\r\n]+([0-9.]+))"};
        const std::optional<std::string> cmake = read_text(*cmake_project / "CMakeLists.txt");
        std::smatch match;
        if (cmake.has_value() && std::regex_search(*cmake, match, minimum))
        {
            engine.minimum = parse_engine_version(match[1].str());
        }
        return engine;
    }

    engine_check check_project_engine(const project_engine& project, const engine_version& editor)
    {
        if (!project.native)
        {
            return {engine_compatibility::compatible, "a scripted game: it runs on the editor's player"};
        }
        if (project.cmake_project.empty())
        {
            return {engine_compatibility::no_cmake_project,
                    "the game names native modules, and no CMake project above it builds them"};
        }
        const engine_version engine = project.pinned.value_or(editor);
        if (project.minimum.has_value() && engine < *project.minimum)
        {
            return {engine_compatibility::older_than_minimum,
                    "the game needs AlphaEngine " + to_string(*project.minimum) + " or later, and builds against " +
                        to_string(engine)};
        }
        if (project.engine_directory.empty())
        {
            return {engine_compatibility::uses_editor_engine,
                    "the game has no engine of its own: it builds against the editor's, AlphaEngine " +
                        to_string(editor)};
        }
        if (!project.pinned.has_value())
        {
            return {engine_compatibility::different_version,
                    "the game's engine at " + core::os::path_to_utf8(project.engine_directory) +
                        " declares no version; the editor's is AlphaEngine " + to_string(editor)};
        }
        if (*project.pinned != editor)
        {
            return {engine_compatibility::different_version,
                    "the game pins AlphaEngine " + to_string(*project.pinned) + "; the editor's is " +
                        to_string(editor)};
        }
        return {engine_compatibility::compatible,
                "the game pins the editor's engine, AlphaEngine " + to_string(editor)};
    }

    std::string describe_skipped_modules(const std::vector<std::string>& skipped)
    {
        if (skipped.empty())
        {
            return {};
        }
        std::string names;
        for (const std::string& name : skipped)
        {
            if (!names.empty())
            {
                names += ", ";
            }
            names += name;
        }
        return "The editor does not hold this game's code, so its game modules " + names +
               " do not run here: its scenes, content and settings are edited as usual, and the Build window builds "
               "the game with them.";
    }

    process_command
    relaunch_command(const fs::path& executable, const std::vector<std::string>& arguments, const fs::path& project)
    {
        process_command command;
        command.program = executable;
        for (std::size_t index = 0; index < arguments.size(); ++index)
        {
            const std::string& argument = arguments[index];
            if (argument == "--project")
            {
                ++index;
                continue;
            }
            if (argument.starts_with("--project="))
            {
                continue;
            }
            command.arguments.push_back(argument);
        }
        command.arguments.emplace_back("--project");
        command.arguments.push_back(core::os::path_to_utf8(project));
        return command;
    }
} // namespace editor
