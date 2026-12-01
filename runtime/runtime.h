#pragma once

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

void flow_initialize(void);
int flow_runtime_status(void);
void flow_print_string(const char* text, uint64_t length);
void flow_print_i64(int64_t value);
void flow_print_bool(int value);
void flow_print_u64(uint64_t value);
void flow_print_real(double value, int precision);
void flow_print_char(uint32_t value);
int flow_equal_string(const char* first, uint64_t first_size, const char* second, uint64_t second_size);
void* flow_allocate(uint64_t size);
void flow_add_root(void* address, uint64_t size);
void flow_remove_root(void* address, uint64_t size);
void flow_division_error(int overflow);
void flow_range_step_error(void);
void flow_scene_stack_limit(uint32_t limit);
double flow_scene_clock(void);
void flow_outcome_error(int field);
void* flow_collection_new(uint64_t stride, int dictionary);
int64_t flow_collection_count(void* object);
void* flow_byte_list_from(const void* data, size_t length);
void flow_byte_list_copy(void* object, void* destination);
void* flow_collection_append(void* object);
void* flow_collection_at(void* object, int64_t index);
void* flow_collection_lookup(void* object, const char* key, uint64_t length, int insert);
int flow_collection_contains(void* object, const char* key, uint64_t length);
void flow_collection_remove_at(void* object, int64_t index);
void flow_collection_remove_key(void* object, const char* key, uint64_t length);
void flow_collection_clear(void* object);
void* flow_collection_snapshot(void* object);
const char* flow_collection_key_at(void* object, int64_t index);
uint64_t flow_collection_key_length(void* object, int64_t index);

#ifdef __cplusplus
}
#endif
