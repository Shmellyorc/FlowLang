#include "render.h"
#include "probe.h"

#include <SDL3/SDL_opengl.h>

/* The pinned SDL release includes this public domain VGA bitmap. Rendering it
 * through our own atlas keeps debug text on the same OpenGL pipeline. */
#include "SDL_render_debug_font.h"
#include "shaders/material_glsl.h"

#define GL_FUNCTIONS(X) \
    X(GLuint, CreateShader, (GLenum)) \
    X(void, ShaderSource, (GLuint, GLsizei, const GLchar *const *, const GLint *)) \
    X(void, CompileShader, (GLuint)) \
    X(void, GetShaderiv, (GLuint, GLenum, GLint *)) \
    X(void, GetShaderInfoLog, (GLuint, GLsizei, GLsizei *, GLchar *)) \
    X(void, DeleteShader, (GLuint)) \
    X(GLuint, CreateProgram, (void)) \
    X(void, AttachShader, (GLuint, GLuint)) \
    X(void, LinkProgram, (GLuint)) \
    X(void, GetProgramiv, (GLuint, GLenum, GLint *)) \
    X(void, GetProgramInfoLog, (GLuint, GLsizei, GLsizei *, GLchar *)) \
    X(void, DeleteProgram, (GLuint)) \
    X(void, UseProgram, (GLuint)) \
    X(GLuint, GetUniformBlockIndex, (GLuint, const GLchar *)) \
    X(void, UniformBlockBinding, (GLuint, GLuint, GLuint)) \
    X(void, GenVertexArrays, (GLsizei, GLuint *)) \
    X(void, BindVertexArray, (GLuint)) \
    X(void, DeleteVertexArrays, (GLsizei, const GLuint *)) \
    X(void, GenBuffers, (GLsizei, GLuint *)) \
    X(void, BindBuffer, (GLenum, GLuint)) \
    X(void, BindBufferBase, (GLenum, GLuint, GLuint)) \
    X(void, BufferData, (GLenum, GLsizeiptr, const void *, GLenum)) \
    X(void, BufferSubData, (GLenum, GLintptr, GLsizeiptr, const void *)) \
    X(void, DeleteBuffers, (GLsizei, const GLuint *)) \
    X(void, EnableVertexAttribArray, (GLuint)) \
    X(void, VertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void *)) \
    X(void, GenTextures, (GLsizei, GLuint *)) \
    X(void, BindTexture, (GLenum, GLuint)) \
    X(void, TexParameteri, (GLenum, GLenum, GLint)) \
    X(void, TexImage2D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *)) \
    X(void, DeleteTextures, (GLsizei, const GLuint *)) \
    X(void, PixelStorei, (GLenum, GLint)) \
    X(void, DrawArrays, (GLenum, GLint, GLsizei)) \
    X(void, Viewport, (GLint, GLint, GLsizei, GLsizei)) \
    X(void, Scissor, (GLint, GLint, GLsizei, GLsizei)) \
    X(void, Enable, (GLenum)) \
    X(void, Disable, (GLenum)) \
    X(void, BlendFuncSeparate, (GLenum, GLenum, GLenum, GLenum)) \
    X(void, ClearColor, (GLfloat, GLfloat, GLfloat, GLfloat)) \
    X(void, Clear, (GLbitfield)) \
    X(void, ReadPixels, (GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *)) \
    X(GLenum, GetError, (void))

typedef struct {
#define DECLARE_GL(return_type, name, args) return_type (APIENTRYP name) args;
    GL_FUNCTIONS(DECLARE_GL)
#undef DECLARE_GL
} GlFunctions;

typedef struct {
    float x, y, u, v;
    FlowColor color;
} Vertex;

enum { VERTEX_CAPACITY = 6 * 1024, FONT_SIZE = 8, FONT_COLUMNS = 16, FONT_ROWS = 6 };

