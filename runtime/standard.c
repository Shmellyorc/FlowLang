#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#elif !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include "runtime.h"
#include "standard.h"
#include "assetpack.h"
#include "console.h"
#include "vendor/yyjson/yyjson.h"

#include <gc.h>
#include <utf8proc.h>
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif
#ifdef __APPLE__
#include <mach-o/dyld.h>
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
    if (length)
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

static FlowPack* asset_pack;

static int virtual_asset(FlowValue path)
{
    return path.length >= 8 && memcmp(path.data, "asset://", 8) == 0;
}

static const FlowPackFile* find_packed(FlowValue path)
{
    if (!asset_pack || !path.length)
        return NULL;
    const size_t prefix = virtual_asset(path) ? 8 : 0;
    return flow_pack_find(asset_pack, (const char*)path.data + prefix, (size_t)path.length - prefix);
}

static int file_exists(FlowValue path)
{
    if (find_packed(path))
        return 1;
    if (virtual_asset(path))
        return 0;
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
    const FlowPackFile* entry = find_packed(path);
    if (entry || virtual_asset(path)) {
        if (!entry) {
            *error = "The requested asset is not in the published pack.";
            return (FlowValue){0};
        }
        const uint64_t length = flow_pack_file_size(entry);
        if (length >= SIZE_MAX) {
            *error = "The packed asset is too large.";
            return (FlowValue){0};
        }
        char* contents = text_buffer((size_t)length);
        return flow_pack_read(asset_pack, entry, (uint8_t*)contents, error)
            ? string(contents, (size_t)length) : (FlowValue){0};
    }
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
    if (virtual_asset(path))
        return 0;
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

static size_t find_text(FlowValue text, FlowValue part, size_t start)
{
    if (start > text.length || part.length > text.length - start)
        return SIZE_MAX;
    if (!part.length)
        return start;
    for (size_t i = start; i <= text.length - part.length; ++i)
        if (memcmp((const char*)text.data + i, part.data, (size_t)part.length) == 0)
            return i;
    return SIZE_MAX;
}

static FlowValue replace_text(FlowValue source, FlowValue part, FlowValue replacement)
{
    if (!part.length)
        return source;
    size_t matches = 0;
    for (size_t at = find_text(source, part, 0); at != SIZE_MAX;
         at = find_text(source, part, at + (size_t)part.length))
        ++matches;
    if (!matches)
        return source;
    const size_t kept = (size_t)source.length - matches * (size_t)part.length;
    if (replacement.length > (SIZE_MAX - kept) / matches)
        fail("Replacement text is too large.");
    const size_t size = kept + matches * (size_t)replacement.length;
    char* output = text_buffer(size);
    const char* bytes = source.data;
    size_t read = 0, written = 0;
    for (size_t at = find_text(source, part, 0); at != SIZE_MAX; at = find_text(source, part, read)) {
        memcpy(output + written, bytes + read, at - read);
        written += at - read;
        if (replacement.length)
            memcpy(output + written, replacement.data, (size_t)replacement.length);
        written += (size_t)replacement.length;
        read = at + (size_t)part.length;
    }
    memcpy(output + written, bytes + read, (size_t)source.length - read);
    return string(output, size);
}

static int ascii_space(unsigned char value)
{
    return value == ' ' || (value >= '\t' && value <= '\r');
}

static FlowValue trimmed(FlowValue value)
{
    const char* text = value.data;
    size_t first = 0, last = (size_t)value.length;
    while (first < last && ascii_space((unsigned char)text[first]))
        ++first;
    while (first < last && ascii_space((unsigned char)text[last - 1]))
        --last;
    return string(text ? text + first : "", last - first);
}

static size_t path_root(const char* path, size_t length)
{
    if (!length)
        return 0;
    if (length >= 8 && memcmp(path, "asset://", 8) == 0)
        return 8;
#ifdef _WIN32
    if (length >= 3 && path[1] == ':' && separator_at(path[2]))
        return 3;
    if (length >= 2 && separator_at(path[0]) && separator_at(path[1])) {
        size_t end = 2;
        for (int component = 0; component < 2; ++component) {
            while (end < length && !separator_at(path[end]))
                ++end;
            if (end < length)
                ++end;
        }
        return end;
    }
#endif
    return separator_at(path[0]) ? 1 : 0;
}

static size_t extension_offset(const char* path, size_t length)
{
    size_t first = length, dot = length;
    while (first && !separator_at(path[first - 1]))
        --first;
    while (dot > first && path[dot - 1] != '.')
        --dot;
    return dot > first + 1 ? dot - 1 : length;
}

static int save_name(FlowValue value)
{
    const unsigned char* name = value.data;
    if (!value.length || value.length > 64)
        return 0;
    for (size_t i = 0; i < value.length; ++i) {
        const unsigned char ch = name[i];
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
              (ch >= '0' && ch <= '9') || ch == '-' || ch == '_'))
            return 0;
    }
    return 1;
}

