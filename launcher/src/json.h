// A small reader for OpenRAC's JSON files. SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class Json {
public:
    enum class Kind { Null, Bool, Number, String, Array, Object };
    Kind kind = Kind::Null;
    bool boolean = false;
    double number = 0;
    std::string text;
    std::vector<Json> items;
    std::vector<std::pair<std::string, Json>> members;  // in the file's order

    // False with where it went wrong in `error`.
    static bool parse(std::string_view source, Json& out, std::string& error);

    // A member, or a Null one that is always there.
    const Json& operator[](std::string_view key) const;
    bool has(std::string_view key) const { return (*this)[key].kind != Kind::Null; }
    explicit operator bool() const { return kind != Kind::Null; }
    std::string str(std::string_view otherwise = "") const { return kind == Kind::String ? text : std::string(otherwise); }
    bool is(bool value) const { return kind == Kind::Bool && boolean == value; }
    bool is_object() const { return kind == Kind::Object; }
    bool is_array() const { return kind == Kind::Array; }
};
