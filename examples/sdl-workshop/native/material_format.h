#ifndef FLOWLANG_MATERIAL_FORMAT_H
#define FLOWLANG_MATERIAL_FORMAT_H

#include <stddef.h>
#include <string.h>

enum { FLOW_MATERIAL_STEPS = 8 };
enum { FLOW_MATERIAL_TINT = 1, FLOW_MATERIAL_FLASH, FLOW_MATERIAL_GRAYSCALE };
#define FLOW_MATERIAL_HEADER "FlowLang Sprite Shader 1"

typedef struct {
    int operation;
    unsigned char red, green, blue;
} FlowMaterialStep;

typedef struct {
    FlowMaterialStep steps[FLOW_MATERIAL_STEPS];
    size_t count;
} FlowMaterial;

static inline const char *flow_material_operation(int operation)
{
    switch (operation) {
    case FLOW_MATERIAL_TINT: return "tint";
    case FLOW_MATERIAL_FLASH: return "flash";
    case FLOW_MATERIAL_GRAYSCALE: return "grayscale";
    default: return "";
    }
}

static inline int flow_material_number(const char **position)
{
    const char *p = *position;
    if (*p != ' ' && *p != '\t')
        return -1;
    while (*p == ' ' || *p == '\t')
        ++p;
    if (*p < '0' || *p > '9')
        return -1;
    unsigned value = 0;
    while (*p >= '0' && *p <= '9') {
        value = value * 10 + (unsigned)(*p++ - '0');
        if (value > 255)
            return -1;
    }
    *position = p;
    return (int)value;
}

static inline int flow_material_parse(const char *source, FlowMaterial *out)
{
    const size_t header_length = sizeof(FLOW_MATERIAL_HEADER) - 1;
    if (strncmp(source, FLOW_MATERIAL_HEADER, header_length) != 0)
        return 0;
    const char *p = source + header_length;
    out->count = 0;
    if (*p == '\r')
        ++p;
    if (*p != '\n' && *p != '\0')
        return 0;
    while (*p == '\n') {
        ++p;
        if (!*p)
            break;
        if (out->count == FLOW_MATERIAL_STEPS)
            return 0;
        FlowMaterialStep step = {0, 255, 255, 255};
        for (int op = FLOW_MATERIAL_TINT; op <= FLOW_MATERIAL_GRAYSCALE; ++op) {
            const char *name = flow_material_operation(op);
            const size_t length = strlen(name);
            if (strncmp(p, name, length) != 0)
                continue;
            step.operation = op;
            p += length;
            if (op != FLOW_MATERIAL_GRAYSCALE) {
                const int red = flow_material_number(&p);
                const int green = flow_material_number(&p);
                const int blue = flow_material_number(&p);
                if (red < 0 || green < 0 || blue < 0)
                    return 0;
                step.red = (unsigned char)red;
                step.green = (unsigned char)green;
                step.blue = (unsigned char)blue;
            }
            break;
        }
        if (*p == '\r')
            ++p;
        if (*p != '\n' && *p != '\0')
            return 0;
        if (!step.operation)
            return 0;
        out->steps[out->count++] = step;
    }
    return 1;
}

#endif