#ifdef _WIN32
static FlowValue utf8_path(const wchar_t* wide, DWORD length)
{
    const int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, (int)length, NULL, 0, NULL, NULL);
    if (bytes <= 0)
        return (FlowValue){0};
    char* result = text_buffer((size_t)bytes);
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, (int)length, result, bytes, NULL, NULL))
        return (FlowValue){0};
    return string(result, (size_t)bytes);
}

static FlowValue save_environment_path(const wchar_t* variable)
{
    const DWORD capacity = GetEnvironmentVariableW(variable, NULL, 0);
    if (!capacity || capacity > INT_MAX)
        return (FlowValue){0};
    wchar_t* wide = flow_allocate((uint64_t)capacity * sizeof(*wide));
    const DWORD length = GetEnvironmentVariableW(variable, wide, capacity);
    return !length || length >= capacity ? (FlowValue){0} : utf8_path(wide, length);
}
#endif

static FlowValue executable_path(void)
{
#ifdef _WIN32
    for (DWORD capacity = 512; capacity <= 32768; capacity *= 2) {
        wchar_t* path = flow_allocate((uint64_t)capacity * sizeof(*path));
        const DWORD length = GetModuleFileNameW(NULL, path, capacity);
        if (!length)
            break;
        if (length < capacity)
            return utf8_path(path, length);
    }
#elif defined(__APPLE__)
    uint32_t capacity = 1024;
    char* path = text_buffer(capacity);
    if (_NSGetExecutablePath(path, &capacity) == 0)
        return string(path, strlen(path));
    path = text_buffer(capacity);
    if (_NSGetExecutablePath(path, &capacity) == 0)
        return string(path, strlen(path));
#else
    for (size_t capacity = 1024; capacity <= 65536; capacity *= 2) {
        char* path = text_buffer(capacity);
        const ssize_t length = readlink("/proc/self/exe", path, capacity);
        if (length < 0)
            break;
        if ((size_t)length < capacity)
            return string(path, (size_t)length);
    }
#endif
    return (FlowValue){0};
}

static FlowValue asset_root_override;
static FlowValue save_root_override;

void flow_standard_set_path_overrides(const char* assets, uint64_t assets_length, const char* saves, uint64_t saves_length)
{
    asset_root_override = string(assets, assets_length);
    save_root_override = string(saves, saves_length);
}

static void close_asset_pack(void)
{
    flow_pack_close(asset_pack);
}

void flow_mount_asset_pack(const char* name, const uint8_t* key)
{
    const FlowValue executable = executable_path();
    const char* path = executable.data;
    size_t end = (size_t)executable.length;
    while (end && !separator_at(path[end - 1]))
        --end;
    if (!end)
        fail("Could not determine where the application asset pack belongs.");
    const FlowValue location = join(string(path, end), string(name, strlen(name)), 0);
    const PathCharacter* filename = native_path(location);
#ifdef _WIN32
    FILE* stream = filename ? _wfopen(filename, L"rb") : NULL;
#else
    FILE* stream = filename ? fopen(filename, "rb") : NULL;
#endif
    if (!stream)
        fail("Could not open the application's asset pack.");
    const char* error = NULL;
    asset_pack = flow_pack_open(stream, key, &error);
    if (!asset_pack)
        fail(error);
    atexit(close_asset_pack);
}

