#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif

#include "runtime.h"
#include "standard.h"
#include "console.h"
#include "vendor/yyjson/yyjson.h"

#include <gc.h>
#include <inttypes.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

typedef struct {
    yyjson_doc* owner;
    yyjson_val* value;
} FlowJson;

static void fail(const char* message)
{
    fprintf(stderr, "FlowLang runtime error: %s\n", message);
    exit(EXIT_FAILURE);
}

static FlowValue string(const void* data, size_t length)
{
    return (FlowValue){0, data, length};
}

static char* text_buffer(size_t length)
{
    char* result = length < SIZE_MAX ? GC_MALLOC_ATOMIC(length + 1) : NULL;
    if (!result)
        fail("Could not allocate text.");
    result[length] = '\0';
    return result;
}

static FlowValue copy_text(const char* source, size_t length)
{
    char* copy = text_buffer(length);
    memcpy(copy, source, length);
    return string(copy, length);
}

static int64_t integer(FlowValue value)
{
    int64_t result;
    memcpy(&result, &value.bits, sizeof(result));
    return result;
}

static double real(FlowValue value)
{
    double result;
    memcpy(&result, &value.bits, sizeof(result));
    return result;
}

static FlowValue number(double real_value)
{
    FlowValue value = {0};
    memcpy(&value.bits, &real_value, sizeof(real_value));
    return value;
}

static FlowValue join(FlowValue left, FlowValue right, int separator)
{
    if (left.length > SIZE_MAX - right.length || left.length + right.length > SIZE_MAX - (size_t)separator)
        fail("Text is too large.");
    size_t length = (size_t)(left.length + right.length) + (size_t)separator;
    char* text = text_buffer(length);
    memcpy(text, left.data, (size_t)left.length);
    if (separator)
        text[left.length] = '/';
    memcpy(text + left.length + separator, right.data, (size_t)right.length);
    return string(text, length);
}

static int separator_at(char character)
{
#ifdef _WIN32
    return character == '/' || character == '\\';
#else
    return character == '/';
#endif
}

#ifdef _WIN32
typedef wchar_t PathCharacter;
#else
typedef char PathCharacter;
#endif

static PathCharacter* native_path(FlowValue path)
{
    if (path.length == 0 || memchr(path.data, 0, (size_t)path.length))
        return NULL;
#ifdef _WIN32
    if (path.length >= INT_MAX)
        return NULL;
    const int units = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.data, (int)path.length, NULL, 0);
    if (units == 0 || units >= INT_MAX)
        return NULL;
    wchar_t* name = flow_allocate(((uint64_t)units + 1) * sizeof(*name));
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.data, (int)path.length, name, units))
        return NULL;
    name[units] = 0;
    return name;
#else
    return (PathCharacter*)copy_text(path.data, (size_t)path.length).data;
#endif
}

static int file_exists(FlowValue path)
{
    const PathCharacter* name = native_path(path);
    if (!name)
        return 0;
#ifdef _WIN32
    const DWORD attributes = GetFileAttributesW(name);
    return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
#else
    struct stat info;
    return stat(name, &info) == 0 && S_ISREG(info.st_mode);
#endif
}

static FlowValue read_file(FlowValue path, const char** error)
{
    const PathCharacter* name = native_path(path);
#ifdef _WIN32
    FILE* file = name ? _wfopen(name, L"rb") : NULL;
#else
    FILE* file = name ? fopen(name, "rb") : NULL;
#endif
    if (!file) {
        *error = "Could not open the input file.";
        return (FlowValue){0};
    }
    size_t used = 0;
    size_t capacity = 4096;
    char* buffer = text_buffer(capacity);
    for (;;) {
        used += fread(buffer + used, 1, capacity - used, file);
        if (used != capacity)
            break;
        if (capacity > SIZE_MAX / 2)
            fail("File is too large.");
        capacity *= 2;
        char* expanded = GC_REALLOC(buffer, capacity + 1);
        if (!expanded)
            fail("Could not allocate file contents.");
        buffer = expanded;
    }
    const int failed = ferror(file);
    fclose(file);
    if (failed) {
        *error = "Could not read the input file.";
        return (FlowValue){0};
    }
    buffer[used] = 0;
    return string(buffer, used);
}

