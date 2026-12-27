#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace dargy::json {

enum class Type {
    Null,
    Bool,
    Number,
    String,
    Array,
    Object
};

struct Value {
    Type type = Type::Null;
    bool bool_val = false;
    double num_val = 0.0;
    std::string str_val;
    std::vector<Value> arr_val;
    std::map<std::string, Value> obj_val;

    bool isNull() const { return type == Type::Null; }
    bool isBool() const { return type == Type::Bool; }
    bool isNumber() const { return type == Type::Number; }
    bool isString() const { return type == Type::String; }
    bool isArray() const { return type == Type::Array; }
    bool isObject() const { return type == Type::Object; }

    const Value* get(const std::string& key) const;
    std::string getString(const std::string& key, const std::string& fallback = "") const;
    double getDouble(const std::string& key, double fallback = 0.0) const;
    int64_t getInt(const std::string& key, int64_t fallback = 0) const;
    bool getBool(const std::string& key, bool fallback = false) const;
    bool has(const std::string& key) const;
};

// Strict bounded recursive-descent JSON parser (max nesting depth = 12).
bool parse(const std::string& input, Value& out, std::string* err = nullptr);

// Escapes string safely for JSON output.
std::string escape(const std::string& s);

// Lightweight streaming-style string JSON builder for deterministic low-heap output.
class Builder {
public:
    explicit Builder(size_t reserve_bytes = 512);

    void beginObject();
    void endObject();
    void beginArray();
    void endArray();

    void key(const std::string& k);
    void keyValue(const std::string& k, const std::string& v);
    void keyValue(const std::string& k, const char* v);
    void keyValue(const std::string& k, bool v);
    void keyValue(const std::string& k, int v);
    void keyValue(const std::string& k, int64_t v);
    void keyValue(const std::string& k, uint32_t v);
    void keyValue(const std::string& k, uint64_t v);
    void keyValue(const std::string& k, double v, int decimals = 2);
    void keyNull(const std::string& k);

    void value(const std::string& v);
    void value(const char* v);
    void value(bool v);
    void value(int64_t v);
    void value(double v, int decimals = 2);
    void valueNull();

    void rawKeyValue(const std::string& k, const std::string& raw_json);
    void rawElement(const std::string& raw_json);

    const std::string& str() const { return buf_; }
    std::string take() { return std::move(buf_); }

private:
    void prepareValueSlot();
    void writeEscaped(const std::string& s);

    std::string buf_;
    std::vector<bool> first_stack_;
    bool pending_key_ = false;
};

}  // namespace dargy::json