static FlowValue asset_path(FlowValue relative)
{
    if (!relative.length || virtual_asset(relative) || path_root(relative.data, (size_t)relative.length))
        return relative;
    if (asset_pack) {
        const char* name = relative.data;
        size_t offset = 0;
        while (offset + 1 < relative.length && name[offset] == '.' &&
            (name[offset + 1] == '/' || name[offset + 1] == '\\'))
            offset += 2;
        const size_t length = (size_t)relative.length - offset;
        char* portable = text_buffer(length);
        for (size_t i = 0; i < length; ++i)
            portable[i] = name[offset + i] == '\\' ? '/' : name[offset + i];
        if (flow_pack_find(asset_pack, portable, length))
            return join(string("asset://", 8), string(portable, length), 0);
    }
    if (asset_root_override.length) {
        const char* root = asset_root_override.data;
        return join(asset_root_override, relative, !separator_at(root[asset_root_override.length - 1]));
    }
    const FlowValue executable = executable_path();
    const char* path = executable.data;
    size_t directory = (size_t)executable.length;
    while (directory && !separator_at(path[directory - 1]))
        --directory;
    if (directory) {
        const FlowValue nearby = join(string(path, directory), relative, 0);
        if (file_exists(nearby))
            return nearby;
    }
    return relative;
}

static FlowValue save_directory(void)
{
    if (save_root_override.length)
        return save_root_override;
#ifdef _WIN32
    const FlowValue override = save_environment_path(L"FLOWLANG_SAVE_ROOT");
    return override.length ? override : save_environment_path(L"LOCALAPPDATA");
#else
    const char* override = getenv("FLOWLANG_SAVE_ROOT");
    if (override && override[0])
        return string(override, strlen(override));
#ifndef __APPLE__
    const char* xdg = getenv("XDG_DATA_HOME");
    if (xdg && xdg[0] == '/')
        return string(xdg, strlen(xdg));
#endif
    const char* home = getenv("HOME");
    if (!home || home[0] != '/')
        return (FlowValue){0};
#ifdef __APPLE__
    static const char child[] = "Library/Application Support";
#else
    static const char child[] = ".local/share";
#endif
    return join(string(home, strlen(home)), string(child, sizeof(child) - 1), home[strlen(home) - 1] != '/');
#endif
}

static int ensure_directory(FlowValue path)
{
    const char* bytes = path.data;
    const size_t root = path_root(bytes, (size_t)path.length);
    if (!root)
        return 0;
    for (size_t i = root; i <= path.length; ++i) {
        if (i < path.length && !separator_at(bytes[i]))
            continue;
        if (i == root || separator_at(bytes[i - 1]))
            continue;
        const PathCharacter* prefix = native_path(string(bytes, i));
        if (!prefix)
            return 0;
#ifdef _WIN32
        if (!CreateDirectoryW(prefix, NULL)) {
            const DWORD attributes = GetFileAttributesW(prefix);
            if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY))
                return 0;
        }
#else
        if (mkdir(prefix, 0700) != 0) {
            struct stat info;
            if (errno != EEXIST || stat(prefix, &info) != 0 || !S_ISDIR(info.st_mode))
                return 0;
        }
#endif
    }
    return 1;
}

typedef struct CachedAsset {
    FlowValue relative;
    FlowValue physical;
    struct CachedAsset* next;
} CachedAsset;

static CachedAsset* materialized_assets;
static FlowValue asset_cache;

static void remove_asset_cache(void)
{
    for (CachedAsset* asset = materialized_assets; asset; asset = asset->next) {
        const PathCharacter* file = native_path(asset->physical);
        if (!file)
            continue;
#ifdef _WIN32
        DeleteFileW(file);
#else
        unlink(file);
#endif
        size_t length = (size_t)asset->physical.length;
        const char* path = asset->physical.data;
        while (length > asset_cache.length) {
            while (length > asset_cache.length && path[length - 1] != '/')
                --length;
            if (length <= asset_cache.length)
                break;
            const PathCharacter* directory = native_path(string(path, --length));
            if (!directory)
                break;
#ifdef _WIN32
            RemoveDirectoryW(directory);
#else
            rmdir(directory);
#endif
        }
    }
    const PathCharacter* root = native_path(asset_cache);
    if (root) {
#ifdef _WIN32
        RemoveDirectoryW(root);
#else
        rmdir(root);
#endif
    }
}

