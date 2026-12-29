// SPDX-License-Identifier: GPL-3.0-or-later
#include "json.h"

#include <cstdlib>

namespace {
struct Reader {
    std::string_view s;
    std::size_t at = 0;
    std::string error;

    bool fail(const char* what) {
        if (error.empty()) error = std::string(what) + " at byte " + std::to_string(at);
        return false;
    }
    void space() { while (at < s.size() && (s[at] == ' ' || s[at] == '\n' || s[at] == '\r' || s[at] == '\t')) at++; }
    bool word(std::string_view w) { if (s.substr(at, w.size()) != w) return fail("an unknown word"); at += w.size(); return true; }

    static void utf8(std::string& out, unsigned c) {
        if (c < 0x80) out += char(c);
        else if (c < 0x800) { out += char(0xc0 | c >> 6); out += char(0x80 | (c & 63)); }
        else if (c < 0x10000) { out += char(0xe0 | c >> 12); out += char(0x80 | (c >> 6 & 63)); out += char(0x80 | (c & 63)); }
        else { out += char(0xf0 | c >> 18); out += char(0x80 | (c >> 12 & 63)); out += char(0x80 | (c >> 6 & 63)); out += char(0x80 | (c & 63)); }
    }
    bool hex(unsigned& v) {
        if (at + 4 > s.size()) return fail("a short \\u");
        v = 0;
        for (int i = 0; i < 4; i++) {
            const char c = s[at++];
            const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            if (d < 0) return fail("a bad \\u");
            v = v * 16 + unsigned(d);
        }
        return true;
    }
    bool string(std::string& out) {
        at++;  // the quote
        while (at < s.size() && s[at] != '"') {
            char c = s[at++];
            if (c != '\\') { out += c; continue; }
            if (at >= s.size()) break;
            c = s[at++];
            switch (c) {
                case 'n': out += '\n'; break;
                case 't': out += '\t'; break;
                case 'r': out += '\r'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'u': {
                    unsigned v = 0, low = 0;
                    if (!hex(v)) return false;
                    if (v >= 0xd800 && v < 0xdc00 && s.substr(at, 2) == "\\u") {
                        at += 2;
                        if (!hex(low)) return false;
                        v = 0x10000 + ((v - 0xd800) << 10) + (low - 0xdc00);
                    }
                    utf8(out, v);
                    break;
                }
                default: out += c;
            }
        }
        if (at >= s.size()) return fail("a text without its end");
        at++;
        return true;
    }
    bool value(Json& out, int depth) {
        if (depth > 64) return fail("nested too deep");
        space();
        if (at >= s.size()) return fail("the end too early");
        const char c = s[at];
        if (c == '{') {
            out.kind = Json::Kind::Object;
            at++;
            for (space(); at < s.size() && s[at] != '}';) {
                std::string key;
                if (s[at] != '"') return fail("a name expected");
                if (!string(key)) return false;
                space();
                if (at >= s.size() || s[at] != ':') return fail("a colon expected");
                at++;
                out.members.emplace_back(std::move(key), Json{});
                if (!value(out.members.back().second, depth + 1)) return false;
                space();
                if (at < s.size() && s[at] == ',') { at++; space(); if (at < s.size() && s[at] == '}') return fail("a name expected"); }
                else if (at >= s.size() || s[at] != '}') return fail("a comma expected");
            }
            if (at >= s.size()) return fail("the end too early");
            at++;
            return true;
        }
        if (c == '[') {
            out.kind = Json::Kind::Array;
            at++;
            for (space(); at < s.size() && s[at] != ']';) {
                out.items.emplace_back();
                if (!value(out.items.back(), depth + 1)) return false;
                space();
                if (at < s.size() && s[at] == ',') at++;
                else if (at >= s.size() || s[at] != ']') return fail("a comma expected");
                space();
            }
            if (at >= s.size()) return fail("the end too early");
            at++;
            return true;
        }
        if (c == '"') { out.kind = Json::Kind::String; return string(out.text); }
        if (c == 't') { out.kind = Json::Kind::Bool; out.boolean = true; return word("true"); }
        if (c == 'f') { out.kind = Json::Kind::Bool; return word("false"); }
        if (c == 'n') return word("null");
        const std::size_t from = at;
        while (at < s.size() && ((s[at] >= '0' && s[at] <= '9') || s[at] == '-' || s[at] == '+' || s[at] == '.' || s[at] == 'e' || s[at] == 'E')) at++;
        if (at == from) return fail("an unknown character");
        out.kind = Json::Kind::Number;
        out.number = std::strtod(std::string(s.substr(from, at - from)).c_str(), nullptr);
        return true;
    }
};
}  // namespace

bool Json::parse(std::string_view source, Json& out, std::string& error) {
    out = {};
    Reader r{source, 0, {}};
    if (r.value(out, 0)) {
        r.space();
        if (r.at == source.size()) return true;
        r.fail("more after the end");
    }
    error = r.error;
    out = {};
    return false;
}

const Json& Json::operator[](std::string_view key) const {
    static const Json none;
    for (const auto& [name, value] : members) if (name == key) return value;
    return none;
}
