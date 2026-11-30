#include "render.h"
#include "probe.h"

unsigned flow_probe_frame;
bool flow_probe_resume;

#if defined(_WIN32) && defined(FLOW_ENGINE_DLL)
#define FLOW_API __declspec(dllexport)
#elif defined(FLOW_ENGINE_DLL)
#define FLOW_API __attribute__((visibility("default")))
#else
#define FLOW_API
#endif

enum { TEXTURE_SLOTS = 128, SOUND_SLOTS = 32, MATERIAL_SLOTS = 64 };

typedef struct {
    SDL_AudioStream *stream;
    Uint8 *buffer;
    int length;
} Sound;

static struct {
    SDL_Window *window;
    const FlowRenderDriver *driver;
    void *renderer;
    FlowMaterial materials[MATERIAL_SLOTS];
    uint64_t materialIds[MATERIAL_SLOTS];
    FlowTexture textures[TEXTURE_SLOTS];
    uint64_t textureIds[TEXTURE_SLOTS];
    Sound sounds[SOUND_SLOTS];
    uint64_t soundIds[SOUND_SLOTS];
    SDL_AudioDeviceID audio;
    bool pressed[SDL_SCANCODE_COUNT];
    bool running;
    bool initialized;
    bool audioInitialized;
    int32_t backend;
    uint64_t lastFrame;
    float delta;
} engine;
static uint64_t nextId = 1;

FLOW_API void flow_native_engine_close(void)
{
    if (!engine.initialized)
        return;
    for (unsigned i = 0; i < SOUND_SLOTS; ++i) {
        if (engine.sounds[i].stream)
            SDL_DestroyAudioStream(engine.sounds[i].stream);
        SDL_free(engine.sounds[i].buffer);
    }
    if (engine.audio)
        SDL_CloseAudioDevice(engine.audio);
    if (engine.audioInitialized)
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
    if (engine.renderer) {
        for (unsigned i = 0; i < TEXTURE_SLOTS; ++i)
            if (engine.textures[i])
                engine.driver->destroy_texture(engine.renderer, engine.textures[i]);
        engine.driver->destroy(engine.renderer);
    }
    if (engine.window)
        SDL_DestroyWindow(engine.window);
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    SDL_zero(engine);
}

static const struct {
    const char *name;
    const FlowRenderDriver *driver;
} backends[] = {
    [BACKEND_METAL] = {"metal", &flow_render_sdl_gpu},
    [BACKEND_D3D12] = {"direct3d12", &flow_render_sdl_gpu},
    [BACKEND_VULKAN] = {"vulkan", &flow_render_sdl_gpu},
    [BACKEND_OPENGL] = {"opengl", &flow_render_gl},
};

static bool open_renderer(const char *title, int32_t width, int32_t height, enum FlowBackend backend)
{
    const FlowRenderDriver *driver = backends[backend].driver;
    if (!driver->configure_window || driver->configure_window()) {
        engine.window = SDL_CreateWindow(title, width, height,
            SDL_WINDOW_HIDDEN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | driver->window_flags);
        if (engine.window)
            engine.renderer = driver->create(engine.window, backend, width, height);
    }
    if (engine.renderer && SDL_ShowWindow(engine.window)) {
        engine.backend = backend;
        engine.driver = driver;
        SDL_Log("Engine2D renderer: %s", backends[backend].name);
        return true;
    }
    SDL_LogError(SDL_LOG_CATEGORY_RENDER, "Engine2D %s: %s", backends[backend].name, SDL_GetError());
    if (engine.renderer)
        driver->destroy(engine.renderer);
    if (engine.window)
        SDL_DestroyWindow(engine.window);
    engine.renderer = NULL;
    engine.window = NULL;
    return false;
}

FLOW_API int32_t flow_native_engine_open(const char *title, int32_t width, int32_t height, int32_t backend)
{
    if (engine.initialized || width < 1 || height < 1 || backend < 0 || backend > BACKEND_OPENGL)
        return 0;
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "Engine2D video: %s", SDL_GetError());
        return 0;
    }
    engine.initialized = true;
#ifdef __APPLE__
    const enum FlowBackend defaults[] = {BACKEND_OPENGL, BACKEND_METAL};
#elif defined(_WIN32)
    const enum FlowBackend defaults[] = {BACKEND_OPENGL, BACKEND_D3D12, BACKEND_VULKAN};
#else
    const enum FlowBackend defaults[] = {BACKEND_OPENGL, BACKEND_VULKAN};
#endif
    bool opened = false;
    if (backend)
        opened = open_renderer(title, width, height, backend);
    else
        for (size_t i = 0; !opened && i < SDL_arraysize(defaults); ++i)
            opened = open_renderer(title, width, height, defaults[i]);
    if (!opened) {
        flow_native_engine_close();
        return 0;
    }
    engine.running = true;
    engine.lastFrame = SDL_GetTicksNS();
    return 1;
}