typedef struct {
    GlFunctions gl;
    SDL_Window *window;
    SDL_GLContext context;
    int width, height;
    int pixel_width, pixel_height;
    SDL_Rect viewport;
    GLuint program, vao, vertex_buffer, material_buffer, white, font;
    Vertex vertices[VERTEX_CAPACITY];
    int queued;
    GLuint batch_texture;
    FlowMaterialUniforms batch_material;
} GlRenderer;

static const char vertex_shader[] =
    "#version 330 core\n"
    "layout(location = 0) in vec2 position;\n"
    "layout(location = 1) in vec2 uv;\n"
    "layout(location = 2) in vec4 color;\n"
    "out vec4 in_var_COLOR0;\n"
    "out vec2 in_var_TEXCOORD0;\n"
    "void main() {\n"
    "    gl_Position = vec4(position, 0.0, 1.0);\n"
    "    in_var_COLOR0 = color;\n"
    "    in_var_TEXCOORD0 = uv;\n"
    "}\n";

static bool configure_window(void)
{
    SDL_GL_ResetAttributes();
#ifdef __APPLE__
    /* Apple exposes a 4.1 core context and GLSL 3.30 is available within it. */
    const int major = 4, minor = 1;
#else
    const int major = 3, minor = 3;
#endif
    return SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, major) &&
           SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, minor) &&
           SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE) &&
           SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG) &&
           SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1) &&
           SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
}

static bool load_api(GlRenderer *renderer)
{
#define LOAD_GL(return_type, name, args) \
    renderer->gl.name = (return_type (APIENTRYP) args)SDL_GL_GetProcAddress("gl" #name); \
    if (!renderer->gl.name) \
        return SDL_SetError("OpenGL entry point gl%s is unavailable", #name);
    GL_FUNCTIONS(LOAD_GL)
#undef LOAD_GL
    return true;
}

static GLuint compile(const GlFunctions *gl, GLenum stage, const char *source)
{
    const GLuint shader = gl->CreateShader(stage);
    if (!shader) {
        SDL_SetError("Could not allocate an OpenGL shader");
        return 0;
    }
    GLint compiled;
    gl->ShaderSource(shader, 1, &source, NULL);
    gl->CompileShader(shader);
    gl->GetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
    if (!compiled) {
        char log[1024] = {0};
        gl->GetShaderInfoLog(shader, sizeof(log), NULL, log);
        gl->DeleteShader(shader);
        SDL_SetError("OpenGL shader: %s", log);
        return 0;
    }
    return shader;
}

static bool create_program(GlRenderer *renderer)
{
    const GlFunctions *gl = &renderer->gl;
    const GLuint vertex = compile(gl, GL_VERTEX_SHADER, vertex_shader);
    if (!vertex)
        return false;
    const GLuint fragment = compile(gl, GL_FRAGMENT_SHADER, material_glsl);
    if (!fragment) {
        gl->DeleteShader(vertex);
        return false;
    }
    renderer->program = gl->CreateProgram();
    GLint linked = 0;
    if (renderer->program) {
        gl->AttachShader(renderer->program, vertex);
        gl->AttachShader(renderer->program, fragment);
        gl->LinkProgram(renderer->program);
        gl->GetProgramiv(renderer->program, GL_LINK_STATUS, &linked);
    }
    gl->DeleteShader(vertex);
    gl->DeleteShader(fragment);
    if (!linked) {
        char log[1024] = {0};
        if (renderer->program)
            gl->GetProgramInfoLog(renderer->program, sizeof(log), NULL, log);
        return SDL_SetError("OpenGL program link failed: %s", log);
    }
    const GLuint block = gl->GetUniformBlockIndex(renderer->program, "type_Material");
    if (block == GL_INVALID_INDEX)
        return SDL_SetError("OpenGL material uniform block is unavailable");
    gl->UniformBlockBinding(renderer->program, block, 0);
    return true;
}

static void flush(GlRenderer *renderer)
{
    if (!renderer->queued)
        return;
    const GlFunctions *gl = &renderer->gl;
    gl->BindTexture(GL_TEXTURE_2D, renderer->batch_texture);
    gl->BindBuffer(GL_UNIFORM_BUFFER, renderer->material_buffer);
    gl->BufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(renderer->batch_material), &renderer->batch_material);
    gl->BindBuffer(GL_ARRAY_BUFFER, renderer->vertex_buffer);
    gl->BufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(renderer->queued * sizeof(Vertex)), renderer->vertices, GL_STREAM_DRAW);
    gl->DrawArrays(GL_TRIANGLES, 0, renderer->queued);
    renderer->queued = 0;
}

