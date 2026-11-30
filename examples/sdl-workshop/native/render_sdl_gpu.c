#include "render.h"
#include "probe.h"

#include <SDL3/SDL_gpu.h>
#include <SDL3/SDL_render.h>

#include "shaders/material_dxil.h"
#include "shaders/material_msl.h"
#include "shaders/material_spv.h"

typedef struct {
    SDL_GPUDevice *device;
    SDL_Renderer *renderer;
    SDL_GPUShader *material_shader;
    SDL_GPURenderState *material_state;
    enum FlowBackend backend;
} GpuRenderer;

static void destroy(void *context)
{
    GpuRenderer *gpu = context;
    if (gpu->material_state)
        SDL_DestroyGPURenderState(gpu->material_state);
    if (gpu->material_shader)
        SDL_ReleaseGPUShader(gpu->device, gpu->material_shader);
    if (gpu->renderer)
        SDL_DestroyRenderer(gpu->renderer);
    if (gpu->device)
        SDL_DestroyGPUDevice(gpu->device);
    SDL_free(gpu);
}

static void *create(SDL_Window *window, enum FlowBackend backend, int width, int height)
{
    static const char *const names[] = {
        [BACKEND_METAL] = "metal",
        [BACKEND_D3D12] = "direct3d12",
        [BACKEND_VULKAN] = "vulkan",
    };
    GpuRenderer *gpu = SDL_calloc(1, sizeof(*gpu));
    if (!gpu) {
        SDL_OutOfMemory();
        return NULL;
    }
    gpu->backend = backend;
    gpu->device = SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_MSL | SDL_GPU_SHADERFORMAT_DXIL |
        SDL_GPU_SHADERFORMAT_SPIRV, false, names[backend]);
#if defined(__APPLE__) && defined(__x86_64__)
    if (!gpu->device && backend == BACKEND_METAL) {
        // Mac1 GPUs can draw to the ordinary SDR swapchain and sample sprites.
        // Engine2D does not render into sRGB textures.
        const SDL_PropertiesID properties = SDL_CreateProperties();
        if (properties) {
            if (SDL_SetStringProperty(properties, SDL_PROP_GPU_DEVICE_CREATE_NAME_STRING, "metal") &&
                SDL_SetBooleanProperty(properties, SDL_PROP_GPU_DEVICE_CREATE_DEBUGMODE_BOOLEAN, false) &&
                SDL_SetBooleanProperty(properties, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_MSL_BOOLEAN, true) &&
                SDL_SetBooleanProperty(properties, SDL_PROP_GPU_DEVICE_CREATE_METAL_ALLOW_MACFAMILY1_BOOLEAN, true))
                gpu->device = SDL_CreateGPUDeviceWithProperties(properties);
            SDL_DestroyProperties(properties);
        }
    }
#endif
    if (gpu->device)
        gpu->renderer = SDL_CreateGPURenderer(gpu->device, window);
    if (!gpu->renderer ||
        !SDL_SetRenderLogicalPresentation(gpu->renderer, width, height, SDL_LOGICAL_PRESENTATION_LETTERBOX) ||
        !SDL_SetRenderDrawBlendMode(gpu->renderer, SDL_BLENDMODE_BLEND)) {
        destroy(gpu);
        return NULL;
    }
    SDL_SetRenderVSync(gpu->renderer, 1);
    return gpu;
}

static bool prepare_materials(void *context)
{
    GpuRenderer *gpu = context;
    if (gpu->material_state)
        return true;
    SDL_GPUShaderCreateInfo shader = {
        .entrypoint = "main",
        .stage = SDL_GPU_SHADERSTAGE_FRAGMENT,
        .num_samplers = 1,
        .num_uniform_buffers = 1,
    };
    switch (gpu->backend) {
    case BACKEND_METAL:
        shader.entrypoint = "main0";
        shader.format = SDL_GPU_SHADERFORMAT_MSL;
        shader.code = material_msl;
        shader.code_size = sizeof(material_msl);
        break;
    case BACKEND_D3D12:
        shader.format = SDL_GPU_SHADERFORMAT_DXIL;
        shader.code = material_dxil;
        shader.code_size = sizeof(material_dxil);
        break;
    case BACKEND_VULKAN:
        shader.format = SDL_GPU_SHADERFORMAT_SPIRV;
        shader.code = material_spv;
        shader.code_size = sizeof(material_spv);
        break;
    default:
        return false;
    }
    SDL_GPUShader *fragment = SDL_CreateGPUShader(gpu->device, &shader);
    if (fragment) {
        SDL_GPURenderStateCreateInfo state = {.fragment_shader = fragment};
        gpu->material_state = SDL_CreateGPURenderState(gpu->renderer, &state);
        if (gpu->material_state) {
            gpu->material_shader = fragment;
            return true;
        }
        SDL_ReleaseGPUShader(gpu->device, fragment);
    }
    SDL_LogError(SDL_LOG_CATEGORY_RENDER, "Engine2D sprite material: %s", SDL_GetError());
    return false;
}