static int create_asset_cache(void)
{
    const FlowValue base = save_directory();
    if (!base.length)
        return 0;
    const FlowValue parent = join(base, string("FlowLangAssetCache", 18), 1);
    if (!ensure_directory(parent))
        return 0;
    const FlowValue pattern = join(parent, string("session-XXXXXX", 14), 1);
#ifdef _WIN32
    static unsigned next;
    for (int attempt = 0; attempt < 16; ++attempt) {
        char name[80];
        snprintf(name, sizeof(name), "session-%lu-%llu-%u", (unsigned long)GetCurrentProcessId(),
            (unsigned long long)GetTickCount64(), next++);
        const FlowValue candidate = join(parent, string(name, strlen(name)), 1);
        const PathCharacter* path = native_path(candidate);
        if (path && CreateDirectoryW(path, NULL)) {
            asset_cache = candidate;
            break;
        }
    }
    (void)pattern;
#else
    const PathCharacter* path = native_path(pattern);
    if (path && mkdtemp((char*)path))
        asset_cache = string(path, pattern.length);
#endif
    if (!asset_cache.length)
        return 0;
    atexit(remove_asset_cache);
    return 1;
}

static FlowValue disk_asset(FlowValue relative)
{
    const FlowValue logical = asset_path(relative);
    if (!virtual_asset(logical))
        return logical;
    const char* name = (const char*)logical.data + 8;
    const size_t length = (size_t)logical.length - 8;
    size_t begin = 0;
    size_t lastSlash = 0;
    for (size_t i = 0; i <= length; ++i) {
        if (i < length && name[i] != '/') {
            const unsigned char value = (unsigned char)name[i];
            if (value < 32 || strchr("<>:\"\\|?*", value))
                fail("Invalid packed asset path.");
            continue;
        }
        const size_t count = i - begin;
        if (!count || (count == 1 && name[begin] == '.') ||
            (count == 2 && name[begin] == '.' && name[begin + 1] == '.') ||
            name[i - 1] == '.' || name[i - 1] == ' ')
            fail("Invalid packed asset path.");
        if (i < length)
            lastSlash = i;
        begin = i + 1;
    }
    for (CachedAsset* asset = materialized_assets; asset; asset = asset->next)
        if (asset->relative.length == length && !memcmp(asset->relative.data, name, length))
            return asset->physical;
    const char* error = NULL;
    const FlowValue contents = read_file(logical, &error);
    if (error)
        fail(error);
    if (!asset_cache.length && !create_asset_cache())
        fail("Could not create the native asset cache.");
    const FlowValue physical = join(asset_cache, string(name, length), 1);
    const FlowValue directory = lastSlash ? join(asset_cache, string(name, lastSlash), 1) : asset_cache;
    CachedAsset* asset = flow_allocate(sizeof(*asset));
    *asset = (CachedAsset){copy_text(name, length), physical, materialized_assets};
    materialized_assets = asset;
    if (!ensure_directory(directory) || !write_file(physical, contents))
        fail("Could not write the native asset cache.");
    return physical;
}

FlowValue flow_read_asset(FlowValue relative, const char** error)
{
    return read_file(asset_path(relative), error);
}

const unsigned char* flow_packed_native_data(const char* name, int* size)
{
    *size = 0;
    const FlowValue path = string(name, strlen(name));
    const FlowPackFile* entry = find_packed(path);
    if (!entry)
        return NULL;
    const uint64_t length = flow_pack_file_size(entry);
    if (length > INT_MAX)
        fail("This packed asset exceeds the native decoder's size limit.");
    const char* error = NULL;
    const FlowValue contents = read_file(path, &error);
    if (error)
        fail(error);
    *size = (int)length;
    return contents.data;
}

const char* flow_native_asset_path(const char* path, uint64_t length)
{
    const FlowValue value = string(path, length);
    if (!virtual_asset(value))
        return path;
    const FlowValue materialized = disk_asset(value);
    return materialized.data;
}