static GLuint upload(GlRenderer *renderer, int width, int height, int stride, const void *pixels)
{
    const GlFunctions *gl = &renderer->gl;
    GLuint texture = 0;
    gl->GenTextures(1, &texture);
    if (!texture) {
        SDL_SetError("Could not allocate an OpenGL texture");
        return 0;
    }
    gl->BindTexture(GL_TEXTURE_2D, texture);
    gl->TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    gl->TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    gl->TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl->TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gl->PixelStorei(GL_UNPACK_ROW_LENGTH, stride / 4);
    gl->TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    gl->PixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    const GLenum error = gl->GetError();
    if (error != GL_NO_ERROR) {
        gl->DeleteTextures(1, &texture);
        SDL_SetError("OpenGL texture upload failed (0x%x)", (unsigned)error);
        return 0;
    }
    return texture;
}

static GLuint create_font(GlRenderer *renderer)
{
    const int width = FONT_COLUMNS * FONT_SIZE, height = FONT_ROWS * FONT_SIZE;
    uint32_t pixels[FONT_COLUMNS * FONT_ROWS * FONT_SIZE * FONT_SIZE] = {0};
    for (int ch = 33; ch <= 126; ++ch) {
        const int cell = ch - 32;
        const int x = (cell % FONT_COLUMNS) * FONT_SIZE;
        const int y = (cell / FONT_COLUMNS) * FONT_SIZE;
        const Uint8 *glyph = SDL_RenderDebugTextFontData + (ch - 33) * FONT_SIZE;
        for (int row = 0; row < FONT_SIZE; ++row)
            for (int col = 0; col < FONT_SIZE; ++col)
                if (glyph[row] & (1 << col))
                    pixels[(y + row) * width + x + col] = UINT32_MAX;
    }
    return upload(renderer, width, height, width * 4, pixels);
}

static void refresh_viewport(GlRenderer *renderer)
{
    int width = 0, height = 0;
    SDL_GetWindowSizeInPixels(renderer->window, &width, &height);
    renderer->pixel_width = width;
    renderer->pixel_height = height;
    const double scale = SDL_min((double)width / renderer->width, (double)height / renderer->height);
    const int logical_width = (int)(renderer->width * scale + 0.5);
    const int logical_height = (int)(renderer->height * scale + 0.5);
    renderer->viewport = (SDL_Rect){(width - logical_width) / 2, (height - logical_height) / 2,
        logical_width, logical_height};
    renderer->gl.Viewport(renderer->viewport.x, height - renderer->viewport.y - logical_height,
        logical_width, logical_height);
}

static void destroy(void *context)
{
    GlRenderer *renderer = context;
    const GlFunctions *gl = &renderer->gl;
    if (renderer->white)
        gl->DeleteTextures(1, &renderer->white);
    if (renderer->font)
        gl->DeleteTextures(1, &renderer->font);
    if (renderer->material_buffer)
        gl->DeleteBuffers(1, &renderer->material_buffer);
    if (renderer->vertex_buffer)
        gl->DeleteBuffers(1, &renderer->vertex_buffer);
    if (renderer->vao)
        gl->DeleteVertexArrays(1, &renderer->vao);
    if (renderer->program)
        gl->DeleteProgram(renderer->program);
    if (renderer->context)
        SDL_GL_DestroyContext(renderer->context);
    SDL_free(renderer);
}

