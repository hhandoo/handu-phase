// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Tests for bundle path rules: every spelling that could reach outside the project folder, or
// that names something different on another operating system, is rejected.

#include "hp/project/bundle_path.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

using namespace hp::project;

TEST_CASE("ordinary bundle paths are accepted", "[project][paths]") {
    for (const char* p : {"project.hdp.json", "media/recorded/take 1.wav", "state/abc.bin", ".lock",
                          "media/imported/\xC3\xA9t\xC3\xA9.flac", "a/b/c/d/e/f", "media/con-cert.wav",
                          "media/console.wav", "media/COM10", "media/my~file.wav", "media/x~1y.wav",
                          "media/..hidden", "media/a.b.c"}) {
        INFO(p);
        CHECK(validate_bundle_path(p) == PathError::none);
    }
}

TEST_CASE("path traversal and absolute forms are rejected", "[project][paths]") {
    struct Case {
        std::string path;
        PathError expected;
    };
    const std::vector<Case> cases = {
        {"", PathError::empty},
        {"..", PathError::dot_component},
        {".", PathError::dot_component},
        {"../project.hdp.json", PathError::dot_component},
        {"media/../../x", PathError::dot_component},
        {"media/./x", PathError::dot_component},
        {"media/..", PathError::dot_component},
        {"/etc/passwd", PathError::absolute},
        {"\\Windows", PathError::absolute},
        {"\\\\server\\share\\x", PathError::absolute},
        {"\\\\?\\C:\\x", PathError::absolute},
        {"C:/x", PathError::absolute},
        {"C:x", PathError::absolute},
        {"c:", PathError::absolute},
        {"media\\..\\x", PathError::forbidden_character},
        {"media/x:stream", PathError::forbidden_character},
        {"media/x::$DATA", PathError::forbidden_character},
        {"media//x", PathError::empty_component},
        {"media/", PathError::empty_component},
        {"media/x/", PathError::empty_component},
        {"media/x.", PathError::trailing_dot_or_space},
        {"media/x ", PathError::trailing_dot_or_space},
        {"media/.. ", PathError::trailing_dot_or_space},
        {"media/...", PathError::trailing_dot_or_space},
        {"media/ x", PathError::leading_space},
        {std::string("media/a\0b", 9), PathError::control_character},
        {"media/a\nb", PathError::control_character},
        {"media/a\x7f", PathError::control_character},
        {"media/\xC0\xAE\xC0\xAE/x", PathError::invalid_utf8}, // overlong ".."
        {"media/\xFF", PathError::invalid_utf8},
        {"media/a<b", PathError::forbidden_character},
        {"media/a>b", PathError::forbidden_character},
        {"media/a\"b", PathError::forbidden_character},
        {"media/a|b", PathError::forbidden_character},
        {"media/a?b", PathError::forbidden_character},
        {"media/a*b", PathError::forbidden_character},
        {std::string(1025, 'a'), PathError::too_long},
        {"media/" + std::string(256, 'a'), PathError::component_too_long},
    };
    for (const Case& c : cases) {
        INFO(c.path);
        CHECK(validate_bundle_path(c.path) == c.expected);
    }
}

TEST_CASE("Windows device names and short-name aliases are rejected on every system", "[project][paths]") {
    for (const char* p : {"CON", "con", "media/Con.wav", "media/PRN", "media/aux.txt", "nul", "NUL.tar.gz",
                          "media/COM1", "media/com9.wav", "media/LPT1", "media/lpt0", "media/COM\xC2\xB9",
                          "media/LPT\xC2\xB2.x", "media/COM\xC2\xB3", "media/CONIN$", "media/conout$.txt",
                          "media/CON .wav"}) {
        INFO(p);
        CHECK(validate_bundle_path(p) == PathError::reserved_name);
    }
    for (const char* p : {"PROGRA~1", "media/TAKE~12.WAV", "media/ABCDEF~1"}) {
        INFO(p);
        CHECK(validate_bundle_path(p) == PathError::short_name_alias);
    }
}

TEST_CASE("splitting and case-insensitive name sets", "[project][paths]") {
    const auto parts = split_bundle_path("media/recorded/take.wav");
    REQUIRE(parts.size() == 3);
    CHECK(parts[0] == "media");
    CHECK(parts[2] == "take.wav");
    CHECK(split_bundle_path("x").size() == 1);

    NameSet names;
    CHECK(names.insert("Take.wav"));
    CHECK_FALSE(names.insert("take.WAV"));
    CHECK(names.contains("TAKE.wav"));
    CHECK(names.unique("take.wav") == "take (2).wav");
    CHECK(names.insert("take (2).wav"));
    CHECK(names.unique("TAKE.WAV") == "TAKE (3).WAV");
    CHECK(names.unique("other.wav") == "other.wav");
    CHECK(names.unique(".lock") == ".lock");
    CHECK(validate_bundle_name("take (2).wav") == PathError::none);
    CHECK(validate_bundle_name("a/b") == PathError::forbidden_character);
}