static FlowValue save_slot(FlowBuiltin operation, const FlowValue* arguments)
{
    const FlowValue app = arguments[0], slot = arguments[1];
    if (!save_name(app) || !save_name(slot)) {
        static const char invalid[] = "Use letters, digits, underscores, or hyphens for application and slot names.";
        return operation == FLOW_SAVE_EXISTS ? (FlowValue){0} : string(invalid, sizeof(invalid) - 1);
    }
    const FlowValue base = save_directory();
    if (!base.length || !path_root(base.data, (size_t)base.length)) {
        static const char unavailable[] = "The user data folder is unavailable.";
        return operation == FLOW_SAVE_EXISTS ? (FlowValue){0} : string(unavailable, sizeof(unavailable) - 1);
    }
    const FlowValue application = join(base, app, !separator_at(((const char*)base.data)[base.length - 1]));
    const FlowValue filename = join(slot, string(".save", 5), 0);
    const FlowValue path = join(application, filename, 1);
    if (operation == FLOW_SAVE_EXISTS)
        return (FlowValue){.bits = file_exists(path)};
    if (operation == FLOW_SAVE_WRITE) {
        if (!ensure_directory(application) || !write_file(path, arguments[2])) {
            static const char error[] = "Could not write the save slot.";
            return string(error, sizeof(error) - 1);
        }
        return (FlowValue){1, path.data, path.length};
    }
    const char* error = NULL;
    FlowValue content = read_file(path, &error);
    if (error) {
        static const char missing[] = "The save slot could not be opened or read.";
        return string(missing, sizeof(missing) - 1);
    }
    content.bits = 1;
    return content;
}

static size_t advance_characters(FlowValue text, size_t offset, uint64_t count)
{
    const unsigned char* bytes = text.data;
    while (count && offset < text.length) {
        ++offset;
        while (offset < text.length && (bytes[offset] & 0xc0) == 0x80)
            ++offset;
        --count;
    }
    return offset;
}

static size_t unicode_character(FlowValue text, size_t offset, utf8proc_int32_t* character)
{
    const size_t remaining = (size_t)text.length - offset;
    const utf8proc_ssize_t consumed = utf8proc_iterate((const uint8_t*)text.data + offset,
        (utf8proc_ssize_t)(remaining < 4 ? remaining : 4), character);
    if (consumed > 0)
        return (size_t)consumed;
    *character = -1;
    return 1;
}

static FlowValue unicode_case(FlowValue text, int uppercase)
{
    if (text.length > (SIZE_MAX - 1) / 4)
        fail("Text is too large.");
    char* output = text_buffer((size_t)text.length * 4);
    size_t written = 0;
    for (size_t offset = 0; offset < text.length;) {
        utf8proc_int32_t character;
        const size_t read = unicode_character(text, offset, &character);
        if (character < 0)
            output[written++] = ((const char*)text.data)[offset];
        else
            written += (size_t)utf8proc_encode_char(uppercase ? utf8proc_toupper(character) : utf8proc_tolower(character),
                (uint8_t*)output + written);
        offset += read;
    }
    output[written] = 0;
    return string(output, written);
}

static int unicode_space(utf8proc_int32_t character)
{
    if (character < 0)
        return 0;
    const utf8proc_category_t category = utf8proc_category(character);
    return (character >= 9 && character <= 13) || character == 0x85 ||
        category == UTF8PROC_CATEGORY_ZS || category == UTF8PROC_CATEGORY_ZL || category == UTF8PROC_CATEGORY_ZP;
}

static FlowValue unicode_trim(FlowValue text)
{
    size_t begin = (size_t)text.length;
    size_t end = begin;
    for (size_t offset = 0; offset < text.length;) {
        utf8proc_int32_t character;
        const size_t next = offset + unicode_character(text, offset, &character);
        if (!unicode_space(character)) {
            if (begin == text.length)
                begin = offset;
            end = next;
        }
        offset = next;
    }
    return end == begin ? copy_text("", 0) : copy_text((const char*)text.data + begin, end - begin);
}

static FlowValue graphemes(FlowValue text, int count_only, uint64_t start, uint64_t count)
{
    uint64_t clusters = 0;
    size_t first = (size_t)text.length;
    size_t last = first;
    utf8proc_int32_t previous = -1;
    utf8proc_int32_t state = 0;
    for (size_t offset = 0; offset < text.length;) {
        utf8proc_int32_t character;
        const size_t next = offset + unicode_character(text, offset, &character);
        if (previous < 0 || character < 0 || utf8proc_grapheme_break_stateful(previous, character, &state)) {
            if (previous < 0 || character < 0)
                state = 0;
            if (!count_only && clusters == start)
                first = offset;
            if (!count_only && clusters >= start && clusters - start == count) {
                last = offset;
                break;
            }
            ++clusters;
        }
        previous = character;
        offset = next;
    }
    return count_only ? (FlowValue){.bits = clusters} :
        first == last ? copy_text("", 0) : copy_text((const char*)text.data + first, last - first);
}

