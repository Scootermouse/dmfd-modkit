// Build check for codemods/common/logscrub.h: runs every case in tools/logscrub_cases.txt
// ("input => expected") and fails if any comes out different. Built and run by
// tools/test_logscrub.bat (called from build_dll.bat and build_codemods.bat).
#include "../codemods/common/logscrub.h"
#include <cstdio>
#include <fstream>
#include <string>

int main(int argc, char** argv)
{
    if (argc < 2) { std::puts("usage: test_logscrub <cases file>"); return 2; }
    std::ifstream in(argv[1], std::ios::binary);
    if (!in) { std::printf("test_logscrub: can't read %s\n", argv[1]); return 2; }
    std::string line;
    int n = 0, fails = 0;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        size_t at = line.find(" => ");
        if (at == std::string::npos) continue;
        std::string input = line.substr(0, at), want = line.substr(at + 4), got = logscrub::Scrub(input);
        n++;
        if (got != want) {
            fails++;
            std::printf("FAIL: %s\n  got:  %s\n  want: %s\n", input.c_str(), got.c_str(), want.c_str());
        }
    }
    std::printf("log scrub: %d case(s), %d failure(s)\n", n, fails);
    return n == 0 || fails ? 1 : 0;
}
