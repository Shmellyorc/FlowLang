#pragma once

#include "document/document.h"
#include "runtime/standard.h"

#include <array>
#include <span>

namespace flow {

struct BuiltinParameter {
    std::string_view name;
    Type type = Type::Void;
};

struct Builtin {
    FlowBuiltin id;
    std::string_view name;
    std::string_view result;
    std::array<BuiltinParameter, 3> parameters;

    std::span<const BuiltinParameter> arguments() const
    {
        std::size_t count = 0;
        while (count < parameters.size() && parameters[count].type != Type::Void)
            ++count;
        return {parameters.data(), count};
    }
};

inline constexpr Builtin builtins[]{
    {FLOW_CONSOLE_WRITE, "Console.Write", "void", {{{"text", Type::String}}}},
    {FLOW_CONSOLE_READ_LINE, "Console.ReadLine", "string", {}},
    {FLOW_CONSOLE_END_OF_INPUT, "Console.EndOfInput", "bool", {}},
    {FLOW_CONSOLE_FLUSH, "Console.Flush", "void", {}},
    {FLOW_TEXT_LENGTH, "Text.Length", "i64", {{{"text", Type::String}}}},
    {FLOW_TEXT_CONTAINS, "Text.Contains", "bool", {{{"text", Type::String}, {"part", Type::String}}}},
    {FLOW_TEXT_STARTS_WITH, "Text.StartsWith", "bool", {{{"text", Type::String}, {"prefix", Type::String}}}},
    {FLOW_TEXT_ENDS_WITH, "Text.EndsWith", "bool", {{{"text", Type::String}, {"suffix", Type::String}}}},
    {FLOW_TEXT_CONCAT, "Text.Concat", "string", {{{"left", Type::String}, {"right", Type::String}}}},
    {FLOW_TEXT_SLICE, "Text.Slice", "string", {{{"text", Type::String}, {"start", Type::Integer}, {"count", Type::Integer}}}},
    {FLOW_TEXT_FROM_INTEGER, "Text.FromInteger", "string", {{{"value", Type::Integer}}}},
    {FLOW_MATH_ABS, "Math.Abs", "f64", {{{"value", Type::F64}}}},
    {FLOW_MATH_MIN, "Math.Min", "f64", {{{"left", Type::F64}, {"right", Type::F64}}}},
    {FLOW_MATH_MAX, "Math.Max", "f64", {{{"left", Type::F64}, {"right", Type::F64}}}},
    {FLOW_MATH_SQRT, "Math.Sqrt", "f64", {{{"value", Type::F64}}}},
    {FLOW_MATH_ROUND, "Math.Round", "f64", {{{"value", Type::F64}}}},
    {FLOW_FILE_EXISTS, "File.Exists", "bool", {{{"path", Type::String}}}},
    {FLOW_FILE_READ_TEXT, "File.ReadText", "string", {{{"path", Type::String}}}},
    {FLOW_FILE_TRY_READ_TEXT, "File.TryReadText", "Result<string, string>", {{{"path", Type::String}}}},
    {FLOW_FILE_WRITE_TEXT, "File.WriteText", "bool", {{{"path", Type::String}, {"text", Type::String}}}},
    {FLOW_PATH_JOIN, "Path.Join", "string", {{{"folder", Type::String}, {"name", Type::String}}}},
    {FLOW_PATH_FILE_NAME, "Path.FileName", "string", {{{"path", Type::String}}}},
    {FLOW_PATH_EXTENSION, "Path.Extension", "string", {{{"path", Type::String}}}},
    {FLOW_JSON_PARSE, "Json.Parse", "json", {{{"text", Type::String}}}},
    {FLOW_JSON_TRY_PARSE, "Json.TryParse", "Result<json, string>", {{{"text", Type::String}}}},
    {FLOW_JSON_IS_VALID, "Json.IsValid", "bool", {{{"value", Type::Json}}}},
    {FLOW_JSON_IS_OBJECT, "Json.IsObject", "bool", {{{"value", Type::Json}}}},
    {FLOW_JSON_IS_ARRAY, "Json.IsArray", "bool", {{{"value", Type::Json}}}},
    {FLOW_JSON_IS_STRING, "Json.IsString", "bool", {{{"value", Type::Json}}}},
    {FLOW_JSON_IS_INTEGER, "Json.IsInteger", "bool", {{{"value", Type::Json}}}},
    {FLOW_JSON_IS_BOOL, "Json.IsBool", "bool", {{{"value", Type::Json}}}},
    {FLOW_JSON_IS_NULL, "Json.IsNull", "bool", {{{"value", Type::Json}}}},
    {FLOW_JSON_GET, "Json.Get", "json", {{{"object", Type::Json}, {"key", Type::String}}}},
    {FLOW_JSON_AT, "Json.At", "json", {{{"array", Type::Json}, {"index", Type::Integer}}}},
    {FLOW_JSON_STRING, "Json.String", "string", {{{"value", Type::Json}}}},
    {FLOW_JSON_INTEGER, "Json.Integer", "i64", {{{"value", Type::Json}}}},
    {FLOW_JSON_BOOL, "Json.Bool", "bool", {{{"value", Type::Json}}}},
    {FLOW_JSON_ITEMS, "Json.Items", "List<json>", {{{"array", Type::Json}}}},
    {FLOW_JSON_STRINGIFY, "Json.Stringify", "string", {{{"value", Type::Json}}}},
};

} // namespace flow
