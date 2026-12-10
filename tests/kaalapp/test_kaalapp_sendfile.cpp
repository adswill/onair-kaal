// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// Sending a small file: names from the air are made harmless, only documents, a size limit.
#undef NDEBUG
#include "send_file.h"
#include <cassert>
#include <filesystem>
using namespace kaalapp;

int main() {
    assert(safeFileName("../../etc/passwd") == "passwd" && safeFileName("C:\\x\\a.pdf") == "a.pdf" && safeFileName("..") == "file");
    assert(safeFileName(".hidden.txt") == "hidden.txt" && safeFileName("a<b>|?.pdf") == "ab.pdf" && safeFileName(std::string("a\n\x01.txt")) == "a.txt");
    assert(safeFileName(std::string(200, 'x') + ".pdf").size() == 60);
    assert(documentFile("Programme.PDF") && documentFile("a.txt") && !documentFile("a.exe") && !documentFile("a.pdf.sh") && !documentFile("a.command") && !documentFile("pdf"));
    const auto p = (std::filesystem::temp_directory_path() / "kaal_send_test.txt").string();
    auto write = [&](size_t n) { FILE* f = std::fopen(p.c_str(), "wb"); for (size_t i = 0; i < n; i++) std::fputc('a', f); std::fclose(f); };
    KaalmFile k;
    std::string err;
    write(100); assert(readSendFile(p, k, err) && k.name == "kaal_send_test.txt" && k.data.size() == 100);
    write(kMaxSendFileBytes + 1); assert(!readSendFile(p, k, err) && k.data.empty() && !err.empty());
    write(0); assert(!readSendFile(p, k, err));
    std::filesystem::remove(p);
    assert(!readSendFile(p, k, err));
    std::puts("OK");
}
