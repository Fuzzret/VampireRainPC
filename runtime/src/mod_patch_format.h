// Patch files for mods\patches (applied by the runtime at every start) and
// mods\code (applied by build.ps1, through vr_tool, before the game code is
// recompiled). Header-only and standard C++ only, so the runtime and vr_tool
// share one parser.
//
// A patch file is plain text, one change per line:
//
//   # Comment (also ; or //). Blank lines are ignored.
//   name = Slower rain            (optional; shown in the log)
//
//   82001234: 3F 80 00 00          bytes to write at that address, in hex,
//                                  as the console stores them (big-endian)
//   82001234: 3F800000 -> 3FC00000 the same, but only if the bytes there are
//                                  3F800000 now (the safe way: a patch made
//                                  for other data is refused, not applied)
//   f32 82001234 = 1.5             a typed value: u8 u16 u32 u64 s8 s16 s32
//   f32 82001234 = 1.0 -> 1.5      s64 f32 f64 (decimal, or 0x hex for
//   u32 8210ABCC = 0x7C0802A6 -> 0x60000000   integers)
//
// Addresses are guest (Xbox 360) addresses in hex, with or without 0x, as
// shown by disassemblers such as IDA or Ghidra for default.xex.
// A file is applied whole or not at all: if any line is wrong or any
// expected value doesn't match, none of its changes are made.
#pragma once

