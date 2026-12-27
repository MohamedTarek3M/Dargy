#include "mini_json.h"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace dargy::json {

namespace {

constexpr int MAX_DEPTH = 12;

class Parser {
public:
    explicit Parser(const std::string& src) : s_(src) {}

    bool parseRoot(Value& out, std::string* err) {
        skipWs();
        if (!parseValue(out, 0, err)) {
            return false;
        }
        skipWs();
        if (pos_ != s_.size()) {
            return fail(err, "Trailing characters after JSON value");
        }
        return true;
    }

private:
    const std::string& s_;
    size_t pos_ = 0;

    static bool fail(std::string* err, const char* msg) {
        if (err) {
            *err = msg;
        }
        return false;
    }

    void skipWs() {
        while (pos_ < s_.size() &&
               (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\r' || s_[pos_] == '\n')) {
            ++pos_;
        }
    }

    bool parseValue(Value& out, int depth, std::string* err) {
        if (depth > MAX_DEPTH) {
            return fail(err, "JSON nesting depth exceeded");
        }
        skipWs();
        if (pos_ >= s_.size()) {
            return fail(err, "Unexpected end of JSON input");
        }
        char c = s_[pos_];
        if (c == '{') return parseObject(out, depth + 1, err);
        if (c == '[') return parseArray(out, depth + 1, err);
        if (c == '"') {
            out = Value{};
            out.type = Type::String;
            return parseString(out.str_val, err);
        }
        if (c == 't' && s_.compare(pos_, 4, "true") == 0) {
            pos_ += 4;
            out = Value{};
            out.type = Type::Bool;
            out.bool_val = true;
            return true;
        }
        if (c == 'f' && s_.compare(pos_, 5, "false") == 0) {
            pos_ += 5;
            out = Value{};
            out.type = Type::Bool;
            out.bool_val = false;
            return true;
        }
        if (c == 'n' && s_.compare(pos_, 4, "null") == 0) {
            pos_ += 4;
            out = Value{};
            out.type = Type::Null;
            return true;
        }
        if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) {
            return parseNumber(out, err);
        }
        return fail(err, "Unexpected token in JSON");
    }

    bool parseString(std::string& out, std::string* err) {
        if (pos_ >= s_.size() || s_[pos_] != '"') {
            return fail(err, "Expected '\"'");
        }
        ++pos_;
        out.clear();
        while (pos_ < s_.size()) {
            char c = s_[pos_++];
            if (c == '"') {
                return true;
            }
            if (static_cast<unsigned char>(c) < 0x20) {
                return fail(err, "Unescaped control char in string");
            }
            if (c == '\\') {
                if (pos_ >= s_.size()) {
                    return fail(err, "Incomplete escape sequence");
                }
                char esc = s_[pos_++];
                switch (esc) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        if (pos_ + 4 > s_.size()) {
                            return fail(err, "Incomplete \\u escape");
                        }
                        uint32_t cp = 0;
                        for (int i = 0; i < 4; ++i) {
                            char h = s_[pos_++];
                            cp <<= 4;
                            if (h >= '0' && h <= '9') cp |= (h - '0');
                            else if (h >= 'a' && h <= 'f') cp |= (h - 'a' + 10);
                            else if (h >= 'A' && h <= 'F') cp |= (h - 'A' + 10);
                            else return fail(err, "Invalid hex digit in \\u escape");
                        }
                        if (cp < 0x80) {
                            out.push_back(static_cast<char>(cp));
                        } else if (cp < 0x800) {
                            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                        } else {
                            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                        }
                        break;
                    }
                    default:
                        return fail(err, "Invalid escape sequence");
                }
            } else {
                out.push_back(c);
            }
        }
        return fail(err, "Unterminated string literal");
    }

    bool parseNumber(Value& out, std::string* err) {
        size_t start = pos_;
        if (s_[pos_] == '-') ++pos_;
        if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
            return fail(err, "Invalid JSON number");
        }
        if (s_[pos_] == '0') {
            ++pos_;
        } else {
            while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
                ++pos_;
            }
        }
        if (pos_ < s_.size() && s_[pos_] == '.') {
            ++pos_;
            if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
                return fail(err, "Invalid fraction in JSON number");
            }
            while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
                ++pos_;
            }
        }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
            if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
                return fail(err, "Invalid exponent in JSON number");
            }
            while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
                ++pos_;
            }
        }
        std::string sub = s_.substr(start, pos_ - start);
        char* endptr = nullptr;
        double val = std::strtod(sub.c_str(), &endptr);
        if (endptr == sub.c_str() || !std::isfinite(val)) {
            return fail(err, "Out-of-range JSON number");
        }
        out = Value{};
        out.type = Type::Number;
        out.num_val = val;
        return true;
    }

    bool parseArray(Value& out, int depth, std::string* err) {
        ++pos_;  // skip '['
        out = Value{};
        out.type = Type::Array;
        skipWs();
        if (pos_ < s_.size() && s_[pos_] == ']') {
            ++pos_;
            return true;
        }
        while (true) {
            Value elem;
            if (!parseValue(elem, depth, err)) return false;
            out.arr_val.push_back(std::move(elem));
            skipWs();
            if (pos_ >= s_.size()) return fail(err, "Unterminated array");
            if (s_[pos_] == ']') {
                ++pos_;
                return true;
            }
            if (s_[pos_] != ',') return fail(err, "Expected ',' or ']' in array");
            ++pos_;
        }
    }

    bool parseObject(Value& out, int depth, std::string* err) {
        ++pos_;  // skip '{'
        out = Value{};
        out.type = Type::Object;
        skipWs();
        if (pos_ < s_.size() && s_[pos_] == '}') {
            ++pos_;
            return true;
        }
        while (true) {
            skipWs();
            std::string k;
            if (!parseString(k, err)) return false;
            skipWs();
            if (pos_ >= s_.size() || s_[pos_] != ':') {
                return fail(err, "Expected ':' after object key");
            }
            ++pos_;
            Value v;
            if (!parseValue(v, depth, err)) return false;
            out.obj_val[std::move(k)] = std::move(v);
            skipWs();
            if (pos_ >= s_.size()) return fail(err, "Unterminated object");
            if (s_[pos_] == '}') {
                ++pos_;
                return true;
            }
            if (s_[pos_] != ',') return fail(err, "Expected ',' or '}' in object");
            ++pos_;
        }
    }
};

}  // namespace

