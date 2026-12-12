// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The self-updater's parts that do not need the network: SHA-256, the SHA256SUMS and release-answer readers, the package name, and (POSIX)
// the install script, run for real on a pretend installed copy.
#include "updater.h"
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

namespace fs = std::filesystem;
using namespace kaalapp::update;

static std::string slurp(const fs::path& p) { std::ifstream f(p); std::stringstream b; b << f.rdbuf(); return b.str(); }

int main() {
    int fails = 0;
    {   // FIPS 180-4 test vectors, and one across several blocks
        CHECK(sha256(nullptr, 0) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
        const std::string abc = "abc";
        CHECK(sha256((const uint8_t*)abc.data(), abc.size()) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
        const std::string two = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
        CHECK(sha256((const uint8_t*)two.data(), two.size()) == "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
        const std::string mil(1000000, 'a');
        CHECK(sha256((const uint8_t*)mil.data(), mil.size()) == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
        const fs::path f = fs::temp_directory_path() / "kaal_updater_sha.bin";
        { std::ofstream o(f, std::ios::binary); o << mil; }
        CHECK(sha256File(f.string()) == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
        fs::remove(f);
        CHECK(sha256File((fs::temp_directory_path() / "kaal_updater_none.bin").string()).empty());
    }
    {   // SHA256SUMS as the release has it (two spaces; a "*" binary mark and CRLF also read)
        const std::string h1(64, 'a'), h2 = std::string(63, 'B') + "C";
        const std::string sums = h1 + "  onair-kaal-1.8-linux-x86_64.tar.gz\n" + h2 + " *onair-kaal-1.8-macos-arm64.zip\r\n";
        CHECK(sumFor(sums, "onair-kaal-1.8-linux-x86_64.tar.gz") == h1);
        CHECK(sumFor(sums, "onair-kaal-1.8-macos-arm64.zip") == std::string(63, 'b') + "c");
        CHECK(sumFor(sums, "onair-kaal-1.8-windows-x86_64.zip").empty());
        CHECK(sumFor("not a sums file", "x").empty());
    }
    {   // the size of one asset in GitHub's answer, not a neighbour's
        const std::string j = R"({"tag_name":"v1.8","assets":[{"name":"onair-kaal-1.8-linux-x86_64.tar.gz","size":3709964,"x":1},)"
                              R"({"name": "onair-kaal-1.8-macos-arm64.zip", "label": null, "size": 3380717}]})";
        CHECK(assetSize(j, "onair-kaal-1.8-linux-x86_64.tar.gz") == 3709964);
        CHECK(assetSize(j, "onair-kaal-1.8-macos-arm64.zip") == 3380717);
        CHECK(assetSize(j, "onair-kaal-1.8-windows-x86_64.zip") == -1);
    }
    {   // the package for this system is one the release ships
        const std::string a = assetName("1.8");
        CHECK(a.rfind("onair-kaal-1.8-", 0) == 0);
        CHECK(a == "onair-kaal-1.8-linux-x86_64.tar.gz" || a == "onair-kaal-1.8-macos-arm64.zip" || a == "onair-kaal-1.8-windows-x86_64.zip");
    }
    CHECK(installTarget().empty());   // this test runs from a build folder (and on macOS outside an app bundle): it must never replace itself
#ifndef _WIN32
    {   // the install script: waits for the old program, swaps the copies (a name with a space and a quote), starts the new one
        const fs::path d = fs::temp_directory_path() / "kaal updater 'test";
        fs::remove_all(d);
        const fs::path old = d / "OnAir KAAL.app", fresh = d / "stage" / "new" / "OnAir KAAL.app";
        fs::create_directories(old / "Contents");
        fs::create_directories(fresh / "Contents");
        { std::ofstream(old / "Contents" / "v") << "old"; std::ofstream(fresh / "Contents" / "v") << "new"; }
        const fs::path started = d / "started";
        const std::string s = installScript(old.string(), fresh.string(), 999999, "touch \"$T/../started\"");   // no such process: no wait
        const fs::path sh = d / "install.sh";
        { std::ofstream(sh) << s; }
        std::system(("/bin/sh \"" + sh.string() + "\"").c_str());
        CHECK(slurp(old / "Contents" / "v") == "new");
        CHECK(!fs::exists(fs::path(old.string() + ".old")));
        CHECK(!fs::exists(fresh));
        CHECK(fs::exists(started));
        // a new copy that is missing: the old one stays where it was
        std::system(("/bin/sh \"" + sh.string() + "\"").c_str());
        CHECK(slurp(old / "Contents" / "v") == "new");
        fs::remove_all(d);
    }
#endif
    if (fails) { std::fprintf(stderr, "%d failures\n", fails); return 1; }
    std::printf("kaalapp updater: all passed\n");
    return 0;
}