static int write_file(FlowValue path, FlowValue text)
{
    const PathCharacter* name = native_path(path);
    if (!name)
        return 0;
#ifdef _WIN32
    wchar_t absolute[MAX_PATH];
    wchar_t temporary[MAX_PATH];
    wchar_t* filename = NULL;
    const DWORD length = GetFullPathNameW(name, MAX_PATH, absolute, &filename);
    if (!length || length >= MAX_PATH || !filename)
        return 0;
    const wchar_t first = *filename;
    *filename = 0;
    if (!GetTempFileNameW(absolute, L"flw", 0, temporary))
        return 0;
    *filename = first;
    FILE* file = _wfopen(temporary, L"wb");
#else
    const char* separator = strrchr(name, '/');
    const size_t directory = separator ? (size_t)(separator - name) + 1 : 0;
    static const char suffix[] = ".flowlang-XXXXXX";
    char* temporary = text_buffer(directory + sizeof(suffix) - 1);
    memcpy(temporary, name, directory);
    memcpy(temporary + directory, suffix, sizeof(suffix));
    const int descriptor = mkstemp(temporary);
    if (descriptor < 0)
        return 0;
    FILE* file = fdopen(descriptor, "wb");
    if (!file)
        close(descriptor);
#endif
    int success = 0;
    if (file) {
        const size_t written = fwrite(text.data, 1, (size_t)text.length, file);
        success = fclose(file) == 0 && written == text.length;
    }
#ifdef _WIN32
    if (success && MoveFileExW(temporary, absolute, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return 1;
    DeleteFileW(temporary);
#else
    if (success && rename(temporary, name) == 0)
        return 1;
    unlink(temporary);
#endif
    return 0;
}

static void* json_alloc(void* context, size_t size)
{
    (void)context;
    return GC_MALLOC(size);
}

static void* json_realloc(void* context, void* pointer, size_t old_size, size_t size)
{
    (void)context;
    (void)old_size;
    return GC_REALLOC(pointer, size);
}

static void json_free(void* context, void* pointer)
{
    (void)context;
    GC_FREE(pointer);
}

static const yyjson_alc json_allocator = {json_alloc, json_realloc, json_free, NULL};

static FlowJson* json_handle(yyjson_doc* owner, yyjson_val* value)
{
    if (!value)
        return NULL;
    FlowJson* handle = flow_allocate(sizeof(*handle));
    *handle = (FlowJson){owner, value};
    return handle;
}

static int json_integer(yyjson_val* value)
{
    return yyjson_is_sint(value) || (yyjson_is_uint(value) && yyjson_get_uint(value) <= INT64_MAX);
}

void flow_standard_call(int builtin, const FlowValue* arguments, FlowValue* result)
{
    const FlowValue left = arguments[0];
    const FlowValue right = arguments[1];
    const char* bytes = left.data;
    const int64_t index = integer(right);
    FlowValue output = {0};
    const FlowJson* json = NULL;
    yyjson_val* value = NULL;
    if (builtin >= FLOW_JSON_IS_VALID && builtin <= FLOW_JSON_STRINGIFY) {
        json = left.data;
        value = json ? json->value : NULL;
    }

    switch ((FlowBuiltin)builtin) {
    case FLOW_CONSOLE_WRITE:
        flow_console_part(FLOW_CONSOLE_TEXT, 0, left.data, left.length);
        break;
    case FLOW_CONSOLE_READ_LINE:
        flow_console_read(&output);
        break;
    case FLOW_CONSOLE_END_OF_INPUT:
        output.bits = flow_console_eof();
        break;
    case FLOW_CONSOLE_FLUSH:
        fflush(stdout);
        break;
    case FLOW_TEXT_LENGTH:
        output.bits = left.length;
        break;
    case FLOW_TEXT_CONTAINS:
        if (right.length <= left.length)
            for (size_t i = 0; i <= left.length - right.length; ++i) {
                if (memcmp(bytes + i, right.data, (size_t)right.length) == 0) {
                    output.bits = 1;
                    break;
                }
            }
        break;
    case FLOW_TEXT_STARTS_WITH:
    case FLOW_TEXT_ENDS_WITH:
        if (right.length <= left.length) {
            const size_t start = builtin == FLOW_TEXT_STARTS_WITH ? 0 : (size_t)(left.length - right.length);
            output.bits = memcmp(bytes + start, right.data, (size_t)right.length) == 0;
        }
        break;
    case FLOW_TEXT_CONCAT:
        output = join(left, right, 0);
        break;
    case FLOW_TEXT_SLICE: {
        int64_t count = integer(arguments[2]);
        if (index < 0 || count < 0 || (uint64_t)index > left.length ||
            (uint64_t)count > left.length - (uint64_t)index)
            fail("Text.Slice range is out of bounds.");
        output = copy_text(bytes + index, (size_t)count);
        break;
    }
    case FLOW_TEXT_FROM_INTEGER: {
        char buffer[32];
        const int length = snprintf(buffer, sizeof(buffer), "%" PRId64, integer(left));
        char* copy = text_buffer((size_t)length);
        memcpy(copy, buffer, (size_t)length);
        output = string(copy, (size_t)length);
        break;
    }
    case FLOW_MATH_ABS: output = number(fabs(real(left))); break;
    case FLOW_MATH_MIN: output = number(fmin(real(left), real(right))); break;
    case FLOW_MATH_MAX: output = number(fmax(real(left), real(right))); break;
    case FLOW_MATH_SQRT: output = number(sqrt(real(left))); break;
    case FLOW_MATH_ROUND: output = number(round(real(left))); break;
    case FLOW_FILE_EXISTS: output.bits = file_exists(left); break;
    case FLOW_FILE_READ_TEXT:
    case FLOW_FILE_TRY_READ_TEXT: {
        const char* error = NULL;
        output = read_file(left, &error);
        if (error && builtin == FLOW_FILE_READ_TEXT)
            fail(error);
        if (error)
            output = string(error, strlen(error));
        else
            output.bits = 1;
        break;
    }
    case FLOW_FILE_WRITE_TEXT: output.bits = write_file(left, right); break;
    case FLOW_PATH_JOIN: {
        const char* name = right.data;
        const int absolute = right.length && separator_at(name[0]);
#ifdef _WIN32
        const int drive = right.length >= 2 && name[1] == ':';
#else
        const int drive = 0;
#endif
        output = !left.length || absolute || drive ? right : !right.length ? left :
            join(left, right, !separator_at(bytes[left.length - 1]));
        break;
    }
    case FLOW_PATH_FILE_NAME:
    case FLOW_PATH_EXTENSION: {
        size_t first = (size_t)left.length;
        while (first && !separator_at(bytes[first - 1]))
            --first;
        if (builtin == FLOW_PATH_EXTENSION) {
            size_t dot = (size_t)left.length;
            while (dot > first && bytes[dot - 1] != '.')
                --dot;
            first = dot > first + 1 ? dot - 1 : (size_t)left.length;
        }
        output = copy_text(bytes + first, (size_t)left.length - first);
        break;
    }
    case FLOW_JSON_PARSE:
    case FLOW_JSON_TRY_PARSE: {
        yyjson_read_err error;
        yyjson_doc* doc = yyjson_read_opts((char*)bytes, (size_t)left.length, 0, &json_allocator, &error);
        if (doc) {
            output.bits = 1;
            output.data = json_handle(doc, yyjson_doc_get_root(doc));
        } else if (builtin == FLOW_JSON_TRY_PARSE) {
            const char* details = error.msg ? error.msg : "Invalid JSON.";
            output = string(details, strlen(details));
        }
        break;
    }
    case FLOW_JSON_IS_VALID: output.bits = value != NULL; break;
    case FLOW_JSON_IS_OBJECT: output.bits = yyjson_is_obj(value); break;
    case FLOW_JSON_IS_ARRAY: output.bits = yyjson_is_arr(value); break;
    case FLOW_JSON_IS_STRING: output.bits = yyjson_is_str(value); break;
    case FLOW_JSON_IS_INTEGER: output.bits = json_integer(value); break;
    case FLOW_JSON_IS_BOOL: output.bits = yyjson_is_bool(value); break;
    case FLOW_JSON_IS_NULL: output.bits = yyjson_is_null(value); break;
    case FLOW_JSON_GET:
        if (value)
            output.data = json_handle(json->owner, yyjson_obj_getn(value, right.data, (size_t)right.length));
        break;
    case FLOW_JSON_AT:
        if (value && index >= 0 && (uint64_t)index <= SIZE_MAX)
            output.data = json_handle(json->owner, yyjson_arr_get(value, (size_t)index));
        break;
    case FLOW_JSON_STRING:
        if (!yyjson_is_str(value))
            fail("Json.String requires a JSON string.");
        output = copy_text(yyjson_get_str(value), yyjson_get_len(value));
        break;
    case FLOW_JSON_INTEGER:
        if (!json_integer(value))
            fail("Json.Integer requires a signed 64-bit JSON integer.");
        output.bits = (uint64_t)yyjson_get_sint(value);
        break;
    case FLOW_JSON_BOOL:
        if (!yyjson_is_bool(value))
            fail("Json.Bool requires a JSON boolean.");
        output.bits = yyjson_get_bool(value);
        break;
    case FLOW_JSON_ITEMS: {
        if (!yyjson_is_arr(value))
            fail("Json.Items requires a JSON array.");
        void* items = flow_collection_new(sizeof(FlowJson*), 0);
        yyjson_arr_iter iterator = yyjson_arr_iter_with(value);
        yyjson_val* item;
        while ((item = yyjson_arr_iter_next(&iterator))) {
            FlowJson* handle = json_handle(json->owner, item);
            *(FlowJson**)flow_collection_append(items) = handle;
        }
        output.data = items;
        break;
    }
    case FLOW_JSON_STRINGIFY: {
        if (!value)
            fail("Json.Stringify requires a valid JSON value.");
        size_t length = 0;
        const char* text = yyjson_val_write_opts(value, 0, &json_allocator, &length, NULL);
        if (!text)
            fail("Json.Stringify could not write the value.");
        output = string(text, length);
        break;
    }
    }
    *result = output;
}
