#ifndef _WIN32
#define _FILE_OFFSET_BITS 64
#define _POSIX_C_SOURCE 200809L
#endif

#include "assetpack.h"

#include <monocypher.h>
#include <zstd.h>

#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define seek_file _fseeki64
#define tell_file _ftelli64
#else
#define seek_file fseeko
#define tell_file ftello
#endif

struct FlowPackFile {
    const uint8_t* path;
    uint32_t path_length;
    const uint8_t* chunks;
    uint32_t chunk_count;
    uint64_t raw_size;
    uint64_t first_record;
};

struct FlowPack {
    FILE* stream;
    uint8_t* index;
    FlowPackFile* files;
    uint32_t file_count;
    uint8_t prefix[16];
    uint8_t key[FLOW_PACK_KEY_SIZE];
    int encrypted;
};

static uint32_t read32(const uint8_t* bytes)
{
    return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) | ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

static uint64_t read64(const uint8_t* bytes)
{
    return (uint64_t)read32(bytes) | ((uint64_t)read32(bytes + 4) << 32);
}

uint32_t flow_pack_crc(const uint8_t* bytes, size_t size)
{
    uint32_t table[256];
    for (uint32_t i = 0; i < 256; ++i) {
        uint32_t value = i;
        for (int bit = 0; bit < 8; ++bit)
            value = (value >> 1) ^ ((value & 1) ? UINT32_C(0xedb88320) : 0);
        table[i] = value;
    }
    uint32_t crc = UINT32_MAX;
    for (size_t i = 0; i < size; ++i)
        crc = table[(crc ^ bytes[i]) & 0xff] ^ (crc >> 8);
    return ~crc;
}

void flow_pack_nonce(uint8_t nonce[24], const uint8_t prefix[16], uint64_t record)
{
    memcpy(nonce, prefix, 16);
    for (size_t i = 0; i < 8; ++i)
        nonce[16 + i] = (uint8_t)(record >> (8 * i));
}

void flow_pack_close(FlowPack* pack)
{
    if (!pack)
        return;
    fclose(pack->stream);
    free(pack->index);
    free(pack->files);
    crypto_wipe(pack->key, sizeof(pack->key));
    free(pack);
}

static int compare_paths(const uint8_t* left, size_t a, const uint8_t* right, size_t b)
{
    const int cmp = memcmp(left, right, a < b ? a : b);
    return cmp ? cmp : (a > b) - (a < b);
}

FlowPack* flow_pack_open(FILE* stream, const uint8_t* key, const char** error)
{
    *error = "Asset pack is damaged or uses an unsupported format.";
    FlowPack* pack = calloc(1, sizeof(*pack));
    if (!pack) {
        fclose(stream);
        return NULL;
    }
    pack->stream = stream;
    uint8_t header[FLOW_PACK_HEADER_SIZE];
    if (fread(header, 1, sizeof(header), stream) != sizeof(header) ||
        memcmp(header, FLOW_PACK_MAGIC, 8) || read32(header + 8) > 1)
        goto invalid;
    pack->encrypted = read32(header + 8) != 0;
    const uint32_t index_size = read32(header + 16);
    if (index_size > FLOW_PACK_MAX_INDEX || read32(header + 12) > index_size / 16)
        goto invalid;
    pack->file_count = read32(header + 12);
    memcpy(pack->prefix, header + 24, sizeof(pack->prefix));
    pack->index = malloc(index_size ? index_size : 1);
    pack->files = calloc(pack->file_count ? pack->file_count : 1, sizeof(*pack->files));
    if (!pack->index || !pack->files || fread(pack->index, 1, index_size, stream) != index_size)
        goto invalid;
    if (pack->encrypted) {
        uint8_t nonce[24];
        flow_pack_nonce(nonce, pack->prefix, 0);
        if (!key || crypto_aead_unlock(pack->index, header + 40, key, nonce, header, 40, pack->index, index_size)) {
            *error = "Could not authenticate the asset pack index.";
            goto invalid;
        }
        memcpy(pack->key, key, sizeof(pack->key));
    }
    if (flow_pack_crc(pack->index, index_size) != read32(header + 20))
        goto invalid;

    if (seek_file(stream, 0, SEEK_END))
        goto invalid;
    const int64_t end = tell_file(stream);
    uint64_t offset = FLOW_PACK_HEADER_SIZE + index_size;
    if (end < 0 || offset > (uint64_t)end)
        goto invalid;
    const uint8_t* cursor = pack->index;
    const uint8_t* limit = cursor + index_size;
    uint64_t next_record = 1;
    for (uint32_t i = 0; i < pack->file_count; ++i) {
        if (limit - cursor < 16)
            goto invalid;
        FlowPackFile* file = &pack->files[i];
        file->path_length = read32(cursor);
        file->chunk_count = read32(cursor + 4);
        file->raw_size = read64(cursor + 8);
        cursor += 16;
        if (!file->path_length || file->path_length > (size_t)(limit - cursor))
            goto invalid;
        file->path = cursor;
        if (i && compare_paths(pack->files[i - 1].path, pack->files[i - 1].path_length, cursor, file->path_length) >= 0)
            goto invalid;
        cursor += file->path_length;
        file->chunks = cursor;
        file->first_record = next_record;
        if (file->chunk_count > (size_t)(limit - cursor) / FLOW_PACK_CHUNK_DESCRIPTOR_SIZE)
            goto invalid;
        uint64_t total = 0;
        for (uint32_t j = 0; j < file->chunk_count; ++j, ++next_record) {
            const uint32_t stored = read32(cursor + 8);
            const uint32_t raw = read32(cursor + 12);
            const uint32_t compressed = read32(cursor + 20);
            const uint64_t padded = (uint64_t)stored + (pack->encrypted ? FLOW_PACK_TAG_SIZE : 0);
            if (read64(cursor) != offset || padded > (uint64_t)end - offset ||
                compressed > 1 || !raw || raw > FLOW_PACK_MAX_CHUNK || !stored ||
                (compressed ? stored > ZSTD_compressBound(raw) : stored != raw))
                goto invalid;
            offset += padded;
            total += raw;
            cursor += FLOW_PACK_CHUNK_DESCRIPTOR_SIZE;
        }
        if (total != file->raw_size)
            goto invalid;
    }
    if (cursor != limit || offset != (uint64_t)end)
        goto invalid;
    *error = NULL;
    return pack;

invalid:
    flow_pack_close(pack);
    return NULL;
}

