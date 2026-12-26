// Build check for src/anyroom.h: runs every case in tools/anyroom_cases.txt ("package => any|match").
// Built and run by tools/test_anyroom.bat (called from build_dll.bat).
#include "../src/anyroom.h"
#include <cstdio>
#include <fstream>

int main(int argc, char** argv)
{
    std::ifstream in(argc > 1 ? argv[1] : "", std::ios::binary);
    if (!in) { std::puts("usage: test_anyroom <cases file>"); return 2; }
    std::string line;
    int n = 0, fails = 0;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        size_t at = line.rfind(" => ");
        if (line.empty() || line[0] == '#' || at == std::string::npos) continue;
        std::string want = line.substr(at + 4), got = anyroom::OnlyOwnGame(line.substr(0, at)) ? "any" : "match";
        n++;
        if (got != want) { fails++; std::printf("FAIL (want %s): %s\n", want.c_str(), line.c_str()); }
    }
    std::printf("any room: %d case(s), %d failure(s)\n", n, fails);
    return n == 0 || fails ? 1 : 0;
}
