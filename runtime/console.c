#include "console.h"
#include "runtime.h"

#include <gc.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static FlowConsoleInput input_reader;
static int input_eof;

void flow_console_set_input(FlowConsoleInput reader)
{
    input_reader = reader;
    input_eof = 0;
}

int flow_console_eof(void)
{
    return input_eof;
}

void flow_console_read(FlowValue* result)
{
    fflush(stdout);
    if (input_reader) {
        input_reader(result, &input_eof);
        return;
    }
    size_t capacity = 128;
    size_t length = 0;
    char* line = flow_allocate(capacity);
    int next;
    while ((next = fgetc(stdin)) != EOF && next != '\n') {
        if (length == capacity) {
            if (capacity > SIZE_MAX / 2) {
                fputs("FlowLang runtime error: Console input line is too large.\n", stderr);
                exit(EXIT_FAILURE);
            }
            capacity *= 2;
            char* grown = GC_REALLOC(line, capacity);
            if (!grown) {
                fputs("FlowLang runtime error: Could not allocate console input.\n", stderr);
                exit(EXIT_FAILURE);
            }
            line = grown;
        }
        line[length++] = (char)next;
    }
    input_eof = next == EOF && length == 0;
    if (next == '\n' && length && line[length - 1] == '\r')
        --length;
    *result = (FlowValue){0, line, length};
}

static void quoted(FILE* output, const unsigned char* data, uint64_t length)
{
    fputc('"', output);
    uint64_t start = 0;
    for (uint64_t i = 0; i < length; ++i) {
        const unsigned char character = data[i];
        if (character >= 32 && character != '"' && character != '\\')
            continue;
        if (i > start)
            fwrite(data + start, 1, (size_t)(i - start), output);
        if (character == '"' || character == '\\') {
            fputc('\\', output);
            fputc(character, output);
        } else if (character == '\n') {
            fputs("\\n", output);
        } else if (character == '\r') {
            fputs("\\r", output);
        } else if (character == '\t') {
            fputs("\\t", output);
        } else {
            fprintf(output, "\\u%04x", (unsigned)character);
        }
        start = i + 1;
    }
    if (length > start)
        fwrite(data + start, 1, (size_t)(length - start), output);
    fputc('"', output);
}

size_t flow_encode_utf8(uint32_t character, unsigned char text[4])
{
    if (character < 0x80) {
        text[0] = (unsigned char)character;
        return 1;
    }
    if (character < 0x800) {
        text[0] = (unsigned char)(0xc0 | (character >> 6));
        text[1] = (unsigned char)(0x80 | (character & 0x3f));
        return 2;
    }
    if (character < 0x10000) {
        text[0] = (unsigned char)(0xe0 | (character >> 12));
        text[1] = (unsigned char)(0x80 | ((character >> 6) & 0x3f));
        text[2] = (unsigned char)(0x80 | (character & 0x3f));
        return 3;
    }
    text[0] = (unsigned char)(0xf0 | (character >> 18));
    text[1] = (unsigned char)(0x80 | ((character >> 12) & 0x3f));
    text[2] = (unsigned char)(0x80 | ((character >> 6) & 0x3f));
    text[3] = (unsigned char)(0x80 | (character & 0x3f));
    return 4;
}

void flow_console_part_to(FILE* output, int format, uint64_t bits, const char* text, uint64_t length)
{
    switch ((FlowConsoleFormat)format) {
    case FLOW_CONSOLE_TEXT:
        if (length)
            fwrite(text, 1, (size_t)length, output);
        break;
    case FLOW_CONSOLE_QUOTED: quoted(output, (const unsigned char*)text, length); break;
    case FLOW_CONSOLE_SIGNED: {
        int64_t number;
        memcpy(&number, &bits, sizeof(number));
        fprintf(output, "%" PRId64, number);
        break;
    }
    case FLOW_CONSOLE_UNSIGNED: fprintf(output, "%" PRIu64, bits); break;
    case FLOW_CONSOLE_REAL: {
        double number;
        memcpy(&number, &bits, sizeof(number));
        fprintf(output, "%.*g", (int)length, number);
        break;
    }
    case FLOW_CONSOLE_BOOL: fputs(bits ? "true" : "false", output); break;
    case FLOW_CONSOLE_CHAR:
    case FLOW_CONSOLE_QUOTED_CHAR: {
        unsigned char character[4];
        const size_t count = flow_encode_utf8((uint32_t)bits, character);
        if (format == FLOW_CONSOLE_QUOTED_CHAR)
            quoted(output, character, count);
        else
            fwrite(character, 1, count, output);
        break;
    }
    case FLOW_CONSOLE_JSON: {
        if (!text) {
            fputs("null", output);
            break;
        }
        const FlowValue arguments[3] = {{0, text, 0}, {0}, {0}};
        FlowValue result = {0};
        flow_standard_call(FLOW_JSON_STRINGIFY, arguments, &result);
        if (result.length)
            fwrite(result.data, 1, (size_t)result.length, output);
        break;
    }
    }
}

void flow_console_part(int format, uint64_t bits, const char* text, uint64_t length)
{
    flow_console_part_to(stdout, format, bits, text, length);
}
