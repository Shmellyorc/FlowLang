#include "runtime.h"
#include "events.h"

#include <gc.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

static int scene_stack_overflow;

void flow_initialize(void)
{
    GC_INIT();
    scene_stack_overflow = 0;
    flow_events_reset();
}

int flow_runtime_status(void)
{
    const int flush_status = fflush(stdout);
    return (flush_status == EOF || ferror(stdout) || scene_stack_overflow) ? EXIT_FAILURE : EXIT_SUCCESS;
}

void flow_print_string(const char* text, uint64_t length)
{
    char* managed = length < SIZE_MAX ? GC_MALLOC_ATOMIC((size_t)length + 1) : NULL;
    if (!managed) {
        fputs("FlowLang runtime could not allocate a string.\n", stderr);
        exit(EXIT_FAILURE);
    }
    memcpy(managed, text, (size_t)length);
    managed[length] = '\0';
    fwrite(managed, 1, (size_t)length, stdout);
    fputc('\n', stdout);
    GC_reachable_here(managed);
}

void flow_print_i64(int64_t value)
{
    printf("%" PRId64 "\n", value);
}

void flow_print_bool(int value)
{
    puts(value ? "true" : "false");
}

void flow_print_u64(uint64_t value)
{
    printf("%" PRIu64 "\n", value);
}

void flow_print_real(double value, int precision)
{
    printf("%.*g\n", precision, value);
}

void flow_print_char(uint32_t value)
{
    if (value < 0x80) {
        fputc((int)value, stdout);
    } else {
        if (value < 0x800) {
            fputc(0xC0 | (int)(value >> 6), stdout);
        } else {
            if (value < 0x10000) {
                fputc(0xE0 | (int)(value >> 12), stdout);
            } else {
                fputc(0xF0 | (int)(value >> 18), stdout);
                fputc(0x80 | (int)((value >> 12) & 0x3F), stdout);
            }
            fputc(0x80 | (int)((value >> 6) & 0x3F), stdout);
        }
        fputc(0x80 | (int)(value & 0x3F), stdout);
    }
    fputc('\n', stdout);
}

int flow_equal_string(const char* first, uint64_t first_size, const char* second, uint64_t second_size)
{
    return first_size == second_size && (first_size == 0 || memcmp(first, second, (size_t)first_size) == 0);
}

void* flow_allocate(uint64_t size)
{
    void* memory = size <= SIZE_MAX ? GC_MALLOC(size == 0 ? 1 : (size_t)size) : NULL;
    if (!memory) {
        fputs("FlowLang runtime could not allocate a struct.\n", stderr);
        exit(EXIT_FAILURE);
    }
    return memory;
}

void flow_add_root(void* address, uint64_t size)
{
    GC_add_roots(address, (char*)address + (size_t)size);
}

void flow_remove_root(void* address, uint64_t size)
{
    GC_remove_roots(address, (char*)address + (size_t)size);
}

void flow_division_error(int overflow)
{
    fputs(overflow ? "FlowLang runtime error: integer division overflow.\n"
                  : "FlowLang runtime error: integer division by zero.\n", stderr);
    exit(EXIT_FAILURE);
}

void flow_range_step_error(void)
{
    fputs("FlowLang runtime error: A For loop step must be nonzero.\n", stderr);
    exit(EXIT_FAILURE);
}

double flow_scene_clock(void)
{
#ifdef _WIN32
    LARGE_INTEGER now, frequency;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&frequency);
    return (double)now.QuadPart / (double)frequency.QuadPart;
#else
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (double)now.tv_sec + (double)now.tv_nsec * 1e-9;
#endif
}

void flow_scene_stack_limit(uint32_t limit)
{
    scene_stack_overflow = 1;
    fprintf(stderr, "FlowLang runtime error: The scene stack reached its limit of %" PRIu32 " active scenes.\n", limit);
}

void flow_outcome_error(int field)
{
    fputs(field == 2 ? "FlowLang runtime error: This result has no error. Check IsOk before reading Error.\n"
                     : "FlowLang runtime error: This value is absent. Check HasValue or IsOk before reading Value.\n", stderr);
    exit(EXIT_FAILURE);
}