FLOW_API int32_t flow_native_engine_backend(void) { return engine.backend; }
FLOW_API int32_t flow_native_engine_supports_shaders(void) { return engine.renderer && engine.driver->prepare_materials(engine.renderer); }

FLOW_API int32_t flow_native_engine_poll(void)
{
    if (!engine.running)
        return 0;
    SDL_zeroa(engine.pressed);
    SDL_Event event;
    const SDL_WindowID window = SDL_GetWindowID(engine.window);
    while (SDL_PollEvent(&event)) {
        if (event.type == SDL_EVENT_QUIT ||
            (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && event.window.windowID == window))
            engine.running = false;
        if (event.type == SDL_EVENT_KEY_DOWN && event.key.windowID == window && !event.key.repeat &&
            (unsigned)event.key.scancode < SDL_SCANCODE_COUNT)
            engine.pressed[event.key.scancode] = true;
    }
    const uint64_t now = SDL_GetTicksNS();
    engine.delta = SDL_min(0.1f, (float)((double)(now - engine.lastFrame) / 1000000000.0));
    engine.lastFrame = now;
    flow_probe_input(engine.pressed, &engine.delta);
    return engine.running;
}

FLOW_API int32_t flow_native_engine_pressed(int32_t key)
{
    return engine.running && (unsigned)key < SDL_SCANCODE_COUNT && engine.pressed[key];
}

FLOW_API int32_t flow_native_engine_down(int32_t key)
{
    if (flow_probe_frame)
        return key == SDL_SCANCODE_RIGHT && flow_probe_right();
    int count;
    const bool *keys = SDL_GetKeyboardState(&count);
    return engine.running && key >= 0 && key < count && SDL_GetKeyboardFocus() == engine.window && keys[key];
}

FLOW_API float flow_native_engine_delta(void) { return engine.delta; }

FLOW_API void flow_native_engine_mouse(float out[2])
{
    out[0] = out[1] = 0;
    if (!engine.renderer)
        return;
    float x, y;
    SDL_GetMouseState(&x, &y);
    engine.driver->window_to_scene(engine.renderer, x, y, out);
}

FLOW_API int32_t flow_native_engine_mouse_down(int32_t button)
{
    return engine.running && button >= 1 && button <= 5 && SDL_GetMouseFocus() == engine.window &&
        (SDL_GetMouseState(NULL, NULL) & SDL_BUTTON_MASK(button)) != 0;
}

typedef struct { uint64_t token; } Handle;

FLOW_API void flow_native_engine_clear(const FlowColor *color)
{
    if (engine.renderer)
        engine.driver->clear(engine.renderer, color);
}

FLOW_API void flow_native_engine_present(void)
{
    if (engine.renderer)
        engine.driver->present(engine.renderer);
}

FLOW_API void flow_native_engine_rect(const FlowRect *area, const FlowColor *color)
{
    if (engine.renderer && area->width > 0 && area->height > 0)
        engine.driver->fill(engine.renderer, area, color);
}

FLOW_API int32_t flow_native_engine_overlaps(const FlowRect *a, const FlowRect *b)
{
    const SDL_FRect first = {a->x, a->y, a->width, a->height};
    const SDL_FRect second = {b->x, b->y, b->width, b->height};
    return SDL_HasRectIntersectionFloat(&first, &second);
}

static int slot(const uint64_t *ids, size_t size, uint64_t id)
{
    for (size_t i = 0; i < size; ++i)
        if (ids[i] == id)
            return (int)i;
    return -1;
}

FLOW_API void flow_native_engine_load_sprite(Handle *out, const char *path)
{
    out->token = 0;
    const int i = slot(engine.textureIds, TEXTURE_SLOTS, 0);
    if (!engine.renderer || i < 0)
        return;
    SDL_Surface *surface = SDL_LoadPNG(path);
    if (!surface) {
        SDL_LogError(SDL_LOG_CATEGORY_RENDER, "Engine2D sprite %s: %s", path, SDL_GetError());
        return;
    }
    engine.textures[i] = engine.driver->create_texture(engine.renderer, surface);
    SDL_DestroySurface(surface);
    if (engine.textures[i])
        out->token = engine.textureIds[i] = nextId++;
}

FLOW_API void flow_native_engine_free_sprite(const Handle *handle)
{
    if (!handle->token)
        return;
    const int i = slot(engine.textureIds, TEXTURE_SLOTS, handle->token);
    if (i >= 0) {
        engine.driver->destroy_texture(engine.renderer, engine.textures[i]);
        engine.textures[i] = 0;
        engine.textureIds[i] = 0;
    }
}

