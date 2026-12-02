#pragma once

#include "document/document.h"
#include "runtime/standard.h"

#include <array>
#include <span>

namespace flow {

struct BuiltinParameter {
    std::string_view name;
    Type type = Type::Void;
    std::string_view extendedType;
    std::string_view initializer;

    DeclaredType declaredType() const
    {
        return extendedType.empty() ? DeclaredType(type) : DeclaredType(std::string(extendedType));
    }
};

struct Builtin {
    FlowBuiltin id;
    std::string_view name;
    std::string_view result;
    std::array<BuiltinParameter, 9> parameters;

    std::span<const BuiltinParameter> arguments() const
    {
        std::size_t count = 0;
        while (count < parameters.size() && !parameters[count].name.empty())
            ++count;
        return {parameters.data(), count};
    }
};

inline constexpr bool isGameBuiltin(std::size_t id)
{
    return id >= FLOW_GAME_OPEN && id <= FLOW_GAME_GRAPHICS_ADAPTER;
}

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
    {FLOW_TEXT_TRIM, "Text.Trim", "string", {{{"text", Type::String}}}},
    {FLOW_TEXT_UPPER, "Text.Upper", "string", {{{"text", Type::String}}}},
    {FLOW_TEXT_LOWER, "Text.Lower", "string", {{{"text", Type::String}}}},
    {FLOW_TEXT_INDEX_OF, "Text.IndexOf", "i64", {{{"text", Type::String}, {"part", Type::String}}}},
    {FLOW_TEXT_REPLACE, "Text.Replace", "string", {{{"text", Type::String}, {"find", Type::String}, {"replacement", Type::String}}}},
    {FLOW_TEXT_REPEAT, "Text.Repeat", "string", {{{"text", Type::String}, {"count", Type::Integer}}}},
    {FLOW_CONVERT_INTEGER, "Convert.ToInteger", "i64", {{{"text", Type::String}, {"fallback", Type::Integer}}}},
    {FLOW_CONVERT_NUMBER, "Convert.ToNumber", "f64", {{{"text", Type::String}, {"fallback", Type::F64, {}, "0.0"}}}},
    {FLOW_CONVERT_BOOLEAN, "Convert.ToBoolean", "bool", {{{"text", Type::String}, {"fallback", Type::Boolean}}}},
    {FLOW_CONVERT_FROM_BOOL, "Convert.BooleanToText", "string", {{{"value", Type::Boolean}}}},
    {FLOW_CONVERT_FROM_NUMBER, "Convert.NumberToText", "string", {{{"value", Type::F64}}}},
    {FLOW_FILE_READ_BYTES, "File.ReadBytes", "List<u8>", {{{"path", Type::String}}}},
    {FLOW_FILE_WRITE_BYTES, "File.WriteBytes", "bool", {{{"path", Type::String}, {"bytes", Type::Void, "List<u8>"}}}},
    {FLOW_PATH_PARENT, "Path.Parent", "string", {{{"path", Type::String}}}},
    {FLOW_PATH_STEM, "Path.Stem", "string", {{{"path", Type::String}}}},
    {FLOW_PATH_ABSOLUTE, "Path.IsAbsolute", "bool", {{{"path", Type::String}}}},
    {FLOW_PATH_SEPARATOR, "Path.Separator", "string", {}},
    {FLOW_PATH_CHANGE_EXTENSION, "Path.ChangeExtension", "string", {{{"path", Type::String}, {"extension", Type::String}}}},
    {FLOW_MATH_FLOOR, "Math.Floor", "f64", {{{"value", Type::F64}}}},
    {FLOW_MATH_CEIL, "Math.Ceiling", "f64", {{{"value", Type::F64}}}},
    {FLOW_MATH_TRUNC, "Math.Truncate", "f64", {{{"value", Type::F64}}}},
    {FLOW_MATH_SIN, "Math.Sin", "f64", {{{"value", Type::F64}}}},
    {FLOW_MATH_COS, "Math.Cos", "f64", {{{"value", Type::F64}}}},
    {FLOW_MATH_TAN, "Math.Tan", "f64", {{{"value", Type::F64}}}},
    {FLOW_MATH_EXP, "Math.Exp", "f64", {{{"value", Type::F64}}}},
    {FLOW_MATH_LOG, "Math.Log", "f64", {{{"value", Type::F64}}}},
    {FLOW_MATH_LOG10, "Math.Log10", "f64", {{{"value", Type::F64}}}},
    {FLOW_MATH_ATAN2, "Math.Atan2", "f64", {{{"y", Type::F64}, {"x", Type::F64}}}},
    {FLOW_MATH_POW, "Math.Power", "f64", {{{"base", Type::F64}, {"exponent", Type::F64}}}},
    {FLOW_MATH_RANDOM, "Math.Random", "f64", {}},
    {FLOW_TEXT_CHARACTER_COUNT, "Text.CharacterCount", "i64", {{{"text", Type::String}}}},
    {FLOW_TEXT_SLICE_CHARACTERS, "Text.SliceCharacters", "string", {{{"text", Type::String}, {"start", Type::Integer}, {"count", Type::Integer}}}},
    {FLOW_TEXT_FROM_CODE_POINT, "Text.FromCodePoint", "string", {{{"codePoint", Type::Integer}}}},
    {FLOW_TEXT_COMPARE, "Text.Compare", "i64", {{{"left", Type::String}, {"right", Type::String}}}},
    {FLOW_SAVE_EXISTS, "Save.Exists", "bool", {{{"application", Type::String}, {"slot", Type::String}}}},
    {FLOW_SAVE_READ, "Save.ReadText", "Result<string, string>", {{{"application", Type::String}, {"slot", Type::String}}}},
    {FLOW_SAVE_WRITE, "Save.WriteText", "Result<string, string>",
        {{{"application", Type::String}, {"slot", Type::String}, {"text", Type::String}}}},
    {FLOW_JSON_QUOTE, "Json.Quote", "string", {{{"text", Type::String}}}},
    {FLOW_PATH_ASSET, "Path.Asset", "string", {{{"relativePath", Type::String}}}},
    {FLOW_TEXT_UPPER_UNICODE, "Text.UpperUnicode", "string", {{{"text", Type::String}}}},
    {FLOW_TEXT_LOWER_UNICODE, "Text.LowerUnicode", "string", {{{"text", Type::String}}}},
    {FLOW_TEXT_TRIM_UNICODE, "Text.TrimUnicode", "string", {{{"text", Type::String}}}},
    {FLOW_TEXT_GRAPHEME_COUNT, "Text.GraphemeCount", "i64", {{{"text", Type::String}}}},
    {FLOW_TEXT_SLICE_GRAPHEMES, "Text.SliceGraphemes", "string",
        {{{"text", Type::String}, {"start", Type::Integer}, {"count", Type::Integer}}}},
    {FLOW_TEXT_FORMAT_NUMBER, "Text.FormatNumber", "string",
        {{{"value", Type::F64}, {"locale", Type::String}, {"decimals", Type::Integer, {}, "2"}}}},
    {FLOW_INSPECT_ENABLED, "Inspect.Enabled", "bool", {}},
    {FLOW_INSPECT_ACTOR, "Inspect.Actor", "void", {{{"id", Type::String}, {"definition", Type::String}, {"values", Type::String}}}},
    {FLOW_INSPECT_REMOVE_ACTOR, "Inspect.RemoveActor", "void", {{{"id", Type::String}}}},
    {FLOW_INSPECT_OVERLAY, "Inspect.OverlayEnabled", "bool", {{{"overlay", Type::String}}}},
    {FLOW_GAME_OPEN, "GameWindow.Open", "bool", {{{"width", Type::Integer, {}, "0"}, {"height", Type::Integer, {}, "0"},
        {"title", Type::String, {}, "\"\""}, {"mode", Type::String, {}, "\"\""}, {"display", Type::Integer, {}, "-1"}}}},
    {FLOW_GAME_RESIZABLE, "GameWindow.SetResizable", "bool", {{{"enabled", Type::Boolean}}}},
    {FLOW_GAME_VSYNC, "GameWindow.SetVSync", "bool", {{{"enabled", Type::Boolean}}}},
    {FLOW_GAME_HIGH_DPI, "GameWindow.SetHighDpi", "bool", {{{"enabled", Type::Boolean}}}},
    {FLOW_GAME_LINUX_BACKEND, "GameWindow.SetLinuxBackend", "bool", {{{"backend", Type::String}}}},
    {FLOW_GAME_LETTERBOX, "Draw2D.LetterboxColor", "void", {{{"rgba", Type::Integer}}}},
    {FLOW_GAME_SET_RENDERER, "GameWindow.SetRenderer", "bool", {{{"renderer", Type::String}}}},
    {FLOW_GAME_RENDERER, "GameWindow.Renderer", "string", {}},
    {FLOW_GAME_GRAPHICS_ADAPTER, "GameWindow.GraphicsAdapter", "string", {}},
    {FLOW_GAME_MODE, "GameWindow.Mode", "string", {}},
    {FLOW_GAME_SET_MODE, "GameWindow.SetMode", "bool", {{{"mode", Type::String}, {"display", Type::Integer, {}, "0"}}}},
    {FLOW_GAME_DISPLAY, "GameWindow.MoveToDisplay", "bool", {{{"display", Type::Integer}}}},
    {FLOW_GAME_BACKEND, "GameWindow.Backend", "string", {}},
    {FLOW_GAME_RESIZE, "GameWindow.Resize", "bool", {{{"width", Type::Integer}, {"height", Type::Integer}}}},
    {FLOW_GAME_MOUSE_X, "GameWindow.MouseX", "f64", {}},
    {FLOW_GAME_MOUSE_Y, "GameWindow.MouseY", "f64", {}},
    {FLOW_GAME_MOUSE_INSIDE, "GameWindow.MouseInViewport", "bool", {}},
    {FLOW_GAME_MOUSE_PRESSED, "GameWindow.MousePressed", "bool", {{{"button", Type::String, {}, "\"left\""}}}},
    {FLOW_GAME_VIEWPORT_WIDTH, "Draw2D.ViewportWidth", "i64", {}},
    {FLOW_GAME_VIEWPORT_HEIGHT, "Draw2D.ViewportHeight", "i64", {}},
    {FLOW_GAME_VIEWPORT_FILTER, "Draw2D.ViewportFilter", "bool", {{{"filter", Type::String}}}},
    {FLOW_GAME_CLOSE, "GameWindow.Close", "void", {}},
    {FLOW_GAME_POLL, "GameWindow.Poll", "bool", {}},
    {FLOW_GAME_DOWN, "GameWindow.KeyDown", "bool", {{{"key", Type::String}}}},
    {FLOW_GAME_PRESSED, "GameWindow.KeyPressed", "bool", {{{"key", Type::String}}}},
    {FLOW_GAME_ERROR, "GameWindow.Error", "string", {}},
    {FLOW_GAME_VIEWPORT, "Draw2D.Viewport", "void", {{{"width", Type::Integer}, {"height", Type::Integer}, {"scale", Type::String, {}, "\"\""}}}},
    {FLOW_GAME_CAMERA, "Draw2D.Camera", "void", {{{"x", Type::F64}, {"y", Type::F64}, {"zoom", Type::F64, {}, "1.0"}}}},
    {FLOW_GAME_LOAD, "Draw2D.LoadTexture", "i64", {{{"asset", Type::String}, {"filter", Type::String, {}, "\"\""}}}},
    {FLOW_GAME_UNLOAD, "Draw2D.UnloadTexture", "void", {{{"texture", Type::Integer}}}},
    {FLOW_GAME_BEGIN, "Draw2D.Begin", "bool", {{{"rgba", Type::Integer}}}},
    {FLOW_GAME_SPRITE, "Draw2D.Sprite", "void", {{{"texture", Type::Integer},
        {"sourceX", Type::F64}, {"sourceY", Type::F64}, {"sourceWidth", Type::F64}, {"sourceHeight", Type::F64},
        {"x", Type::F64}, {"y", Type::F64}, {"width", Type::F64}, {"height", Type::F64}}}},
    {FLOW_GAME_RECT, "Draw2D.Rectangle", "void", {{{"x", Type::F64}, {"y", Type::F64},
        {"width", Type::F64}, {"height", Type::F64}, {"rgba", Type::Integer}}}},
    {FLOW_GAME_PRESENT, "Draw2D.Present", "void", {}},
    {FLOW_PATH_ASSET_ON_DISK, "Path.AssetOnDisk", "string", {{{"relativePath", Type::String}}}},
};

} // namespace flow