static void *create(SDL_Window *window, enum FlowBackend backend, int width, int height)
{
    (void)backend;
    GlRenderer *renderer = SDL_calloc(1, sizeof(*renderer));
    if (!renderer) {
        SDL_OutOfMemory();
        return NULL;
    }
    renderer->window = window;
    renderer->width = width;
    renderer->height = height;
    renderer->context = SDL_GL_CreateContext(window);
    if (!renderer->context || !load_api(renderer) || !create_program(renderer)) {
        destroy(renderer);
        return NULL;
    }
    const GlFunctions *gl = &renderer->gl;
    gl->UseProgram(renderer->program);
    gl->GenVertexArrays(1, &renderer->vao);
    gl->BindVertexArray(renderer->vao);
    gl->GenBuffers(1, &renderer->vertex_buffer);
    gl->BindBuffer(GL_ARRAY_BUFFER, renderer->vertex_buffer);
    gl->VertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), (const void *)offsetof(Vertex, x));
    gl->VertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), (const void *)offsetof(Vertex, u));
    gl->VertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(Vertex), (const void *)offsetof(Vertex, color));
    gl->EnableVertexAttribArray(0);
    gl->EnableVertexAttribArray(1);
    gl->EnableVertexAttribArray(2);
    gl->GenBuffers(1, &renderer->material_buffer);
    gl->BindBuffer(GL_UNIFORM_BUFFER, renderer->material_buffer);
    gl->BufferData(GL_UNIFORM_BUFFER, sizeof(FlowMaterialUniforms), NULL, GL_STREAM_DRAW);
    gl->BindBufferBase(GL_UNIFORM_BUFFER, 0, renderer->material_buffer);
    gl->Enable(GL_BLEND);
    gl->BlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    if (gl->GetError() != GL_NO_ERROR) {
        SDL_SetError("Could not initialize OpenGL draw buffers");
        destroy(renderer);
        return NULL;
    }
    const uint32_t white = UINT32_MAX;
    renderer->white = upload(renderer, 1, 1, 4, &white);
    if (renderer->white)
        renderer->font = create_font(renderer);
    if (!renderer->font) {
        destroy(renderer);
        return NULL;
    }
    SDL_GL_SetSwapInterval(1);
    refresh_viewport(renderer);
    return renderer;
}

static bool prepare_materials(void *context)
{
    const GlRenderer *renderer = context;
    return renderer->program != 0;
}

static void window_to_scene(void *context, float x, float y, float out[2])
{
    GlRenderer *renderer = context;
    int width = 0, height = 0;
    SDL_GetWindowSize(renderer->window, &width, &height);
    refresh_viewport(renderer);
    const SDL_Rect viewport = renderer->viewport;
    if (width > 0 && height > 0 && viewport.w > 0 && viewport.h > 0) {
        out[0] = (x * renderer->pixel_width / width - viewport.x) * renderer->width / viewport.w;
        out[1] = (y * renderer->pixel_height / height - viewport.y) * renderer->height / viewport.h;
    }
}

static void clear(void *context, const FlowColor *color)
{
    GlRenderer *renderer = context;
    /* Clear discards queued draws just as a full color clear discards draws
     * already submitted earlier in the same frame. */
    renderer->queued = 0;
    refresh_viewport(renderer);
    const GlFunctions *gl = &renderer->gl;
    const SDL_Rect viewport = renderer->viewport;
    if (viewport.w != renderer->pixel_width || viewport.h != renderer->pixel_height) {
        gl->ClearColor(0, 0, 0, 1);
        gl->Clear(GL_COLOR_BUFFER_BIT);
        gl->Enable(GL_SCISSOR_TEST);
        gl->Scissor(viewport.x, renderer->pixel_height - viewport.y - viewport.h, viewport.w, viewport.h);
    }
    gl->ClearColor(color->red / 255.0f, color->green / 255.0f, color->blue / 255.0f, color->alpha / 255.0f);
    gl->Clear(GL_COLOR_BUFFER_BIT);
    gl->Disable(GL_SCISSOR_TEST);
}