static void draw_sprite(const Handle *handle, const FlowRect *area, const FlowColor *color,
    const FlowMaterialUniforms *material)
{
    if (!handle->token || !(area->width > 0 && area->height > 0))
        return;
    const int i = slot(engine.textureIds, TEXTURE_SLOTS, handle->token);
    if (i >= 0)
        engine.driver->sprite(engine.renderer, engine.textures[i], area, color, material);
}

FLOW_API void flow_native_engine_sprite(const Handle *handle, const FlowRect *area, const FlowColor *color)
{
    draw_sprite(handle, area, color, NULL);
}

FLOW_API void flow_native_engine_load_sound(Handle *out, const char *path)
{
    out->token = 0;
    const int i = slot(engine.soundIds, SOUND_SLOTS, 0);
    if (!engine.initialized || i < 0)
        return;
    if (!engine.audioInitialized)
        engine.audioInitialized = SDL_InitSubSystem(SDL_INIT_AUDIO);
    if (!engine.audioInitialized)
        return;
    if (!engine.audio)
        engine.audio = SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, NULL);
    if (!engine.audio)
        return;
    SDL_AudioSpec source, destination;
    Uint8 *buffer;
    Uint32 length;
    if (!SDL_LoadWAV(path, &source, &buffer, &length))
        return;
    SDL_AudioStream *stream = NULL;
    if (length <= INT32_MAX && SDL_GetAudioDeviceFormat(engine.audio, &destination, NULL))
        stream = SDL_CreateAudioStream(&source, &destination);
    if (stream && SDL_BindAudioStream(engine.audio, stream)) {
        engine.sounds[i] = (Sound){stream, buffer, (int)length};
        out->token = engine.soundIds[i] = nextId++;
        return;
    }
    if (stream)
        SDL_DestroyAudioStream(stream);
    SDL_free(buffer);
}

FLOW_API void flow_native_engine_play_sound(const Handle *handle)
{
    if (!handle->token)
        return;
    const int i = slot(engine.soundIds, SOUND_SLOTS, handle->token);
    if (i >= 0) {
        const Sound *sound = &engine.sounds[i];
        SDL_ClearAudioStream(sound->stream);
        if (SDL_PutAudioStreamData(sound->stream, sound->buffer, sound->length))
            SDL_FlushAudioStream(sound->stream);
    }
}

FLOW_API void flow_native_engine_free_sound(const Handle *handle)
{
    if (!handle->token)
        return;
    const int i = slot(engine.soundIds, SOUND_SLOTS, handle->token);
    if (i >= 0) {
        SDL_DestroyAudioStream(engine.sounds[i].stream);
        SDL_free(engine.sounds[i].buffer);
        engine.sounds[i] = (Sound){0};
        engine.soundIds[i] = 0;
    }
}

FLOW_API void flow_native_engine_text(const char *text, float x, float y, const FlowColor *color)
{
    if (engine.renderer)
        engine.driver->text(engine.renderer, text, x, y, color);
}

FLOW_API void flow_native_engine_load_material(Handle *out, const char *path)
{
    out->token = 0;
    const int i = slot(engine.materialIds, MATERIAL_SLOTS, 0);
    if (!engine.initialized || i < 0)
        return;
    size_t length = 0;
    char *source = SDL_LoadFile(path, &length);
    if (!source || SDL_strlen(source) != length || !flow_material_parse(source, &engine.materials[i])) {
        SDL_LogError(SDL_LOG_CATEGORY_RENDER, "Engine2D could not read sprite shader %s", path);
    } else if (flow_native_engine_supports_shaders()) {
        out->token = engine.materialIds[i] = nextId++;
    }
    SDL_free(source);
}

FLOW_API void flow_native_engine_free_material(const Handle *handle)
{
    if (!handle->token)
        return;
    const int i = slot(engine.materialIds, MATERIAL_SLOTS, handle->token);
    if (i >= 0)
        engine.materialIds[i] = 0;
}

FLOW_API void flow_native_engine_material(const Handle *sprite, const FlowRect *area, const FlowColor *tint,
    const Handle *handle, float flash_amount)
{
    const int i = handle->token ? slot(engine.materialIds, MATERIAL_SLOTS, handle->token) : -1;
    if (i < 0) {
        flow_native_engine_sprite(sprite, area, tint);
        return;
    }
    const FlowMaterial *material = &engine.materials[i];
    FlowMaterialUniforms uniforms = {0};
    for (size_t step = 0; step < material->count; ++step) {
        const FlowMaterialStep *source = &material->steps[step];
        uniforms.steps[step][0] = source->red / 255.0f;
        uniforms.steps[step][1] = source->green / 255.0f;
        uniforms.steps[step][2] = source->blue / 255.0f;
        uniforms.steps[step][3] = (float)source->operation;
    }
    uniforms.settings[0] = flash_amount > 0 ? SDL_min(flash_amount, 1.0f) : 0;
    uniforms.settings[1] = (float)material->count;
    draw_sprite(sprite, area, tint, &uniforms);
}
