#pragma once

#include "standard.h"
#include <stddef.h>
#include <stdio.h>

typedef enum {
    FLOW_CONSOLE_TEXT, FLOW_CONSOLE_QUOTED, FLOW_CONSOLE_SIGNED, FLOW_CONSOLE_UNSIGNED,
    FLOW_CONSOLE_REAL, FLOW_CONSOLE_BOOL, FLOW_CONSOLE_CHAR, FLOW_CONSOLE_QUOTED_CHAR, FLOW_CONSOLE_JSON
} FlowConsoleFormat;

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*FlowConsoleInput)(FlowValue* result, int* eof);
void flow_console_set_input(FlowConsoleInput reader);
void flow_console_read(FlowValue* result);
int flow_console_eof(void);
size_t flow_encode_utf8(uint32_t character, unsigned char output[4]);
void flow_console_part_to(FILE* output, int format, uint64_t bits, const char* text, uint64_t length);
void flow_console_part(int format, uint64_t bits, const char* text, uint64_t length);

#ifdef __cplusplus
}
#endif