static FlowValue localized_number(FlowValue value, FlowValue locale, FlowValue precision)
{
    const int64_t decimals = integer(precision);
    if (decimals < 0 || decimals > 15)
        fail("Text.FormatNumber decimals must be between 0 and 15.");
    const char* name = locale.data;
    const int regional = locale.length == 2 || (locale.length > 2 && (name[2] == '-' || name[2] == '_'));
    const int french = regional && memcmp(name, "fr", 2) == 0;
    const int spanish = regional && memcmp(name, "es", 2) == 0;
    const char* group = french ? "\xe2\x80\xaf" : spanish ? "." : ",";
    char digits[352];
    const int length = snprintf(digits, sizeof(digits), "%.*f", (int)decimals, real(value));
    if (length < 0 || length >= (int)sizeof(digits))
        fail("Could not format the number.");
    if (!isfinite(real(value)))
        return copy_text(digits, (size_t)length);
    const int first = digits[0] == '-' ? 1 : 0;
    int split = first;
    while (digits[split] >= '0' && digits[split] <= '9')
        ++split;
    char* output = text_buffer((size_t)length + (size_t)(split / 3) * strlen(group));
    size_t cursor = 0;
    if (first)
        output[cursor++] = '-';
    for (int i = first; i < split; ++i) {
        if (i > first && (split - i) % 3 == 0) {
            const size_t size = strlen(group);
            memcpy(output + cursor, group, size);
            cursor += size;
        }
        output[cursor++] = digits[i];
    }
    if (decimals > 0) {
        output[cursor++] = french || spanish ? ',' : '.';
        memcpy(output + cursor, digits + length - decimals, (size_t)decimals);
        cursor += (size_t)decimals;
    }
    output[cursor] = 0;
    return string(output, cursor);
}

static FlowActorObserver actor_observer;
static FlowOverlayQuery overlay_query;

