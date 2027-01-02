// SPDX-License-Identifier: GPL-3.0-or-later
#include "io/disc_path.hpp"
#include "test.hpp"

#include <filesystem>
#include <unistd.h>

using namespace kestrel;

static bool is(const std::string &path, const std::string &root, int playlist)
{
    auto d = parse_disc_path(path);
    return d && d->root == root && d->playlist == playlist;
}

TEST(disc_path_kinds)
{
    CHECK(is("/f/Alien/BDMV/index.bdmv", "/f/Alien", -1));
    CHECK(is("/f/Alien/BDMV/MovieObject.bdmv", "/f/Alien", -1));
    CHECK(is("/f/Alien/BDMV/", "/f/Alien", -1));
    CHECK(is("/f/Alien/bdmv/INDEX.BDMV", "/f/Alien", -1));
    CHECK(is("/f/Alien/BDMV/PLAYLIST/00800.mpls", "/f/Alien", 800));
    CHECK(is("/f/Alien.iso", "/f/Alien.iso", -1));
    CHECK(is("/f/Alien.ISO/BDMV/PLAYLIST/00012.mpls", "/f/Alien.ISO", 12));

    CHECK(!parse_disc_path("/f/Alien.mkv"));
    CHECK(!parse_disc_path("/f/Alien/BDMV/STREAM/00800.m2ts"));
    CHECK(!parse_disc_path("/f/Alien/PLAYLIST/00800.mpls"));
    CHECK(!parse_disc_path("/f/Alien/BDMV/PLAYLIST/x.mpls"));
    CHECK(!parse_disc_path("/f/Alien/BDMV/PLAYLIST/.mpls"));
    CHECK(!parse_disc_path(""));
    CHECK(!parse_disc_path("/"));
}

TEST(disc_path_folder)
{
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / ("kestrel-disc-" + std::to_string(::getpid()));
    fs::create_directories(dir / "Film" / "BDMV");
    fs::create_directories(dir / "Other");
    CHECK(is((dir / "Film").string(), (dir / "Film").string(), -1));
    CHECK(!parse_disc_path((dir / "Other").string()));
    fs::remove_all(dir);
}
