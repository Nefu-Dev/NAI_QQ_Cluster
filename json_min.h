// ============================================================================
// json_min.h — self-contained minimal JSON (drop-in for the nlohmann API subset
//               used by this project)
// ----------------------------------------------------------------------------
// Provides an `nlohmann::json`-compatible value type for the operations the
// bot actually uses (config load/save, /chat/completions request building and
// response parsing). This removes the external nlohmann dependency so the whole
// project builds fully offline with zero third-party includes.
//
// Supported API subset:
//   parse(str), contains(key), is_*(), get<T>(), value(key, default),
//   operator[](const char*) / operator[](size_t), is_array(), size(),
//   json::array({...}), object init { {"k",v}, ... }, dump(indent).
// ============================================================================
#ifndef NAI_JSON_MIN_H
#define NAI_JSON_MIN_H

#include <cstdint>
#include <istream>
#include <iterator>
#include <map>
#include <string>
#include <vector>
#include <memory>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>

namespace nlohmann {

class json {
public:
    enum class Type { Null, Bool, Int, Double, String, Array, Object };

    json() : type_(Type::Null) {}
    json(std::nullptr_t) : type_(Type::Null) {}
    json(bool b) : type_(Type::Bool) { b_ = b; }
    json(int v) : type_(Type::Int) { i_ = v; }
    json(long v) : type_(Type::Int) { i_ = v; }
    json(long long v) : type_(Type::Int) { i_ = static_cast<long long>(v); }
    json(unsigned long long v) : type_(Type::Int) { i_ = static_cast<long long>(v); }
    json(double d) : type_(Type::Double) { d_ = d; }
    json(const char* s) : type_(Type::String) { s_ = s; }
    json(const std::string& s) : type_(Type::String) { s_ = s; }
    json(std::initializer_list<std::pair<const char*, json>> obj) : type_(Type::Object) {
        for (auto& kv : obj) o_[kv.first] = kv.second;
    }
    json(std::initializer_list<json> arr) : type_(Type::Array) {
        for (auto& v : arr) a_.push_back(v);
    }
    json(const json&) = default;
    json(json&&) noexcept = default;
    json& operator=(const json&) = default;
    json& operator=(json&&) noexcept = default;

    static json array() { return json(Type::Array); }
    static json array(std::initializer_list<json> arr) { return json(arr); }
    static json object() { return json(Type::Object); }

    // --- parse ---------------------------------------------------------
    static json parse(const std::string& text) {
        Parser p(text);
        json v = p.parse_value();
        p.skip_ws();
        if (p.pos() != text.size()) throw std::runtime_error("json: trailing content");
        return v;
    }

    // --- inspection -----------------------------------------------------
    bool is_null() const { return type_ == Type::Null; }
    bool is_boolean() const { return type_ == Type::Bool; }
    bool is_number() const { return type_ == Type::Int || type_ == Type::Double; }
    bool is_number_integer() const { return type_ == Type::Int; }
    bool is_number_float() const { return type_ == Type::Double; }
    bool is_string() const { return type_ == Type::String; }
    bool is_array() const { return type_ == Type::Array; }
    bool is_object() const { return type_ == Type::Object; }

    bool contains(const char* key) const {
        if (type_ != Type::Object) return false;
        return o_.find(key) != o_.end();
    }
    bool contains(const std::string& key) const {
        if (type_ != Type::Object) return false;
        return o_.find(key) != o_.end();
    }

    size_t size() const {
        if (type_ == Type::Array) return a_.size();
        if (type_ == Type::Object) return o_.size();
        if (type_ == Type::String) return s_.size();
        return 0;
    }

    // --- access ----------------------------------------------------------
    // Access by string key. Note: no operator[](const char*) is provided so
    // that integer literals used for array indexing (e.g. [0]) are never
    // ambiguous with a null-pointer conversion.
    json& operator[](const std::string& key) {
        if (type_ != Type::Object) { type_ = Type::Object; o_.clear(); }
        return o_[key];
    }
    json& operator[](size_t idx) {
        if (type_ != Type::Array) { type_ = Type::Array; a_.clear(); }
        if (idx >= a_.size()) a_.resize(idx + 1);
        return a_[idx];
    }
    const json& operator[](const std::string& key) const {
        static const json kNull;
        if (type_ != Type::Object) return kNull;
        auto it = o_.find(key);
        return it == o_.end() ? kNull : it->second;
    }
    const json& operator[](size_t idx) const {
        static const json kNull;
        if (type_ != Type::Array || idx >= a_.size()) return kNull;
        return a_[idx];
    }
    bool empty() const { return size() == 0; }

    json& at(const char* key) {
        if (type_ != Type::Object) throw std::runtime_error("json: at() on non-object");
        return o_.at(key);
    }
    json& at(const std::string& key) {
        if (type_ != Type::Object) throw std::runtime_error("json: at() on non-object");
        return o_.at(key);
    }
    const json& at(const char* key) const {
        if (type_ != Type::Object) throw std::runtime_error("json: at() on non-object");
        return o_.at(key);
    }