#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace modpatch
{
    struct Write
    {
        uint32_t address = 0;
        std::vector<uint8_t> expect; // empty: don't check
        std::vector<uint8_t> bytes;
        int line = 0;
    };

    struct File
    {
        std::string name;
        std::vector<Write> writes;
        std::string error; // first problem found (with its line number); empty if none
    };

    namespace detail
    {
        inline std::string Trim(const std::string& s)
        {
            size_t a = 0, b = s.size();
            while (a < b && std::isspace((unsigned char)s[a]))
                a++;
            while (b > a && std::isspace((unsigned char)s[b - 1]))
                b--;
            return s.substr(a, b - a);
        }

        inline std::string Lower(std::string s)
        {
            for (auto& c : s)
                c = char(std::tolower((unsigned char)c));
            return s;
        }

        inline bool ParseAddress(std::string s, uint32_t& out)
        {
            s = Trim(s);
            if (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
                s = s.substr(2);
            if (s.empty() || s.size() > 8)
                return false;
            for (char c : s)
                if (!std::isxdigit((unsigned char)c))
                    return false;
            out = uint32_t(std::strtoul(s.c_str(), nullptr, 16));
            return true;
        }

        // Hex bytes, spaces allowed between them ("3F 80 00 00" or "3F800000").
        inline bool ParseHexBytes(const std::string& s, std::vector<uint8_t>& out)
        {
            std::string digits;
            for (char c : s)
            {
                if (std::isspace((unsigned char)c))
                    continue;
                if (!std::isxdigit((unsigned char)c))
                    return false;
                digits += c;
            }
            if (digits.empty() || digits.size() % 2)
                return false;
            out.clear();
            for (size_t i = 0; i < digits.size(); i += 2)
                out.push_back(uint8_t(std::strtoul(digits.substr(i, 2).c_str(), nullptr, 16)));
            return true;
        }

        inline void PutBE(std::vector<uint8_t>& out, uint64_t v, int size)
        {
            out.resize(size_t(size));
            for (int i = 0; i < size; i++)
                out[size_t(i)] = uint8_t(v >> (8 * (size - 1 - i)));
        }

        inline bool ParseTyped(const std::string& type, std::string text, std::vector<uint8_t>& out)
        {
            text = Trim(text);
            if (text.empty())
                return false;
            const char* s = text.c_str();
            char* end = nullptr;
            if (type == "f32" || type == "f64")
            {
                double d = std::strtod(s, &end);
                if (end == s || *end)
                    return false;
                if (type == "f32")
                {
                    float f = float(d);
                    uint32_t v;
                    std::memcpy(&v, &f, 4);
                    PutBE(out, v, 4);
                }
                else
                {
                    uint64_t v;
                    std::memcpy(&v, &d, 8);
                    PutBE(out, v, 8);
                }
                return true;
            }
            int size = 0;
            bool isSigned = type[0] == 's';
            if (type == "u8" || type == "s8") size = 1;
            else if (type == "u16" || type == "s16") size = 2;
            else if (type == "u32" || type == "s32") size = 4;
            else if (type == "u64" || type == "s64") size = 8;
            else return false;
            uint64_t v;
            if (isSigned)
            {
                long long x = std::strtoll(s, &end, 0);
                if (end == s || *end)
                    return false;
                if (size < 8)
                {
                    long long lo = -(1ll << (size * 8 - 1)), hi = (1ll << (size * 8 - 1)) - 1;
                    if (x < lo || x > hi)
                        return false;
                }
                v = uint64_t(x);
            }
            else
            {
                if (*s == '-')
                    return false;
                unsigned long long x = std::strtoull(s, &end, 0);
                if (end == s || *end)
                    return false;
                if (size < 8 && x >> (size * 8))
                    return false;
                v = x;
            }
            PutBE(out, v, size);
            return true;
        }

        // Splits "old -> new" (or just "new").
        inline void SplitArrow(const std::string& s, std::string& oldPart, std::string& newPart)
        {
            size_t a = s.find("->");
            if (a == std::string::npos)
            {
                oldPart.clear();
                newPart = s;
            }
            else
            {
                oldPart = s.substr(0, a);
                newPart = s.substr(a + 2);
            }
        }
    }

    inline File Parse(const std::string& text)
    {
        using namespace detail;
        File f;
        int lineNo = 0;
        size_t pos = 0;
        auto fail = [&](const char* what) {
            if (f.error.empty())
                f.error = "line " + std::to_string(lineNo) + ": " + what;
        };
        while (pos <= text.size())
        {
            size_t nl = text.find('\n', pos);
            if (nl == std::string::npos)
                nl = text.size();
            std::string line = text.substr(pos, nl - pos);
            pos = nl + 1;
            lineNo++;
            if (lineNo == 1 && line.size() >= 3 && (unsigned char)line[0] == 0xEF && (unsigned char)line[1] == 0xBB &&
                (unsigned char)line[2] == 0xBF)
                line = line.substr(3); // UTF-8 byte order mark (Notepad)
            for (const char* c : { "#", ";", "//" })
            {
                size_t at = line.find(c);
                if (at != std::string::npos)
                    line = line.substr(0, at);
            }
            line = Trim(line);
            if (line.empty())
                continue;

            std::string lower = Lower(line);
            if (lower.rfind("name", 0) == 0 && line.find('=') != std::string::npos &&
                Trim(line.substr(4, line.find('=') - 4)).empty())
            {
                f.name = Trim(line.substr(line.find('=') + 1));
                continue;
            }

            Write w;
            w.line = lineNo;
            size_t colon = line.find(':');
            size_t eq = line.find('=');
            if (colon != std::string::npos && (eq == std::string::npos || colon < eq))
            {
                // ADDRESS: BYTES [-> BYTES]
                if (!ParseAddress(line.substr(0, colon), w.address))
                {
                    fail("expected an address in hex before ':'");
                    continue;
                }
                std::string oldPart, newPart;
                SplitArrow(line.substr(colon + 1), oldPart, newPart);
                if (!ParseHexBytes(newPart, w.bytes) || (!Trim(oldPart).empty() && !ParseHexBytes(oldPart, w.expect)))
                {
                    fail("expected bytes in hex (two digits each)");
                    continue;
                }
                if (!w.expect.empty() && w.expect.size() != w.bytes.size())
                {
                    fail("the old and new bytes must be the same length");
                    continue;
                }
            }
            else if (eq != std::string::npos)
            {
                // TYPE ADDRESS = VALUE [-> VALUE]
                std::string left = Trim(line.substr(0, eq));
                size_t sp = left.find_first_of(" \t");
                if (sp == std::string::npos)
                {
                    fail("expected a type and an address before '=' (e.g. f32 82001234 = 1.5)");
                    continue;
                }
                std::string type = Lower(left.substr(0, sp));
                if (!ParseAddress(left.substr(sp + 1), w.address))
                {
                    fail("expected an address in hex after the type");
                    continue;
                }
                std::string oldPart, newPart;
                SplitArrow(line.substr(eq + 1), oldPart, newPart);
                if (!ParseTyped(type, newPart, w.bytes) || (!Trim(oldPart).empty() && !ParseTyped(type, oldPart, w.expect)))
                {
                    fail("unknown type or a value that doesn't fit it (types: u8 u16 u32 u64 s8 s16 s32 s64 f32 f64)");
                    continue;
                }
            }
            else
            {
                fail("not a patch line (expected 'ADDRESS: BYTES' or 'TYPE ADDRESS = VALUE')");
                continue;
            }
            if (uint64_t(w.address) + w.bytes.size() > 0x100000000ull)
            {
                fail("the change runs past the end of the address space");
                continue;
            }
            f.writes.push_back(std::move(w));
        }
        if (f.error.empty() && f.writes.empty())
            f.error = "no changes in the file";
        return f;
    }

    inline std::string Hex(const std::vector<uint8_t>& b)
    {
        static const char* d = "0123456789ABCDEF";
        std::string s;
        for (uint8_t x : b)
        {
            s += d[x >> 4];
            s += d[x & 15];
        }
        return s;
    }
}
