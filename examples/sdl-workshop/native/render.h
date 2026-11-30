#ifndef FLOWLANG_ENGINE_RENDER_H
#define FLOWLANG_ENGINE_RENDER_H

#include <SDL3/SDL.h>
#include <stdint.h>

#include "material_format.h"

enum FlowBackend {
    BACKEND_AUTO,
    BACKEND_METAL,
    BACKEND_D3D12,
    BACKEND_VULKAN,
    BACKEND_OPENGL,
};

typedef struct { uint8_t red, green, blue, alpha; } FlowColor;
typedef struct { float x, y, width, height; } FlowRect;
typedef uintptr_t FlowTexture;

typedef struct {
    float steps[FLOW_MATERIAL_STEPS][4];
    float settings[4];
} FlowMaterialUniforms;

/* All calls run on the window thread. Logical coordinates use a top-left
 * origin and letterbox to the size chosen in Engine2D.Open. The engine owns
 * the SDL window and destroys all texture handles before destroying the backend. */
typedef struct {
    SDL_WindowFlags window_flags;
    bool (*configure_window)(void);
    void *(*create)(SDL_Window *, enum FlowBackend, int width, int height);
    void (*destroy)(void *);
    bool (*prepare_materials)(void *);
    void (*window_to_scene)(void *, float x, float y, float out[2]);
    void (*clear)(void *, const FlowColor *);
    void (*present)(void *);
    void (*fill)(void *, const FlowRect *, const FlowColor *);
    FlowTexture (*create_texture)(void *, SDL_Surface *);
    void (*destroy_texture)(void *, FlowTexture);
    void (*sprite)(void *, FlowTexture, const FlowRect *, const FlowColor *, const FlowMaterialUniforms *);
    void (*text)(void *, const char *, float x, float y, const FlowColor *);
} FlowRenderDriver;

extern const FlowRenderDriver flow_render_gl;
extern const FlowRenderDriver flow_render_sdl_gpu;

#endif