    // --- typed get / value ----------------------------------------------
    template <typename T> T get() const {
        throw std::runtime_error("json: unsupported get type");
    }
    template <typename T>
    T value(const char* key, T dflt) const {
        if (!contains(key)) return dflt;
        try { return at(key).get<T>(); } catch (...) { return dflt; }
    }

    // --- iteration -------------------------------------------------------
    class iterator {
    public:
        iterator(json* arr, size_t i) : arr_(arr), i_(i) {}
        bool operator!=(const iterator& o) const { return i_ != o.i_; }
        iterator& operator++() { ++i_; return *this; }
        json& operator*() const { return (*arr_)[i_]; }
    private:
        json* arr_; size_t i_;
    };
    iterator begin() { if (type_ != Type::Array) { type_ = Type::Array; a_.clear(); } return iterator(this, 0); }
    iterator end() { if (type_ != Type::Array) { type_ = Type::Array; a_.clear(); } return iterator(this, a_.size()); }

    // --- serialize -------------------------------------------------------
    std::string dump(int indent = -1) const {
        return serialize(0, indent);
    }

private:
    Type type_;
    bool b_ = false;
    long long i_ = 0;
    double d_ = 0;
    std::string s_;
    std::vector<json> a_;
    std::map<std::string, json> o_;

    explicit json(Type t) : type_(t) {}

    static std::string esc(const std::string& s) {
        std::string o;
        o.reserve(s.size() + 8);
        for (char c : s) {
            switch (c) {
                case '"': o += "\\\""; break;
                case '\\': o += "\\\\"; break;
                case '\n': o += "\\n"; break;
                case '\r': o += "\\r"; break;
                case '\t': o += "\\t"; break;
                default:
                    if (static_cast<unsigned char>(c) < 0x20) {
                        char buf[8]; std::snprintf(buf, sizeof(buf), "\\u%04x", c); o += buf;
                    } else o += c;
            }
        }
        return o;
    }

    std::string serialize(int depth, int indent) const {
        std::string nl = (indent >= 0) ? "\n" : "";
        std::string pad = (indent >= 0) ? std::string(static_cast<size_t>(indent) * static_cast<size_t>(depth), ' ') : "";
        std::string childpad = (indent >= 0) ? std::string(static_cast<size_t>(indent) * static_cast<size_t>(depth + 1), ' ') : "";
        switch (type_) {
            case Type::Null: return "null";
            case Type::Bool: return b_ ? "true" : "false";
            case Type::Int:  return std::to_string(i_);
            case Type::Double: {
                char buf[32];
                std::snprintf(buf, sizeof(buf), "%.6g", d_);
                return buf;
            }
            case Type::String: return "\"" + esc(s_) + "\"";
            case Type::Array: {
                if (a_.empty()) return "[]";
                std::string o = "[" + nl;
                bool first = true;
                for (auto& v : a_) {
                    if (!first) o += "," + nl;
                    first = false;
                    o += childpad + v.serialize(depth + 1, indent);
                }
                o += nl + pad + "]";
                return o;
            }
            case Type::Object: {
                if (o_.empty()) return "{}";
                std::string o = "{" + nl;
                bool first = true;
                for (auto& kv : o_) {
                    if (!first) o += "," + nl;
                    first = false;
                    o += childpad + "\"" + esc(kv.first) + "\": " + kv.second.serialize(depth + 1, indent);
                }
                o += nl + pad + "}";
                return o;
            }
        }
        return "null";
    }

    // --- parser ----------------------------------------------------------
    struct Parser {
        const std::string& s;
        size_t p = 0;
        explicit Parser(const std::string& str) : s(str) {}
        size_t pos() const { return p; }
        void skip_ws() { while (p < s.size() && (s[p]==' '||s[p]=='\t'||s[p]=='\n'||s[p]=='\r')) ++p; }
        char peek() { skip_ws(); return (p < s.size()) ? s[p] : '\0'; }