const Value* Value::get(const std::string& key) const {
    if (type != Type::Object) return nullptr;
    auto it = obj_val.find(key);
    return it == obj_val.end() ? nullptr : &it->second;
}

bool Value::has(const std::string& key) const {
    return get(key) != nullptr;
}

std::string Value::getString(const std::string& key, const std::string& fallback) const {
    const Value* v = get(key);
    return (v && v->isString()) ? v->str_val : fallback;
}

double Value::getDouble(const std::string& key, double fallback) const {
    const Value* v = get(key);
    return (v && v->isNumber()) ? v->num_val : fallback;
}

int64_t Value::getInt(const std::string& key, int64_t fallback) const {
    const Value* v = get(key);
    return (v && v->isNumber()) ? static_cast<int64_t>(std::llround(v->num_val)) : fallback;
}

bool Value::getBool(const std::string& key, bool fallback) const {
    const Value* v = get(key);
    return (v && v->isBool()) ? v->bool_val : fallback;
}

bool parse(const std::string& input, Value& out, std::string* err) {
    Parser p(input);
    return p.parseRoot(out, err);
}

std::string escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char hex[7];
                    std::snprintf(hex, sizeof(hex), "\\u%04x", static_cast<unsigned>(c));
                    out += hex;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}

Builder::Builder(size_t reserve_bytes) {
    buf_.reserve(reserve_bytes);
}

void Builder::prepareValueSlot() {
    if (pending_key_) {
        pending_key_ = false;
        return;
    }
    if (!first_stack_.empty()) {
        if (!first_stack_.back()) {
            buf_.push_back(',');
        }
        first_stack_.back() = false;
    }
}

void Builder::writeEscaped(const std::string& s) {
    buf_.push_back('"');
    buf_ += escape(s);
    buf_.push_back('"');
}

void Builder::beginObject() {
    prepareValueSlot();
    buf_.push_back('{');
    first_stack_.push_back(true);
}

void Builder::endObject() {
    buf_.push_back('}');
    if (!first_stack_.empty()) first_stack_.pop_back();
}

void Builder::beginArray() {
    prepareValueSlot();
    buf_.push_back('[');
    first_stack_.push_back(true);
}

void Builder::endArray() {
    buf_.push_back(']');
    if (!first_stack_.empty()) first_stack_.pop_back();
}

void Builder::key(const std::string& k) {
    if (!first_stack_.empty()) {
        if (!first_stack_.back()) {
            buf_.push_back(',');
        }
        first_stack_.back() = false;
    }
    writeEscaped(k);
    buf_.push_back(':');
    pending_key_ = true;
}

void Builder::keyValue(const std::string& k, const std::string& v) {
    key(k);
    value(v);
}

void Builder::keyValue(const std::string& k, const char* v) {
    key(k);
    value(v);
}

void Builder::keyValue(const std::string& k, bool v) {
    key(k);
    value(v);
}

void Builder::keyValue(const std::string& k, int v) {
    key(k);
    value(static_cast<int64_t>(v));
}

void Builder::keyValue(const std::string& k, int64_t v) {
    key(k);
    value(v);
}

void Builder::keyValue(const std::string& k, uint32_t v) {
    key(k);
    prepareValueSlot();
    char tmp[32];
    std::snprintf(tmp, sizeof(tmp), "%lu", static_cast<unsigned long>(v));
    buf_ += tmp;
}

void Builder::keyValue(const std::string& k, uint64_t v) {
    key(k);
    prepareValueSlot();
    char tmp[32];
    std::snprintf(tmp, sizeof(tmp), "%llu", static_cast<unsigned long long>(v));
    buf_ += tmp;
}

void Builder::keyValue(const std::string& k, double v, int decimals) {
    key(k);
    value(v, decimals);
}

void Builder::keyNull(const std::string& k) {
    key(k);
    valueNull();
}

void Builder::value(const std::string& v) {
    prepareValueSlot();
    writeEscaped(v);
}

void Builder::value(const char* v) {
    value(v ? std::string(v) : std::string());
}

void Builder::value(bool v) {
    prepareValueSlot();
    buf_ += (v ? "true" : "false");
}

void Builder::value(int64_t v) {
    prepareValueSlot();
    char tmp[32];
    std::snprintf(tmp, sizeof(tmp), "%lld", static_cast<long long>(v));
    buf_ += tmp;
}

void Builder::value(double v, int decimals) {
    prepareValueSlot();
    if (!std::isfinite(v)) {
        buf_ += "null";
        return;
    }
    char fmt[16];
    std::snprintf(fmt, sizeof(fmt), "%%.%df", decimals);
    char tmp[48];
    std::snprintf(tmp, sizeof(tmp), fmt, v);
    buf_ += tmp;
}

void Builder::valueNull() {
    prepareValueSlot();
    buf_ += "null";
}

void Builder::rawKeyValue(const std::string& k, const std::string& raw_json) {
    key(k);
    prepareValueSlot();
    buf_ += raw_json;
}

void Builder::rawElement(const std::string& raw_json) {
    prepareValueSlot();
    buf_ += raw_json;
}

}  // namespace dargy::json