const FlowPackFile* flow_pack_find(const FlowPack* pack, const char* path, size_t length)
{
    size_t low = 0;
    size_t high = pack->file_count;
    while (low < high) {
        const size_t mid = low + (high - low) / 2;
        const FlowPackFile* file = &pack->files[mid];
        const int comparison = compare_paths((const uint8_t*)path, length, file->path, file->path_length);
        if (!comparison)
            return file;
        if (comparison < 0)
            high = mid;
        else
            low = mid + 1;
    }
    return NULL;
}

uint64_t flow_pack_file_size(const FlowPackFile* file)
{
    return file->raw_size;
}

int flow_pack_read(const FlowPack* pack, const FlowPackFile* file, uint8_t* bytes, const char** error)
{
    *error = "Could not read an asset pack chunk.";
    uint8_t* buffer = NULL;
    size_t capacity = 0;
    for (uint32_t j = 0; j < file->chunk_count; ++j) {
        const uint8_t* chunk = file->chunks + (size_t)j * FLOW_PACK_CHUNK_DESCRIPTOR_SIZE;
        const uint32_t stored = read32(chunk + 8);
        const uint32_t raw = read32(chunk + 12);
        const int compressed = read32(chunk + 20) != 0;
        if (compressed && stored > capacity) {
            uint8_t* expanded = realloc(buffer, stored);
            if (!expanded)
                goto failed;
            buffer = expanded;
            capacity = stored;
        }
        uint8_t* input = compressed ? buffer : bytes;
        if (seek_file(pack->stream, (int64_t)read64(chunk), SEEK_SET) ||
            fread(input, 1, stored, pack->stream) != stored)
            goto failed;
        if (pack->encrypted) {
            uint8_t nonce[24];
            uint8_t tag[FLOW_PACK_TAG_SIZE];
            flow_pack_nonce(nonce, pack->prefix, file->first_record + j);
            if (fread(tag, 1, sizeof(tag), pack->stream) != sizeof(tag) ||
                crypto_aead_unlock(input, tag, pack->key, nonce, NULL, 0, input, stored)) {
                *error = "Could not authenticate an asset pack chunk.";
                goto failed;
            }
        }
        if (compressed && ZSTD_decompress(bytes, raw, input, stored) != raw) {
            *error = "Could not decompress an asset pack chunk.";
            goto failed;
        }
        if (flow_pack_crc(bytes, raw) != read32(chunk + 16)) {
            *error = "An asset pack chunk failed its CRC check.";
            goto failed;
        }
        bytes += raw;
    }
    *error = NULL;
    free(buffer);
    return 1;

failed:
    free(buffer);
    return 0;
}