static void present(void *context)
{
    GlRenderer *renderer = context;
    refresh_viewport(renderer);
    flush(renderer);
    if (flow_probe_sample()) {
        Uint8 color[4] = {0};
        const SDL_Rect viewport = renderer->viewport;
        const int x = viewport.x + 191 * viewport.w / 640;
        const int y = renderer->pixel_height - 1 - viewport.y - 207 * viewport.h / 400;
        renderer->gl.ReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, color);
        SDL_Log("Workshop pixel %u: %u %u %u %u", flow_probe_frame, color[0], color[1], color[2], color[3]);
    }
    SDL_GL_SwapWindow(renderer->window);
}

static void quad(GlRenderer *renderer, GLuint texture, const FlowRect *area, const FlowColor *color,
    float u0, float v0, float u1, float v1, const FlowMaterialUniforms *material)
{
    static const FlowMaterialUniforms blank = {0};
    if (!material)
        material = &blank;
    if (renderer->queued && (renderer->queued == VERTEX_CAPACITY || renderer->batch_texture != texture ||
            SDL_memcmp(&renderer->batch_material, material, sizeof(*material)) != 0))
        flush(renderer);
    if (!renderer->queued) {
        renderer->batch_texture = texture;
        renderer->batch_material = *material;
    }
    const float left = 2.0f * area->x / renderer->width - 1.0f;
    const float top = 1.0f - 2.0f * area->y / renderer->height;
    const float right = 2.0f * (area->x + area->width) / renderer->width - 1.0f;
    const float bottom = 1.0f - 2.0f * (area->y + area->height) / renderer->height;
    const Vertex vertices[] = {
        {left, top, u0, v0, *color}, {left, bottom, u0, v1, *color}, {right, bottom, u1, v1, *color},
        {left, top, u0, v0, *color}, {right, bottom, u1, v1, *color}, {right, top, u1, v0, *color},
    };
    SDL_memcpy(&renderer->vertices[renderer->queued], vertices, sizeof(vertices));
    renderer->queued += SDL_arraysize(vertices);
}

static void fill(void *context, const FlowRect *area, const FlowColor *color)
{
    GlRenderer *renderer = context;
    quad(renderer, renderer->white, area, color, 0, 0, 1, 1, NULL);
}

static FlowTexture create_texture(void *context, SDL_Surface *surface)
{
    GlRenderer *renderer = context;
    SDL_Surface *rgba = SDL_ConvertSurface(surface, SDL_PIXELFORMAT_RGBA32);
    if (!rgba)
        return 0;
    const GLuint texture = upload(renderer, rgba->w, rgba->h, rgba->pitch, rgba->pixels);
    SDL_DestroySurface(rgba);
    return texture;
}

static void destroy_texture(void *context, FlowTexture resource)
{
    GlRenderer *renderer = context;
    const GLuint texture = (GLuint)resource;
    if (renderer->batch_texture == texture)
        flush(renderer);
    renderer->gl.DeleteTextures(1, &texture);
}

static void sprite(void *context, FlowTexture texture, const FlowRect *area, const FlowColor *tint,
    const FlowMaterialUniforms *material)
{
    quad(context, (GLuint)texture, area, tint, 0, 0, 1, 1, material);
}

static void text(void *context, const char *value, float x, float y, const FlowColor *color)
{
    GlRenderer *renderer = context;
    FlowRect rect = {x, y, FONT_SIZE, FONT_SIZE};
    Uint32 ch;
    while ((ch = SDL_StepUTF8(&value, NULL)) != 0) {
        if (ch == '\n') {
            rect.x = x;
            rect.y += FONT_SIZE;
            continue;
        }
        if (ch != ' ') {
            const unsigned cell = (ch >= 33 && ch <= 126 ? ch : '?') - 32;
            const unsigned col = cell % FONT_COLUMNS, row = cell / FONT_COLUMNS;
            quad(renderer, renderer->font, &rect, color, (float)col / FONT_COLUMNS,
                (float)row / FONT_ROWS, (float)(col + 1) / FONT_COLUMNS, (float)(row + 1) / FONT_ROWS, NULL);
        }
        rect.x += FONT_SIZE;
    }
}

const FlowRenderDriver flow_render_gl = {
    .window_flags = SDL_WINDOW_OPENGL,
    .configure_window = configure_window,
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
