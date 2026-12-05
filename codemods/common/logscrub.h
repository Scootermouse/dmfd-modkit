// SPDX-License-Identifier: MIT (see LICENSE-MIT.txt here; the rest of the kit is GPL-3.0-or-later)
//
// Keeps folder paths out of every log the kit writes. Logs end up in problem reports that players
// share, and a full path can show a player's Windows user name or Steam account number. Used by
// the loader's and the code mods' Log(); the Mod Manager has the same rules in C# (Privacy.Scrub
// in manager/src/Core.cs). Both are checked against tools/logscrub_cases.txt at build time
// (tools/test_logscrub.bat and the manager's --test-scrub), so keep the three in step. Lines are
// scrubbed as they are written, so nothing a log line holds can bring a path back.
//
// Rules:
//  - Any "\Users\<name>" or "/Users/<name>" loses the name (becomes "\Users\<user>").
//  - Any "userdata\<digits>" (Steam's per-account folder) loses the number ("userdata\<id>").
//  - Then a full path (a drive letter, ':' and a slash, e.g. C:\ or c:/, or a network path
//    \\server) becomes "<path>\" followed by only its last part, usually the file name. The path
//    runs until a character a path can't hold (" ' < > | * ? : ; , tab, new line), so text after
//    a path with spaces may be taken as part of it; that errs on the safe side.
#pragma once
#include <string>
#include <cstdio>
#include <windows.h>

namespace logscrub {

inline bool IsAlnum(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
inline bool IsLetter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
inline bool IsSep(char c) { return c == '\\' || c == '/'; }
inline bool Ends(char c)
{
    return c == '"' || c == '\'' || c == '<' || c == '>' || c == '|' || c == '*' || c == '?' ||
           c == ':' || c == ';' || c == ',' || c == '\t' || c == '\r' || c == '\n' || c == '\0';
}
inline char Lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c; }

// Length of the path start at s[i] (3 for "C:\", 2 for "\\x"), or 0 if none starts there.
inline size_t PathStart(const std::string& s, size_t i)
{
    bool fresh = i == 0 || !IsAlnum(s[i - 1]);
    if (fresh && i + 2 < s.size() && IsLetter(s[i]) && s[i + 1] == ':' && IsSep(s[i + 2])) return 3;
    if ((i == 0 || !IsSep(s[i - 1])) && i + 2 < s.size() && s[i] == '\\' && s[i + 1] == '\\' && IsAlnum(s[i + 2]))
        return 2;
    return 0;
}

inline bool MatchAt(const std::string& s, size_t i, const char* word)  // case-insensitive
{
    for (size_t k = 0; word[k]; k++)
        if (i + k >= s.size() || Lower(s[i + k]) != Lower(word[k])) return false;
    return true;
}

// User names and Steam account numbers.
inline std::string ScrubNames(const std::string& a)
{
    std::string b;
    b.reserve(a.size());
    for (size_t i = 0; i < a.size();) {
        if (IsSep(a[i]) && MatchAt(a, i + 1, "users") && i + 7 < a.size() && IsSep(a[i + 6]) &&
            !IsSep(a[i + 7]) && !Ends(a[i + 7]) && a[i + 7] != '<') {
            b.append(a, i, 7);
            b += "<user>";
            i += 7;
            while (i < a.size() && !IsSep(a[i]) && !Ends(a[i])) i++;
            continue;
        }
        if (MatchAt(a, i, "userdata") && (i == 0 || !IsAlnum(a[i - 1])) && i + 9 < a.size() && IsSep(a[i + 8]) &&
            a[i + 9] >= '0' && a[i + 9] <= '9') {
            b.append(a, i, 9);
            b += "<id>";
            i += 9;
            while (i < a.size() && a[i] >= '0' && a[i] <= '9') i++;
            continue;
        }
        b += a[i++];
    }
    return b;
}

inline std::string Scrub(const std::string& s)
{
    // Names first, so a path that ends at the user's folder doesn't keep the name as its last
    // part; "<user>" and "<id>" count as part of a path below.
    std::string a = ScrubNames(s), b;
    b.reserve(a.size());
    for (size_t i = 0; i < a.size();) {
        size_t n = PathStart(a, i);
        if (!n) { b += a[i++]; continue; }
        size_t j = i + n, lastSep = i + n - 1;
        while (j < a.size()) {
            if (MatchAt(a, j, "<user>")) { j += 6; continue; }
            if (MatchAt(a, j, "<id>")) { j += 4; continue; }
            if (Ends(a[j])) break;
            if (IsSep(a[j])) lastSep = j;
            j++;
        }
        b += "<path>\\";
        i = lastSep + 1;  // keep what follows the last slash (the file name and anything after it)
    }
    return b;
}

// Log lines are stamped with the time since the game started ("+0:12:34"), never the clock: a
// shared log shouldn't say when someone plays. The same start (the game process's creation) for
// the loader and every mod, so their logs line up. Writes at most 16 chars into out.
inline void SessionStamp(char* out, size_t cap)
{
    unsigned long long secs = 0;
    FILETIME created, exited, kernel, user, now;
    if (GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) {
        GetSystemTimePreciseAsFileTime(&now);  // not GetSystemTimeAsFileTime: the loader's startup hooks that
        ULARGE_INTEGER c, n;
        c.LowPart = created.dwLowDateTime, c.HighPart = created.dwHighDateTime;
        n.LowPart = now.dwLowDateTime, n.HighPart = now.dwHighDateTime;
        if (n.QuadPart > c.QuadPart) secs = (n.QuadPart - c.QuadPart) / 10000000ULL;
    }
    snprintf(out, cap, "+%llu:%02llu:%02llu", secs / 3600, secs / 60 % 60, secs % 60);
}

}  // namespace logscrub
