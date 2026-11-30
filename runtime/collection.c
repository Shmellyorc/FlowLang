#include "runtime.h"

#include <gc.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char* text;
    uint64_t length;
} FlowKey;

typedef struct {
    size_t size;
    size_t capacity;
    size_t stride;
    size_t head;
    unsigned char* items;
    FlowKey* keys;
    int dictionary;
} FlowCollection;

static void collection_error(const char* message)
{
    fprintf(stderr, "FlowLang runtime error: %s\n", message);
    exit(EXIT_FAILURE);
}

static unsigned char* slot(const FlowCollection* collection, size_t position)
{
    const size_t tail = collection->capacity - collection->head;
    const size_t physical = position < tail ? collection->head + position : position - tail;
    return collection->items + physical * collection->stride;
}

static void copy_items(unsigned char* destination, const FlowCollection* source)
{
    const size_t tail = source->capacity - source->head;
    const size_t first = source->size < tail ? source->size : tail;
    memcpy(destination, slot(source, 0), first * source->stride);
    if (source->size > first)
        memcpy(destination + first * source->stride, source->items, (source->size - first) * source->stride);
}

static void reserve(FlowCollection* collection, size_t needed)
{
    if (needed <= collection->capacity)
        return;
    if (needed > INT64_MAX || needed > SIZE_MAX / collection->stride ||
        (collection->dictionary && needed > SIZE_MAX / sizeof(FlowKey)))
        collection_error("Collection size is out of range.");
    const size_t limit = SIZE_MAX / collection->stride;
    size_t capacity = collection->capacity > 0 && collection->capacity <= limit / 2
        ? 2 * collection->capacity : needed;
    if (capacity < needed || capacity > INT64_MAX ||
        (collection->dictionary && capacity > SIZE_MAX / sizeof(FlowKey)))
        capacity = needed;
    unsigned char* items = flow_allocate(capacity * collection->stride);
    if (collection->size)
        copy_items(items, collection);
    collection->head = 0;
    collection->items = items;
    if (collection->dictionary) {
        FlowKey* keys = flow_allocate(capacity * sizeof(FlowKey));
        if (collection->size)
            memcpy(keys, collection->keys, collection->size * sizeof(FlowKey));
        collection->keys = keys;
    }
    collection->capacity = capacity;
}

static size_t find_key(const FlowCollection* collection, const char* text, uint64_t length)
{
    for (size_t index = 0; index < collection->size; ++index)
        if (flow_equal_string(collection->keys[index].text, collection->keys[index].length, text, length))
            return index;
    return collection->size;
}

static size_t checked_index(const FlowCollection* collection, int64_t index)
{
    if (index < 0 || (uint64_t)index >= collection->size)
        collection_error("Collection index is out of range.");
    return (size_t)index;
}

static void erase(FlowCollection* collection, size_t position)
{
    const size_t last = --collection->size;
    if (position == 0 && !collection->dictionary) {
        memset(slot(collection, 0), 0, collection->stride);
        if (++collection->head == collection->capacity)
            collection->head = 0;
        return;
    }
    if (position < last) {
        if (collection->head == 0)
            memmove(slot(collection, position), slot(collection, position + 1), (last - position) * collection->stride);
        else
            for (size_t i = position; i < last; ++i)
                memcpy(slot(collection, i), slot(collection, i + 1), collection->stride);
    }
    memset(slot(collection, last), 0, collection->stride);
    if (collection->dictionary) {
        if (position < last)
            memmove(&collection->keys[position], &collection->keys[position + 1], (last - position) * sizeof(FlowKey));
        collection->keys[last] = (FlowKey){0};
    }
}

void* flow_collection_new(uint64_t stride, int dictionary)
{
    if (stride == 0 || stride > SIZE_MAX)
        collection_error("Collection element size is out of range.");
    FlowCollection* collection = flow_allocate(sizeof(FlowCollection));
    *collection = (FlowCollection){0, 0, (size_t)stride, 0, NULL, NULL, dictionary};
    return collection;
}

void* flow_byte_list_from(const void* data, size_t length)
{
    FlowCollection* list = flow_collection_new(1, 0);
    if (length) {
        reserve(list, length);
        memcpy(list->items, data, length);
        list->size = length;
    }
    return list;
}

void flow_byte_list_copy(void* object, void* destination)
{
    const FlowCollection* list = object;
    if (list->size)
        copy_items(destination, list);
}

int64_t flow_collection_count(void* object)
{
    return (int64_t)((const FlowCollection*)object)->size;
}

void* flow_collection_append(void* object)
{
    FlowCollection* collection = object;
    if (collection->size == SIZE_MAX)
        collection_error("Collection size is out of range.");
    reserve(collection, collection->size + 1);
    return slot(collection, collection->size++);
}

void* flow_collection_at(void* object, int64_t index)
{
    const FlowCollection* collection = object;
    return slot(collection, checked_index(collection, index));
}

void* flow_collection_lookup(void* object, const char* key, uint64_t length, int insert)
{
    FlowCollection* collection = object;
    const size_t index = find_key(collection, key, length);
    if (index == collection->size) {
        if (!insert)
            collection_error("Dictionary key does not exist.");
        void* item = flow_collection_append(collection);
        collection->keys[index] = (FlowKey){key, length};
        return item;
    }
    return collection->items + index * collection->stride;
}

int flow_collection_contains(void* object, const char* key, uint64_t length)
{
    const FlowCollection* collection = object;
    return find_key(collection, key, length) < collection->size;
}

void flow_collection_remove_at(void* object, int64_t index)
{
    FlowCollection* collection = object;
    erase(collection, checked_index(collection, index));
}

void flow_collection_remove_key(void* object, const char* key, uint64_t length)
{
    FlowCollection* collection = object;
    const size_t index = find_key(collection, key, length);
    if (index < collection->size)
        erase(collection, index);
}

void flow_collection_clear(void* object)
{
    FlowCollection* collection = object;
    collection->size = 0;
    collection->capacity = 0;
    collection->head = 0;
    collection->items = NULL;
    collection->keys = NULL;
}

void* flow_collection_snapshot(void* object)
{
    const FlowCollection* collection = object;
    FlowCollection* copy = flow_collection_new(collection->stride, collection->dictionary);
    if (collection->size) {
        reserve(copy, collection->size);
        copy->size = collection->size;
        copy_items(copy->items, collection);
        if (copy->dictionary)
            memcpy(copy->keys, collection->keys, copy->size * sizeof(FlowKey));
    }
    return copy;
}

const char* flow_collection_key_at(void* object, int64_t index)
{
    const FlowCollection* collection = object;
    return collection->keys[checked_index(collection, index)].text;
}

uint64_t flow_collection_key_length(void* object, int64_t index)
{
    const FlowCollection* collection = object;
    return collection->keys[checked_index(collection, index)].length;
}
