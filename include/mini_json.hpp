#pragma once
// Minimal, dependency-free JSON parser (UTF-8 in/out).
// Sufficient for parsing newline-delimited JSON-RPC responses from
// `codex app-server --stdio`.

#include <cstdlib>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

namespace mini_json {

struct Value {
    enum Type { Null, Bool, Number, String, Object, Array } type{Null};
    bool bval{false};
    double num{0.0};
    std::string str;
    std::vector<std::pair<std::string, Value>> obj;
    std::vector<Value> arr;

    bool is_null() const { return type == Null; }
    bool is_bool() const { return type == Bool; }
    bool is_number() const { return type == Number; }
    bool is_string() const { return type == String; }
    bool is_object() const { return type == Object; }
    bool is_array() const { return type == Array; }

    const Value* find(const std::string& key) const {
        if (type != Object) return nullptr;
        for (const auto& kv : obj)
            if (kv.first == key) return &kv.second;
        return nullptr;
    }
    double as_number(double def = 0.0) const {
        if (type == Number) return num;
        if (type == Bool) return bval ? 1.0 : 0.0;
        return def;
    }
    long long as_int(long long def = 0) const {
        if (type == Number) return static_cast<long long>(num);
        if (type == Bool) return bval ? 1 : 0;
        return def;
    }
    bool as_bool(bool def = false) const {
        if (type == Bool) return bval;
        return def;
    }
    const std::string& as_string() const {
        static const std::string empty;
        return type == String ? str : empty;
    }
};

namespace detail {

inline void append_utf8(std::string& out, unsigned cp) {
    if (cp <= 0x7F) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

struct Parser {
    const char* p;
    const char* end;
    std::string err;

    Parser(const char* s, size_t n) : p(s), end(s + n) {}

    bool parse(Value& out) {
        skip_ws();
        if (!parse_value(out)) return false;
        skip_ws();
        return true;
    }

    void skip_ws() {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) ++p;
    }

    bool parse_value(Value& out) {
        if (p >= end) { err = "unexpected end of input"; return false; }
        char c = *p;
        if (c == '{') return parse_object(out);
        if (c == '[') return parse_array(out);
        if (c == '"') return parse_string(out.str, out.type = Value::String);
        if (c == '-' || (c >= '0' && c <= '9')) return parse_number(out);
        if (match_lit("true")) { out.type = Value::Bool; out.bval = true; return true; }
        if (match_lit("false")) { out.type = Value::Bool; out.bval = false; return true; }
        if (match_lit("null")) { out.type = Value::Null; return true; }
        err = "unexpected character";
        return false;
    }

    bool match_lit(const char* lit) {
        size_t n = 0;
        while (lit[n]) {
            if (p + n >= end || p[n] != lit[n]) return false;
            ++n;
        }
        p += n;
        return true;
    }

    bool parse_object(Value& out) {
        out.type = Value::Object;
        out.obj.clear();
        ++p; // {
        skip_ws();
        if (p < end && *p == '}') { ++p; return true; }
        while (p < end) {
            skip_ws();
            if (p >= end || *p != '"') { err = "expected string key"; return false; }
            std::string key;
            if (!parse_string(key)) return false;
            skip_ws();
            if (p >= end || *p != ':') { err = "expected ':'"; return false; }
            ++p;
            skip_ws();
            Value v;
            if (!parse_value(v)) return false;
            out.obj.emplace_back(std::move(key), std::move(v));
            skip_ws();
            if (p < end && *p == ',') { ++p; continue; }
            if (p < end && *p == '}') { ++p; return true; }
            err = "expected ',' or '}'";
            return false;
        }
        err = "unterminated object";
        return false;
    }

    bool parse_array(Value& out) {
        out.type = Value::Array;
        out.arr.clear();
        ++p; // [
        skip_ws();
        if (p < end && *p == ']') { ++p; return true; }
        while (p < end) {
            skip_ws();
            Value v;
            if (!parse_value(v)) return false;
            out.arr.emplace_back(std::move(v));
            skip_ws();
            if (p < end && *p == ',') { ++p; continue; }
            if (p < end && *p == ']') { ++p; return true; }
            err = "expected ',' or ']'";
            return false;
        }
        err = "unterminated array";
        return false;
    }

    bool parse_string(std::string& out, Value::Type& type) {
        type = Value::String;
        out.clear();
        ++p; // opening quote
        while (p < end) {
            unsigned char c = static_cast<unsigned char>(*p++);
            if (c == '"') return true;
            if (c == '\\') {
                if (p >= end) break;
                char e = *p++;
                switch (e) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        unsigned cp = 0;
                        for (int i = 0; i < 4; ++i) {
                            if (p >= end) { err = "bad \\u"; return false; }
                            char h = *p++;
                            cp <<= 4;
                            if (h >= '0' && h <= '9') cp |= (h - '0');
                            else if (h >= 'a' && h <= 'f') cp |= (h - 'a' + 10);
                            else if (h >= 'A' && h <= 'F') cp |= (h - 'A' + 10);
                            else { err = "bad \\u"; return false; }
                        }
                        // surrogate pair
                        if (cp >= 0xD800 && cp <= 0xDBFF) {
                            if (p + 1 < end && p[0] == '\\' && p[1] == 'u') {
                                p += 2;
                                unsigned lo = 0;
                                for (int i = 0; i < 4; ++i) {
                                    if (p >= end) break;
                                    char h = *p++;
                                    lo <<= 4;
                                    if (h >= '0' && h <= '9') lo |= (h - '0');
                                    else if (h >= 'a' && h <= 'f') lo |= (h - 'a' + 10);
                                    else if (h >= 'A' && h <= 'F') lo |= (h - 'A' + 10);
                                }
                                cp = 0x10000 + (((cp - 0xD800) << 10) | (lo - 0xDC00));
                            }
                        }
                        append_utf8(out, cp);
                        break;
                    }
                    default:
                        out.push_back(e);
                        break;
                }
            } else {
                out.push_back(static_cast<char>(c));
            }
        }
        err = "unterminated string";
        return false;
    }

    bool parse_string(std::string& out) {
        Value::Type t;
        return parse_string(out, t);
    }

    bool parse_number(Value& out) {
        const char* start = p;
        if (p < end && *p == '-') ++p;
        while (p < end && ((*p >= '0' && *p <= '9') || *p == '.' || *p == 'e' || *p == 'E' || *p == '+' || *p == '-')) ++p;
        std::string numstr(start, p - start);
        if (numstr.empty()) { err = "bad number"; return false; }
        out.type = Value::Number;
        out.num = strtod(numstr.c_str(), nullptr);
        return true;
    }
};

} // namespace detail

inline bool parse(const std::string& text, Value& out, std::string* err = nullptr) {
    detail::Parser parser(text.data(), text.size());
    if (parser.parse(out)) return true;
    if (err) *err = parser.err;
    return false;
}

inline bool parse(const char* data, size_t len, Value& out, std::string* err = nullptr) {
    detail::Parser parser(data, len);
    if (parser.parse(out)) return true;
    if (err) *err = parser.err;
    return false;
}

} // namespace mini_json