static void window_to_scene(void *context, float x, float y, float out[2])
{
    GpuRenderer *gpu = context;
    SDL_RenderCoordinatesFromWindow(gpu->renderer, x, y, &out[0], &out[1]);
}

static void set_color(SDL_Renderer *renderer, const FlowColor *color)
{
    SDL_SetRenderDrawColor(renderer, color->red, color->green, color->blue, color->alpha);
}

static void clear(void *context, const FlowColor *color)
{
    GpuRenderer *gpu = context;
    set_color(gpu->renderer, color);
    SDL_RenderClear(gpu->renderer);
}

static void present(void *context)
{
    GpuRenderer *gpu = context;
    if (flow_probe_sample()) {
        SDL_Surface *surface = SDL_RenderReadPixels(gpu->renderer, NULL);
        Uint8 color[4] = {0};
        if (surface && SDL_ReadSurfacePixel(surface, 191 * surface->w / 640, 207 * surface->h / 400,
                                            &color[0], &color[1], &color[2], &color[3]))
            SDL_Log("Workshop pixel %u: %u %u %u %u", flow_probe_frame, color[0], color[1], color[2], color[3]);
        else
            SDL_Log("Workshop readback: %s", SDL_GetError());
        SDL_DestroySurface(surface);
    }
    SDL_RenderPresent(gpu->renderer);
}

static void fill(void *context, const FlowRect *area, const FlowColor *color)
{
    GpuRenderer *gpu = context;
    const SDL_FRect rect = {area->x, area->y, area->width, area->height};
    set_color(gpu->renderer, color);
    SDL_RenderFillRect(gpu->renderer, &rect);
}

static FlowTexture create_texture(void *context, SDL_Surface *surface)
{
    GpuRenderer *gpu = context;
    SDL_Texture *texture = SDL_CreateTextureFromSurface(gpu->renderer, surface);
    if (texture)
        SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_NEAREST);
    return (FlowTexture)texture;
}

static void destroy_texture(void *context, FlowTexture texture)
{
    (void)context;
    SDL_DestroyTexture((SDL_Texture *)texture);
}

static void sprite(void *context, FlowTexture resource, const FlowRect *area,
    const FlowColor *tint, const FlowMaterialUniforms *material)
{
    GpuRenderer *gpu = context;
    SDL_Texture *texture = (SDL_Texture *)resource;
    const SDL_FRect rect = {area->x, area->y, area->width, area->height};
    const bool use_material = material && gpu->material_state &&
        SDL_SetGPURenderStateFragmentUniforms(gpu->material_state, 0, material, sizeof(*material)) &&
        SDL_SetGPURenderState(gpu->renderer, gpu->material_state);
    SDL_SetTextureColorMod(texture, tint->red, tint->green, tint->blue);
    SDL_SetTextureAlphaMod(texture, tint->alpha);
    SDL_RenderTexture(gpu->renderer, texture, NULL, &rect);
    if (use_material)
        SDL_SetGPURenderState(gpu->renderer, NULL);
}

static void text(void *context, const char *value, float x, float y, const FlowColor *color)
{
    GpuRenderer *gpu = context;
    set_color(gpu->renderer, color);
    SDL_RenderDebugText(gpu->renderer, x, y, value);
}

const FlowRenderDriver flow_render_sdl_gpu = {
    .create = create,
    .destroy = destroy,
    .prepare_materials = prepare_materials,
    .window_to_scene = window_to_scene,
    .clear = clear,
    .present = present,
    .fill = fill,
    .create_texture = create_texture,
    .destroy_texture = destroy_texture,
    .sprite = sprite,
    .text = text,
};
