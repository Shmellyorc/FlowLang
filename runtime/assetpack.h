#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FLOW_PACK_MAGIC "FLOWPAK1"
#define FLOW_PACK_HEADER_SIZE 56
#define FLOW_PACK_CHUNK_DESCRIPTOR_SIZE 24
#define FLOW_PACK_MAX_INDEX (64u * 1024u * 1024u)
#define FLOW_PACK_MAX_CHUNK (16u * 1024u * 1024u)
#define FLOW_PACK_KEY_SIZE 32
#define FLOW_PACK_TAG_SIZE 16
#define FLOW_PACK_NONCE_PREFIX_SIZE 16

typedef struct FlowPack FlowPack;
typedef struct FlowPackFile FlowPackFile;

FlowPack* flow_pack_open(FILE* stream, const uint8_t* key, const char** error);
void flow_pack_close(FlowPack* pack);
const FlowPackFile* flow_pack_find(const FlowPack* pack, const char* path, size_t length);
uint64_t flow_pack_file_size(const FlowPackFile* file);
int flow_pack_read(const FlowPack* pack, const FlowPackFile* file, uint8_t* bytes, const char** error);
uint32_t flow_pack_crc(const uint8_t* bytes, size_t size);
void flow_pack_nonce(uint8_t nonce[24], const uint8_t prefix[16], uint64_t record);

#ifdef __cplusplus
}
#endif