void flow_standard_set_scene_inspection(FlowActorObserver observer, FlowOverlayQuery overlays)
{
    actor_observer = observer;
    overlay_query = overlays;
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
    case FLOW_SAVE_EXISTS:
    case FLOW_SAVE_READ:
    case FLOW_SAVE_WRITE:
        output = save_slot((FlowBuiltin)builtin, arguments);
        break;
    case FLOW_TEXT_UPPER_UNICODE: output = unicode_case(left, 1); break;
    case FLOW_TEXT_LOWER_UNICODE: output = unicode_case(left, 0); break;
    case FLOW_TEXT_TRIM_UNICODE: output = unicode_trim(left); break;
    case FLOW_TEXT_GRAPHEME_COUNT: output = graphemes(left, 1, 0, 0); break;
    case FLOW_TEXT_SLICE_GRAPHEMES: {
        const int64_t start = integer(right), count = integer(arguments[2]);
        if (start < 0 || count < 0)
            fail("Text.SliceGraphemes range must be nonnegative.");
        output = graphemes(left, 0, (uint64_t)start, (uint64_t)count);
        break;
    }
    case FLOW_TEXT_FORMAT_NUMBER: output = localized_number(left, right, arguments[2]); break;
    case FLOW_INSPECT_ACTOR:
    case FLOW_INSPECT_REMOVE_ACTOR:
        if (actor_observer)
            actor_observer(builtin == FLOW_INSPECT_REMOVE_ACTOR, arguments);
        break;
    case FLOW_INSPECT_ENABLED:
        output.bits = actor_observer != NULL;
        break;
    case FLOW_INSPECT_OVERLAY:
        output.bits = overlay_query ? overlay_query(&left) : 0;
        break;
    case FLOW_TEXT_LENGTH:
        output.bits = left.length;
        break;
    case FLOW_TEXT_CHARACTER_COUNT:
        for (size_t offset = 0; offset < left.length; ++output.bits)
            offset = advance_characters(left, offset, 1);
        break;
    case FLOW_TEXT_SLICE_CHARACTERS: {
        const int64_t count = integer(arguments[2]);
        if (index < 0 || count < 0)
            fail("Text.SliceCharacters range must be nonnegative.");
        const size_t start = advance_characters(left, 0, (uint64_t)index);
        const size_t end = advance_characters(left, start, (uint64_t)count);
        output = end > start ? copy_text(bytes + start, end - start) : string("", 0);
        break;
    }
    case FLOW_TEXT_FROM_CODE_POINT: {
        const int64_t code = integer(left);
        unsigned char chars[4];
        if (code < 0 || code > 0x10ffff || (code >= 0xd800 && code <= 0xdfff)) {
            output = string("", 0);
            break;
        }
        const size_t size = flow_encode_utf8((uint32_t)code, chars);
        output = copy_text((const char*)chars, size);
        break;
    }
    case FLOW_TEXT_COMPARE: {
        const size_t shared = (size_t)(left.length < right.length ? left.length : right.length);
        const int order = shared ? memcmp(left.data, right.data, shared) : 0;
        const int64_t result = order < 0 ? -1 : order > 0 ? 1 :
            (left.length > right.length) - (left.length < right.length);
        output.bits = (uint64_t)result;
        break;
    }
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
    case FLOW_TEXT_FROM_UNSIGNED: {
        char buffer[32];
        const int length = snprintf(buffer, sizeof(buffer), "%" PRIu64, left.bits);
        output = copy_text(buffer, (size_t)length);
        break;
    }
    case FLOW_TEXT_FROM_CHAR: {
        unsigned char buffer[4];
        const size_t length = flow_encode_utf8((uint32_t)left.bits, buffer);
        output = copy_text((const char*)buffer, length);
        break;
    }
    case FLOW_MATH_ABS: output = number(fabs(real(left))); break;
    case FLOW_MATH_MIN: output = number(fmin(real(left), real(right))); break;
    case FLOW_MATH_MAX: output = number(fmax(real(left), real(right))); break;
    case FLOW_MATH_SQRT: output = number(sqrt(real(left))); break;
    case FLOW_MATH_ROUND: output = number(round(real(left))); break;
    case FLOW_MATH_FLOOR: output = number(floor(real(left))); break;
    case FLOW_MATH_CEIL: output = number(ceil(real(left))); break;
    case FLOW_MATH_TRUNC: output = number(trunc(real(left))); break;
    case FLOW_MATH_SIN: output = number(sin(real(left))); break;
    case FLOW_MATH_COS: output = number(cos(real(left))); break;
    case FLOW_MATH_TAN: output = number(tan(real(left))); break;
    case FLOW_MATH_EXP: output = number(exp(real(left))); break;
    case FLOW_MATH_LOG: output = number(log(real(left))); break;
    case FLOW_MATH_LOG10: output = number(log10(real(left))); break;
    case FLOW_MATH_ATAN2: output = number(atan2(real(left), real(right))); break;
    case FLOW_MATH_POW: output = number(pow(real(left), real(right))); break;
    case FLOW_MATH_RANDOM: {
        static int seeded;
        if (!seeded) {
            srand((unsigned)time(NULL));
            seeded = 1;
        }
        output = number((double)rand() / ((double)RAND_MAX + 1.0));
        break;
    }
    case FLOW_TEXT_TRIM: {
        const FlowValue value = trimmed(left);
        output = copy_text(value.data, (size_t)value.length);
        break;
    }
    case FLOW_TEXT_UPPER:
    case FLOW_TEXT_LOWER: {
        char* mapped = text_buffer((size_t)left.length);
        for (size_t i = 0; i < left.length; ++i) {
            const char ch = bytes[i];
            if (builtin == FLOW_TEXT_UPPER && ch >= 'a' && ch <= 'z')
                mapped[i] = ch - 'a' + 'A';
            else if (builtin == FLOW_TEXT_LOWER && ch >= 'A' && ch <= 'Z')
                mapped[i] = ch - 'A' + 'a';
            else
                mapped[i] = ch;
        }
        output = string(mapped, (size_t)left.length);
        break;
    }
    case FLOW_TEXT_INDEX_OF: {
        const size_t found = find_text(left, right, 0);
        output.bits = found == SIZE_MAX ? UINT64_MAX : (uint64_t)found;
        break;
    }
    case FLOW_TEXT_REPLACE: output = replace_text(left, right, arguments[2]); break;
    case FLOW_TEXT_REPEAT: {
        if (index < 0 || (left.length && (uint64_t)index > SIZE_MAX / left.length))
            fail("Text.Repeat count is out of range.");
        const size_t length = (size_t)left.length * (size_t)index;
        char* repeated = text_buffer(length);
        for (size_t offset = 0; offset < length; offset += (size_t)left.length)
            memcpy(repeated + offset, bytes, (size_t)left.length);
        output = string(repeated, length);
        break;
    }
    case FLOW_CONVERT_INTEGER:
    case FLOW_CONVERT_NUMBER: {
        const FlowValue input = trimmed(left);
        const char* value = copy_text(input.data, (size_t)input.length).data;
        char* end = NULL;
        errno = 0;
        output = right;
        if (builtin == FLOW_CONVERT_INTEGER) {
            const intmax_t parsed = strtoimax(value, &end, 10);
            if (!errno && end != value && end == value + input.length && parsed >= INT64_MIN && parsed <= INT64_MAX)
                output.bits = (uint64_t)parsed;
        } else {
            const double parsed = strtod(value, &end);
            if (!errno && end != value && end == value + input.length && isfinite(parsed))
                output = number(parsed);
        }
        break;
    }
    case FLOW_CONVERT_BOOLEAN: {
        const FlowValue input = trimmed(left);
        output = right;
        if (input.length == 4 && memcmp(input.data, "true", 4) == 0)
            output.bits = 1;
        else if (input.length == 5 && memcmp(input.data, "false", 5) == 0)
            output.bits = 0;
        break;
    }
    case FLOW_CONVERT_FROM_BOOL: output = left.bits ? string("true", 4) : string("false", 5); break;
    case FLOW_CONVERT_FROM_NUMBER: {
        char buffer[64];
        const int length = snprintf(buffer, sizeof(buffer), "%.17g", real(left));
        output = copy_text(buffer, length > 0 && length < (int)sizeof(buffer) ? (size_t)length : 0);
        break;
    }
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
    case FLOW_FILE_READ_BYTES: {
        const char* error = NULL;
        const FlowValue data = read_file(left, &error);
        if (error)
            fail(error);
        output.data = flow_byte_list_from(data.data, (size_t)data.length);
        break;
    }
    case FLOW_FILE_WRITE_BYTES: {
        void* list = (void*)right.data;
        const int64_t count = flow_collection_count(list);
        char* data = text_buffer((size_t)count);
        flow_byte_list_copy(list, data);
        output.bits = write_file(left, string(data, (size_t)count));
        break;
    }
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
    case FLOW_PATH_ABSOLUTE: output.bits = path_root(bytes, (size_t)left.length) != 0; break;
    case FLOW_PATH_ASSET: output = asset_path(left); break;
    case FLOW_PATH_ASSET_ON_DISK: output = disk_asset(left); break;
    case FLOW_PATH_SEPARATOR:
#ifdef _WIN32
        output = string("\\", 1);
#else
        output = string("/", 1);
#endif
        break;
    case FLOW_PATH_PARENT: {
        const size_t root = path_root(bytes, (size_t)left.length);
        size_t end = (size_t)left.length;
        while (end > root && separator_at(bytes[end - 1]))
            --end;
        while (end > root && !separator_at(bytes[end - 1]))
            --end;
        while (end > root && separator_at(bytes[end - 1]))
            --end;
        output = copy_text(bytes, end);
        break;
    }
    case FLOW_PATH_STEM: {
        size_t first = (size_t)left.length;
        while (first && !separator_at(bytes[first - 1]))
            --first;
        const size_t end = extension_offset(bytes, (size_t)left.length);
        output = copy_text(bytes ? bytes + first : "", end - first);
        break;
    }
    case FLOW_PATH_CHANGE_EXTENSION: {
        const size_t end = extension_offset(bytes, (size_t)left.length);
        FlowValue extension = right;
        if (right.length && ((const char*)right.data)[0] != '.')
            extension = join(string(".", 1), right, 0);
        output = join(string(bytes ? bytes : "", end), extension, 0);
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
    case FLOW_JSON_QUOTE: {
        yyjson_mut_doc* document = yyjson_mut_doc_new(&json_allocator);
        yyjson_mut_val* value = document ? yyjson_mut_strncpy(document, bytes ? bytes : "", (size_t)left.length) : NULL;
        if (!value)
            fail("Json.Quote could not allocate a JSON string.");
        yyjson_mut_doc_set_root(document, value);
        size_t length = 0;
        const char* quoted = yyjson_mut_write_opts(document, 0, &json_allocator, &length, NULL);
        yyjson_mut_doc_free(document);
        if (!quoted)
            fail("Json.Quote could not encode the string.");
        output = string(quoted, length);
        break;
    }
    }
    *result = output;
}
