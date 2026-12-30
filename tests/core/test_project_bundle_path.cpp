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

TEST_CASE("external media paths name an ordinary local file", "[project][paths]") {
    for (const char* p : {"/library/samples/kick.wav", "/srv/audio/b c/\xC3\xA9t\xC3\xA9.flac", "C:\\Audio\\kick.wav",
                          "c:/Audio/kick.wav", "D:\\a/b\\c.wav", "/srv/time 12:30.wav", "/developer/x.wav",
                          "/a/..hidden/x.wav", "C:\\x~1.wav"}) {
        INFO(p);
        CHECK(validate_external_path(p) == PathError::none);
    }
    struct Case {
        std::string path;
        PathError expected;
    };
    const std::vector<Case> cases = {
        {"", PathError::empty},
        {"kick.wav", PathError::not_absolute},
        {"../../etc/passwd", PathError::not_absolute},
        {"samples/kick.wav", PathError::not_absolute},
        {"C:kick.wav", PathError::not_absolute},      // drive-relative
        {"C:", PathError::not_absolute},
        {"\\Windows\\x.wav", PathError::not_absolute}, // rooted on whatever drive is current
        {"\\??\\C:\\x.wav", PathError::not_absolute},
        {"1:\\x.wav", PathError::not_absolute},
        {"\\\\server\\share\\x.wav", PathError::network_path},
        {"//server/share/x.wav", PathError::network_path},
        {"\\\\?\\C:\\x.wav", PathError::network_path},
        {"\\\\.\\PhysicalDrive0", PathError::network_path},
        {"\\/server/x.wav", PathError::network_path},
        {"/dev/zero", PathError::device_path},
        {"/proc/self/mem", PathError::device_path},
        {"/sys/kernel/x", PathError::device_path},
        {"/DEV/zero", PathError::device_path}, // case-insensitive volumes
        {"/Proc/self/mem", PathError::device_path},
        {"/net/host/x.wav", PathError::network_path}, // automounter
        {"/Network/Servers/x.wav", PathError::network_path},
        {"/", PathError::empty_component},
        {"C:\\", PathError::empty_component},
        {"/a//b.wav", PathError::empty_component},
        {"/a/b/", PathError::empty_component},
        {"/a/../etc/passwd", PathError::dot_component},
        {"/a/./b.wav", PathError::dot_component},
        {"C:\\a\\..\\..\\b.wav", PathError::dot_component},
        {"/a\\..\\b.wav", PathError::dot_component}, // backslash separates on Windows
        {"/a/b\x01.wav", PathError::control_character},
        {"/a/\xFF.wav", PathError::invalid_utf8},
        {"C:\\a\\CON", PathError::reserved_name},
        {"/a/nul.wav", PathError::reserved_name},
        {"C:\\a\\b.wav:stream", PathError::forbidden_character},
        {"C:\\a\\b?.wav", PathError::forbidden_character},
        {"C:\\a\\b.wav.", PathError::trailing_dot_or_space},
        {"/a/" + std::string(256, 'x'), PathError::component_too_long},
    };
    for (const Case& c : cases) {
        INFO(c.path);
        CHECK(validate_external_path(c.path) == c.expected);
    }
}

TEST_CASE("an external path is resolved only in the form its system uses", "[project][paths]") {
    using S = ExternalPathStyle;
    struct Case {
        const char* path;
        PathError on_windows;
        PathError on_posix;
    };
    const Case cases[] = {
        {"C:\\Audio\\kick.wav", PathError::none, PathError::not_absolute}, // relative on POSIX
        {"c:/Audio/kick.wav", PathError::none, PathError::not_absolute},
        {"/srv/audio/kick.wav", PathError::not_absolute, PathError::none}, // current drive on Windows
        {"/Windows/x.wav", PathError::not_absolute, PathError::none},
        {"/a/b.wav:stream", PathError::not_absolute, PathError::none},     // a stream on Windows
        {"/a/b.wav.", PathError::not_absolute, PathError::none},           // another file on Windows
        {"/srv/time 12:30.wav", PathError::not_absolute, PathError::none},
        {"C:\\a\\b.wav:stream", PathError::forbidden_character, PathError::forbidden_character},
        {"/DEV/zero", PathError::device_path, PathError::device_path},     // portable checks first
        {"//server/x.wav", PathError::network_path, PathError::network_path},
    };
    for (const Case& c : cases) {
        INFO(c.path);
        CHECK(validate_external_path_on(c.path, S::windows) == c.on_windows);
        CHECK(validate_external_path_on(c.path, S::posix) == c.on_posix);
    }
    CHECK(validate_external_path_on(kNativeExternalPathStyle == S::windows ? "C:\\a.wav" : "/a.wav",
                                    kNativeExternalPathStyle) == PathError::none);
}

TEST_CASE("external path hints are relative and only climb at the start", "[project][paths]") {
    for (const char* p : {"", "kick.wav", "../samples/kick.wav", "../../a/b.wav", "samples/kick.wav"}) {
        INFO(p);
        CHECK(validate_path_hint(p) == PathError::none);
    }
    struct Case {
        std::string path;
        PathError expected;
    };
    const std::vector<Case> cases = {
        {"/etc/passwd", PathError::absolute},
        {"\\\\server\\share\\x.wav", PathError::absolute},
        {"C:\\x.wav", PathError::absolute},
        {"..", PathError::dot_component},
        {"../", PathError::empty_component},
        {"../../", PathError::empty_component},
        {"a/../../b.wav", PathError::dot_component},
        {"../a/./b.wav", PathError::dot_component},
        {"..\\b.wav", PathError::forbidden_character},
        {"../NUL", PathError::reserved_name},
    };
    for (const Case& c : cases) {
        INFO(c.path);
        CHECK(validate_path_hint(c.path) == c.expected);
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