        json parse_value() {
            char c = peek();
            switch (c) {
                case '{': return parse_object();
                case '[': return parse_array();
                case '"': return json(parse_string());
                case 't': expect("true"); return json(true);
                case 'f': expect("false"); return json(false);
                case 'n': expect("null"); return json();
                default: return parse_number();
            }
        }
        void expect(const char* lit) {
            size_t n = 0; while (lit[n]) ++n;
            if (s.compare(p, n, lit) != 0) throw std::runtime_error("json: literal");
            p += n;
        }
        json parse_object() {
            ++p; // '{'
            json o = json::object();
            skip_ws();
            if (p < s.size() && s[p] == '}') { ++p; return o; }
            while (true) {
                skip_ws();
                if (p >= s.size() || s[p] != '"') throw std::runtime_error("json: object key");
                std::string key = parse_string();
                skip_ws();
                if (p >= s.size() || s[p] != ':') throw std::runtime_error("json: colon");
                ++p;
                o[key] = parse_value();
                skip_ws();
                if (p < s.size() && s[p] == ',') { ++p; continue; }
                if (p < s.size() && s[p] == '}') { ++p; break; }
                throw std::runtime_error("json: object end");
            }
            return o;
        }
        json parse_array() {
            ++p; // '['
            json a = json::array();
            skip_ws();
            if (p < s.size() && s[p] == ']') { ++p; return a; }
            while (true) {
                a.a_.push_back(parse_value());
                skip_ws();
                if (p < s.size() && s[p] == ',') { ++p; continue; }
                if (p < s.size() && s[p] == ']') { ++p; break; }
                throw std::runtime_error("json: array end");
            }
            return a;
        }
        std::string parse_string() {
            ++p; // '"'
            std::string out;
            while (p < s.size()) {
                char c = s[p++];
                if (c == '"') return out;
                if (c == '\\') {
                    if (p >= s.size()) break;
                    char e = s[p++];
                    switch (e) {
                        case '"': out += '"'; break;
                        case '\\': out += '\\'; break;
                        case '/': out += '/'; break;
                        case 'b': out += '\b'; break;
                        case 'f': out += '\f'; break;
                        case 'n': out += '\n'; break;
                        case 'r': out += '\r'; break;
                        case 't': out += '\t'; break;
                        case 'u': {
                            if (p + 4 > s.size()) throw std::runtime_error("json: \\u");
                            unsigned int cp = 0;
                            for (int k = 0; k < 4; ++k) { char h = s[p++]; cp = cp * 16 + hexval(h); }
                            append_utf8(out, cp);
                            break;
                        }
                        default: out += e;
                    }
                } else {
                    out += c;
                }
            }
            throw std::runtime_error("json: unterminated string");
        }
        static int hexval(char c) {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return 0;
        }
        static void append_utf8(std::string& out, unsigned int cp) {
            if (cp < 0x80) { out += static_cast<char>(cp); }
            else if (cp < 0x800) {
                out += static_cast<char>(0xC0 | (cp >> 6));
                out += static_cast<char>(0x80 | (cp & 0x3F));
            } else {
                out += static_cast<char>(0xE0 | (cp >> 12));
                out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
                out += static_cast<char>(0x80 | (cp & 0x3F));
            }
        }
        json parse_number() {
            skip_ws();
            size_t start = p;
            if (p < s.size() && (s[p] == '-' || s[p] == '+')) ++p;
            bool is_float = false;
            while (p < s.size()) {
                char c = s[p];
                if ((c >= '0' && c <= '9') || c == '.' || c == 'e' || c == 'E' || c == '-' || c == '+') {
                    if (c == '.' || c == 'e' || c == 'E') is_float = true;
                    ++p;
                } else break;
            }
            std::string num = s.substr(start, p - start);
            if (num.empty()) throw std::runtime_error("json: number");
            if (is_float) {
                char* end = nullptr;
                double d = std::strtod(num.c_str(), &end);
                return json(d);
            }
            char* end = nullptr;
            long long v = std::strtoll(num.c_str(), &end, 10);
            return json(v);
        }
    };
};

// --- explicit get<> specializations ----------------------------------------
template <> inline bool json::get<bool>() const { return b_; }
template <> inline long long json::get<long long>() const {
    if (type_ == Type::Int) return i_;
    if (type_ == Type::Double) return static_cast<long long>(d_);
    throw std::runtime_error("json: get<long long> on non-number");
}
template <> inline int json::get<int>() const {
    if (type_ == Type::Int) return static_cast<int>(i_);
    if (type_ == Type::Double) return static_cast<int>(d_);
    throw std::runtime_error("json: get<int> on non-number");
}
template <> inline double json::get<double>() const {
    if (type_ == Type::Double) return d_;
    if (type_ == Type::Int) return static_cast<double>(i_);
    throw std::runtime_error("json: get<double> on non-number");
}
template <> inline std::string json::get<std::string>() const {
    if (type_ != Type::String) throw std::runtime_error("json: get<string> on non-string");
    return s_;
}

} // namespace nlohmann

// Stream operators for config load/save convenience.
#include <istream>
#include <ostream>
namespace nlohmann {
inline std::istream& operator>>(std::istream& is, json& j) {
    std::string body((std::istreambuf_iterator<char>(is)), std::istreambuf_iterator<char>());
    if (!body.empty()) j = json::parse(body);
    return is;
}
inline std::ostream& operator<<(std::ostream& os, const json& j) {
    os << j.dump();
    return os;
}
} // namespace nlohmann

#endif // NAI_JSON_MIN_H
