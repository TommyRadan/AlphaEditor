// SPDX-License-Identifier: MIT
// Copyright (c) 2015-2026 Tomislav Radanovic

#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

#include <assets/asset_database.hpp>
#include <core/guid.hpp>
#include <editor/asset_files.hpp>
#include <tests/support/test_support.hpp>

namespace
{
    void write_text(const std::filesystem::path& path, const std::string& text)
    {
        std::filesystem::create_directories(path.parent_path());
        std::ofstream out{path, std::ios::binary};
        out << text;
    }

    std::vector<std::string> names(const std::vector<editor::folder_entry>& entries)
    {
        std::vector<std::string> result;
        for (const editor::folder_entry& entry : entries)
        {
            result.push_back(entry.name);
        }
        return result;
    }

    // A content root with a script and a scene, scanned.
    struct content_fixture
    {
        content_fixture()
        {
            write_text(directory.path() / "content/scripts/spin.lua", "return {}\n");
            write_text(directory.path() / "content/scenes/level.scene.json", "{}\n");
            rescan();
        }

        void rescan()
        {
            const tests::scoped_log_level quiet{core::logging::verbosity::error};
            database.scan();
        }

        tests::temporary_directory directory;
        assets::asset_database database{directory.path() / "content"};
    };
} // namespace

TEST_CASE("asset files: a folder lists its folders, then its files, without the metas")
{
    content_fixture fixture;
    write_text(fixture.directory.path() / "content/scripts/b.lua", "return {}\n");
    fixture.rescan();
    CHECK(names(editor::list_folder(fixture.database, "")) == std::vector<std::string>{"scenes", "scripts"});
    const std::vector<editor::folder_entry> scripts = editor::list_folder(fixture.database, "scripts");
    CHECK(names(scripts) == std::vector<std::string>{"b.lua", "spin.lua"});
    CHECK(scripts[1].path == "scripts/spin.lua");
    CHECK(scripts[1].importer == "script");
    CHECK(editor::list_folder(fixture.database, "../").empty());
}

TEST_CASE("asset files: a renamed or moved asset keeps its GUID")
{
    content_fixture fixture;
    const core::guid spin = fixture.database.guid_of("scripts/spin.lua").value();
    std::string error;

    REQUIRE(editor::move_asset(fixture.database, "scripts/spin.lua", "scripts/rotate.lua", error));
    CHECK(fixture.database.guid_of("scripts/rotate.lua") == spin);
    CHECK(fixture.database.find("scripts/spin.lua") == nullptr);

    REQUIRE(editor::move_asset(fixture.database, "scripts/rotate.lua", "logic/rotate.lua", error));
    CHECK(fixture.database.path_of(spin) == std::optional<std::string>{"logic/rotate.lua"});

    // A whole folder moves with the metas inside it.
    REQUIRE(editor::move_asset(fixture.database, "logic", "gameplay", error));
    CHECK(fixture.database.path_of(spin) == std::optional<std::string>{"gameplay/rotate.lua"});

    CHECK_FALSE(editor::move_asset(fixture.database, "gameplay/rotate.lua", "scenes/level.scene.json", error));
    CHECK_FALSE(error.empty());
    CHECK_FALSE(editor::move_asset(fixture.database, "gameplay/rotate.lua", "../outside.lua", error));
    CHECK_FALSE(editor::move_asset(fixture.database, "nothing.lua", "something.lua", error));
}

TEST_CASE("asset files: a scene of one file per object moves with its object files")
{
    content_fixture fixture;
    const std::filesystem::path root = fixture.directory.path() / "content";
    const std::string object = "6ca1602902a7322edb2b85be293ae6a1.object.json";
    write_text(root / "scenes/forest.scene.json",
               "{\"format\": \"alphaengine.scene\", \"version\": 4, \"layout\": \"split\"}\n");
    write_text(root / "scenes/forest.objects" / object, "{}\n");
    fixture.rescan();
    const core::guid forest = fixture.database.guid_of("scenes/forest.scene.json").value();
    std::string error;

    REQUIRE(editor::move_asset(fixture.database, "scenes/forest.scene.json", "levels/woods.scene.json", error));
    CHECK(fixture.database.guid_of("levels/woods.scene.json") == forest);
    CHECK(std::filesystem::is_regular_file(root / "levels/woods.objects" / object));
    CHECK_FALSE(std::filesystem::exists(root / "scenes/forest.objects"));

    // A directory where its object files would go keeps the scene where it is.
    write_text(root / "levels/grove.objects/other.object.json", "{}\n");
    CHECK_FALSE(editor::move_asset(fixture.database, "levels/woods.scene.json", "levels/grove.scene.json", error));
    CHECK_FALSE(error.empty());
    CHECK(std::filesystem::is_regular_file(root / "levels/woods.scene.json"));
    CHECK(std::filesystem::is_regular_file(root / "levels/woods.objects" / object));

    // A scene of one file takes no directory of that name along.
    write_text(root / "scenes/level.objects/stray.txt", "stray\n");
    REQUIRE(editor::move_asset(fixture.database, "scenes/level.scene.json", "scenes/main.scene.json", error));
    CHECK(std::filesystem::is_regular_file(root / "scenes/level.objects/stray.txt"));
    CHECK_FALSE(std::filesystem::exists(root / "scenes/main.objects"));
}

TEST_CASE("asset files: an imported file is copied into the folder and given a GUID")
{
    content_fixture fixture;
    const std::filesystem::path outside = fixture.directory.path() / "downloads/wave.lua";
    write_text(outside, "return { speed = 2 }\n");
    std::string imported;
    std::string error;

    REQUIRE(editor::import_file(fixture.database, outside, "scripts", imported, error));
    CHECK(imported == "scripts/wave.lua");
    CHECK(fixture.database.guid_of("scripts/wave.lua").has_value());
    CHECK(std::filesystem::exists(outside));

    CHECK_FALSE(editor::import_file(fixture.database, outside, "scripts", imported, error));
    CHECK_FALSE(editor::import_file(fixture.database, outside / "missing", "scripts", imported, error));
}

TEST_CASE("asset files: a new folder is made once, under the root only")
{
    content_fixture fixture;
    std::string error;
    CHECK(editor::create_folder(fixture.database, "textures/props", error));
    CHECK(std::filesystem::is_directory(fixture.directory.path() / "content/textures/props"));
    CHECK_FALSE(editor::create_folder(fixture.database, "textures/props", error));
    CHECK_FALSE(editor::create_folder(fixture.database, "../escape", error));
}
