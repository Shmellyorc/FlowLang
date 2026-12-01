#include "opengl.h"
#include "sdlwindow.h"

#include <SDL3/SDL_video.h>
#include <SDL3/SDL_timer.h>
#include <SDL3/SDL_opengl.h>

#include <algorithm>
#include <limits>
#include <map>
#include <unordered_map>
#include <vector>

namespace flow::render {
namespace {

// Load GL through SDL so the renderer uses the entry points for its context.
#define FLOW_GL_FUNCTIONS(X) \
    X(decltype(&glGetError), GetError) X(decltype(&glEnable), Enable) X(decltype(&glDisable), Disable) \
    X(decltype(&glViewport), Viewport) X(decltype(&glScissor), Scissor) X(decltype(&glClear), Clear) \
    X(decltype(&glClearColor), ClearColor) X(decltype(&glBlendFunc), BlendFunc) \
    X(decltype(&glGenTextures), GenTextures) X(decltype(&glDeleteTextures), DeleteTextures) \
    X(decltype(&glBindTexture), BindTexture) X(decltype(&glPixelStorei), PixelStorei) \
    X(decltype(&glTexImage2D), TexImage2D) X(decltype(&glTexParameteri), TexParameteri) \
    X(decltype(&glDrawElements), DrawElements) X(PFNGLACTIVETEXTUREPROC, ActiveTexture) \
    X(PFNGLGENBUFFERSPROC, GenBuffers) X(PFNGLDELETEBUFFERSPROC, DeleteBuffers) X(PFNGLBINDBUFFERPROC, BindBuffer) \
    X(PFNGLBUFFERDATAPROC, BufferData) X(PFNGLBUFFERSUBDATAPROC, BufferSubData) X(PFNGLBINDBUFFERRANGEPROC, BindBufferRange) \
    X(PFNGLGENVERTEXARRAYSPROC, GenVertexArrays) X(PFNGLDELETEVERTEXARRAYSPROC, DeleteVertexArrays) \
    X(PFNGLBINDVERTEXARRAYPROC, BindVertexArray) X(PFNGLENABLEVERTEXATTRIBARRAYPROC, EnableVertexAttribArray) \
    X(PFNGLDISABLEVERTEXATTRIBARRAYPROC, DisableVertexAttribArray) X(PFNGLVERTEXATTRIBPOINTERPROC, VertexAttribPointer) \
    X(PFNGLGENSAMPLERSPROC, GenSamplers) X(PFNGLDELETESAMPLERSPROC, DeleteSamplers) \
    X(PFNGLSAMPLERPARAMETERIPROC, SamplerParameteri) X(PFNGLBINDSAMPLERPROC, BindSampler) \
    X(PFNGLCREATESHADERPROC, CreateShader) X(PFNGLSHADERSOURCEPROC, ShaderSource) X(PFNGLCOMPILESHADERPROC, CompileShader) \
    X(PFNGLGETSHADERIVPROC, GetShaderiv) X(PFNGLGETSHADERINFOLOGPROC, GetShaderInfoLog) X(PFNGLDELETESHADERPROC, DeleteShader) \
    X(PFNGLCREATEPROGRAMPROC, CreateProgram) X(PFNGLATTACHSHADERPROC, AttachShader) X(PFNGLLINKPROGRAMPROC, LinkProgram) \
    X(PFNGLGETPROGRAMIVPROC, GetProgramiv) X(PFNGLGETPROGRAMINFOLOGPROC, GetProgramInfoLog) \
    X(PFNGLUSEPROGRAMPROC, UseProgram) X(PFNGLDELETEPROGRAMPROC, DeleteProgram) \
    X(PFNGLGETUNIFORMLOCATIONPROC, GetUniformLocation) X(PFNGLUNIFORM1IPROC, Uniform1i) \
    X(PFNGLGETUNIFORMBLOCKINDEXPROC, GetUniformBlockIndex) X(PFNGLUNIFORMBLOCKBINDINGPROC, UniformBlockBinding) \
    X(PFNGLGENFRAMEBUFFERSPROC, GenFramebuffers) X(PFNGLDELETEFRAMEBUFFERSPROC, DeleteFramebuffers) \
    X(PFNGLBINDFRAMEBUFFERPROC, BindFramebuffer) X(PFNGLFRAMEBUFFERTEXTURE2DPROC, FramebufferTexture2D) \
    X(PFNGLCHECKFRAMEBUFFERSTATUSPROC, CheckFramebufferStatus) X(PFNGLBLITFRAMEBUFFERPROC, BlitFramebuffer)

struct Gl {
#define MEMBER(type, name) type name = nullptr;
    FLOW_GL_FUNCTIONS(MEMBER)
#undef MEMBER

    Result<void> load()
    {
#define LOAD(type, name) \
        name = reinterpret_cast<type>(SDL_GL_GetProcAddress("gl" #name)); \
        if (!name) return std::unexpected("OpenGL entry point gl" #name " is unavailable.");
        FLOW_GL_FUNCTIONS(LOAD)
#undef LOAD
        return {};
    }
};
#undef FLOW_GL_FUNCTIONS

struct BufferState {
    GLuint name;
    BufferUsage usage;
    std::size_t capacity;
};

using Slot = std::pair<std::uint32_t, std::uint32_t>;

struct GlBinding {
    BindingKind kind;
    GLuint unit;
};

struct PipelineState {
    GLuint program;
    GLsizei stride;
    std::vector<VertexAttribute> attributes;
    std::map<Slot, GlBinding> bindings;
    Blend blend;
};

class GlDevice final : public Device {
public:
    GlDevice(SdlWindow& window, SDL_GLContext context, const Gl& functions)
        : window_(window), context_(context), gl_(functions)
    {
        gl_.GenVertexArrays(1, &vao_);
        gl_.BindVertexArray(vao_);
        (void)setVsync(window_.wantsVsync());
    }

    ~GlDevice() override
    {
        SDL_GL_MakeCurrent(window_.nativeWindow(), context_);
        for (const auto& [id, buffer] : buffers_)
            gl_.DeleteBuffers(1, &buffer.name);
        for (const auto& [id, texture] : textures_)
            gl_.DeleteTextures(1, &texture);
        for (const auto& [id, sampler] : samplers_)
            gl_.DeleteSamplers(1, &sampler);
        for (const auto& [id, pipeline] : pipelines_)
            gl_.DeleteProgram(pipeline.program);
        gl_.DeleteFramebuffers(1, &framebuffer_);
        gl_.DeleteTextures(1, &viewportTexture_);
        gl_.DeleteVertexArrays(1, &vao_);
        SDL_GL_DestroyContext(context_);
    }

    TextureFormat backbufferFormat() const override { return TextureFormat::Rgba8Unorm; }

    Result<void> setVsync(bool enabled) override
    {
        const bool applied = SDL_GL_SetSwapInterval(enabled ? 1 : 0);
        paceInSoftware_ = enabled && !applied;
        if (!applied)
            return std::unexpected(enabled ? "VSync is unavailable; the OpenGL backend will pace frames in software."
                                           : "The OpenGL driver did not disable VSync.");
        return {};
    }

    Result<Buffer> createBuffer(BufferUsage usage, std::size_t capacity) override
    {
        if (!capacity || capacity > std::size_t(std::numeric_limits<GLsizeiptr>::max()))
            return std::unexpected("Invalid OpenGL buffer capacity.");
        GLuint name = 0;
        gl_.GenBuffers(1, &name);
        gl_.BindBuffer(GL_COPY_WRITE_BUFFER, name);
        gl_.BufferData(GL_COPY_WRITE_BUFFER, GLsizeiptr(capacity), nullptr, GL_DYNAMIC_DRAW);
        if (!check()) {
            gl_.DeleteBuffers(1, &name);
            return std::unexpected("OpenGL could not allocate the buffer.");
        }
        buffers_.emplace(++id_, BufferState{name, usage, capacity});
        return Buffer{id_};
    }

    Result<void> upload(Buffer buffer, std::size_t offset, std::span<const std::byte> bytes) override
    {
        const auto entry = buffers_.find(buffer.id);
        if (entry == buffers_.end() || offset > entry->second.capacity || bytes.size() > entry->second.capacity - offset)
            return std::unexpected("OpenGL buffer upload is out of range.");
        gl_.BindBuffer(GL_COPY_WRITE_BUFFER, entry->second.name);
        gl_.BufferSubData(GL_COPY_WRITE_BUFFER, GLintptr(offset), GLsizeiptr(bytes.size()), bytes.data());
        return check();
    }

    Result<Texture> createTexture(TextureDesc desc, std::span<const std::byte> pixels, std::size_t pitch) override
    {
        const auto [width, height] = desc.size;
        if (!width || !height || width > std::numeric_limits<GLsizei>::max() || height > std::numeric_limits<GLsizei>::max() ||
            pitch < std::size_t(width) * 4 || pitch % 4 || pitch / 4 > std::numeric_limits<GLint>::max() ||
            pixels.size() / pitch < height)
            return std::unexpected("Invalid RGBA texture dimensions or row pitch.");
        GLuint name = 0;
        gl_.GenTextures(1, &name);
        gl_.BindTexture(GL_TEXTURE_2D, name);
        gl_.PixelStorei(GL_UNPACK_ROW_LENGTH, GLint(pitch / 4));
        gl_.TexImage2D(GL_TEXTURE_2D, 0, desc.format == TextureFormat::Rgba8Srgb ? GL_SRGB8_ALPHA8 : GL_RGBA8,
            GLsizei(width), GLsizei(height), 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        gl_.PixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        if (const auto status = check(); !status) {
            gl_.DeleteTextures(1, &name);
            return std::unexpected(status.error());
        }
        textures_.emplace(++id_, name);
        return Texture{id_};
    }

    Result<Sampler> createSampler(SamplerDesc desc) override
    {
        const auto filter = desc.filter == SamplerDesc::Filter::Nearest ? GL_NEAREST : GL_LINEAR;
        GLuint name = 0;
        gl_.GenSamplers(1, &name);
        gl_.SamplerParameteri(name, GL_TEXTURE_MIN_FILTER, filter);
        gl_.SamplerParameteri(name, GL_TEXTURE_MAG_FILTER, filter);
        gl_.SamplerParameteri(name, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        gl_.SamplerParameteri(name, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        if (const auto status = check(); !status) {
            gl_.DeleteSamplers(1, &name);
            return std::unexpected(status.error());
        }
        samplers_.emplace(++id_, name);
        return Sampler{id_};
    }

    Result<Pipeline> createPipeline(const PipelineDesc& desc) override
    {
        if (desc.vertex.stage != ShaderStage::Vertex || desc.fragment.stage != ShaderStage::Fragment ||
            !desc.vertexStride || desc.vertexStride > std::numeric_limits<GLsizei>::max() ||
            desc.colorFormat != backbufferFormat())
            return std::unexpected("Invalid OpenGL pipeline description.");
        for (const auto& attribute : desc.attributes) {
            const unsigned size = attribute.format == VertexFormat::Float2 ? 8 :
                attribute.format == VertexFormat::Float3 ? 12 : attribute.format == VertexFormat::Float4 ? 16 : 4;
            if (attribute.offset > desc.vertexStride || size > desc.vertexStride - attribute.offset)
                return std::unexpected("OpenGL vertex attribute extends past the vertex stride.");
        }
        auto vertex = compile(desc.vertex);
        if (!vertex)
            return std::unexpected(vertex.error());
        auto fragment = compile(desc.fragment);
        if (!fragment) {
            gl_.DeleteShader(*vertex);
            return std::unexpected(fragment.error());
        }
        const auto program = gl_.CreateProgram();
        gl_.AttachShader(program, *vertex);
        gl_.AttachShader(program, *fragment);
        gl_.LinkProgram(program);
        gl_.DeleteShader(*vertex);
        gl_.DeleteShader(*fragment);
        GLint ok = GL_FALSE;
        gl_.GetProgramiv(program, GL_LINK_STATUS, &ok);
        if (!ok) {
            GLint length = 0;
            gl_.GetProgramiv(program, GL_INFO_LOG_LENGTH, &length);
            std::string log(std::max(length, 0), '\0');
            gl_.GetProgramInfoLog(program, length, &length, log.data());
            log.resize(std::max(length, 0));
            gl_.DeleteProgram(program);
            return std::unexpected("OpenGL program link failed: " + log);
        }

        PipelineState pipeline{program, GLsizei(desc.vertexStride), {desc.attributes.begin(), desc.attributes.end()}, {}, desc.blend};
        gl_.UseProgram(program);
        GLuint sampler = 0, uniform = 0;
        for (const auto& binding : desc.bindings) {
            const Slot slot{binding.slot.set, binding.slot.binding};
            if (pipeline.bindings.contains(slot)) {
                gl_.DeleteProgram(program);
                return std::unexpected("Duplicate OpenGL pipeline binding.");
            }
            const std::string name(binding.shaderName);
            if (binding.kind == BindingKind::SampledTexture) {
                const auto location = gl_.GetUniformLocation(program, name.c_str());
                if (location < 0) {
                    gl_.DeleteProgram(program);
                    return std::unexpected("Missing OpenGL sampler " + name + ".");
                }
                gl_.Uniform1i(location, GLint(sampler));
                pipeline.bindings.emplace(slot, GlBinding{binding.kind, sampler++});
            } else {
                const auto location = gl_.GetUniformBlockIndex(program, name.c_str());
                if (location == GL_INVALID_INDEX) {
                    gl_.DeleteProgram(program);
                    return std::unexpected("Missing OpenGL uniform block " + name + ".");
                }
                gl_.UniformBlockBinding(program, location, uniform);
                pipeline.bindings.emplace(slot, GlBinding{binding.kind, uniform++});
            }
        }
        if (const auto status = check(); !status) {
            gl_.DeleteProgram(program);
            return std::unexpected(status.error());
        }
        pipelines_.emplace(++id_, std::move(pipeline));
        return Pipeline{id_};
    }

    void destroy(Buffer buffer) override
    {
        if (auto entry = buffers_.extract(buffer.id))
            gl_.DeleteBuffers(1, &entry.mapped().name);
    }

    void destroy(Texture texture) override
    {
        if (auto entry = textures_.extract(texture.id))
            gl_.DeleteTextures(1, &entry.mapped());
    }

    void destroy(Sampler sampler) override
    {
        if (auto entry = samplers_.extract(sampler.id))
            gl_.DeleteSamplers(1, &entry.mapped());
    }

    void destroy(Pipeline pipeline) override
    {
        if (active_ == pipeline.id)
            active_ = 0;
        if (auto entry = pipelines_.extract(pipeline.id))
            gl_.DeleteProgram(entry.mapped().program);
    }

    Result<bool> beginFrame(std::array<float, 4> color, Extent target) override
    {
        if (frame_)
            return std::unexpected("An OpenGL frame is already open.");
        drawable_ = window_.drawableSize();
        if (!drawable_.width || !drawable_.height || (SDL_GetWindowFlags(window_.nativeWindow()) & SDL_WINDOW_MINIMIZED))
            return false;
        offscreen_ = target.width && target.height;
        if (offscreen_) {
            if (const auto ready = prepareViewport(target); !ready)
                return std::unexpected(ready.error());
            gl_.BindFramebuffer(GL_FRAMEBUFFER, framebuffer_);
        } else {
            gl_.BindFramebuffer(GL_FRAMEBUFFER, 0);
        }
        size_ = offscreen_ ? target : drawable_;
        gl_.Viewport(0, 0, GLsizei(size_.width), GLsizei(size_.height));
        gl_.Disable(GL_SCISSOR_TEST);
        gl_.ClearColor(color[0], color[1], color[2], color[3]);
        gl_.Clear(GL_COLOR_BUFFER_BIT);
        if (const auto status = check(); !status)
            return std::unexpected(status.error());
        active_ = 0;
        frame_ = true;
        return true;
    }

    void setScissor(Rect rect) override
    {
        if (!frame_)
            return;
        const auto x = std::min(rect.x, size_.width);
        const auto y = std::min(rect.y, size_.height);
        const auto width = std::min(rect.width, size_.width - x);
        const auto height = std::min(rect.height, size_.height - y);
        gl_.Enable(GL_SCISSOR_TEST);
        gl_.Scissor(GLint(x), GLint(size_.height - y - height), GLsizei(width), GLsizei(height));
    }

    void bindPipeline(Pipeline handle) override
    {
        auto pipeline = pipelines_.find(handle.id);
        if (!frame_ || pipeline == pipelines_.end()) {
            active_ = 0;
            return;
        }
        active_ = handle.id;
        gl_.UseProgram(pipeline->second.program);
        if (pipeline->second.blend == Blend::PremultipliedAlpha) {
            gl_.Enable(GL_BLEND);
            gl_.BlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        } else {
            gl_.Disable(GL_BLEND);
        }
    }

    void bindUniform(BindingSlot slot, Buffer buffer, std::size_t offset, std::size_t bytes) override
    {
        auto entry = buffers_.find(buffer.id);
        const auto* layout = binding(slot, BindingKind::UniformBuffer);
        if (layout && entry != buffers_.end() && entry->second.usage == BufferUsage::Uniform &&
            offset <= entry->second.capacity && bytes && bytes <= entry->second.capacity - offset)
            gl_.BindBufferRange(GL_UNIFORM_BUFFER, layout->unit, entry->second.name, GLintptr(offset), GLsizeiptr(bytes));
    }

    void bindTexture(BindingSlot slot, Texture texture, Sampler sampler) override
    {
        const auto* layout = binding(slot, BindingKind::SampledTexture);
        const auto tex = textures_.find(texture.id);
        const auto sample = samplers_.find(sampler.id);
        if (layout && tex != textures_.end() && sample != samplers_.end()) {
            gl_.ActiveTexture(GL_TEXTURE0 + layout->unit);
            gl_.BindTexture(GL_TEXTURE_2D, tex->second);
            gl_.BindSampler(layout->unit, sample->second);
        }
    }

    void drawIndexed(const IndexedDraw& draw) override
    {
        const auto pipeline = pipelines_.find(active_);
        const auto vertex = buffers_.find(draw.vertices.id);
        const auto index = buffers_.find(draw.indices.id);
        const std::size_t indexSize = draw.indexFormat == IndexFormat::Uint16 ? 2 : 4;
        if (!frame_ || pipeline == pipelines_.end() || vertex == buffers_.end() || index == buffers_.end() ||
            vertex->second.usage != BufferUsage::Vertex || index->second.usage != BufferUsage::Index ||
            draw.indexCount > std::numeric_limits<GLsizei>::max() || draw.firstIndex > index->second.capacity / indexSize ||
            draw.indexCount > index->second.capacity / indexSize - draw.firstIndex)
            return;
        gl_.BindVertexArray(vao_);
        gl_.BindBuffer(GL_ARRAY_BUFFER, vertex->second.name);
        gl_.BindBuffer(GL_ELEMENT_ARRAY_BUFFER, index->second.name);
        for (const auto& attribute : pipeline->second.attributes) {
            const bool packed = attribute.format == VertexFormat::Unorm8x4;
            const auto size = attribute.format == VertexFormat::Float2 ? 2 :
                attribute.format == VertexFormat::Float3 ? 3 : 4;
            gl_.EnableVertexAttribArray(attribute.location);
            gl_.VertexAttribPointer(attribute.location, size, packed ? GL_UNSIGNED_BYTE : GL_FLOAT, packed,
                pipeline->second.stride, reinterpret_cast<const void*>(std::uintptr_t(attribute.offset)));
        }
        gl_.DrawElements(GL_TRIANGLES, GLsizei(draw.indexCount), indexSize == 2 ? GL_UNSIGNED_SHORT : GL_UNSIGNED_INT,
            reinterpret_cast<const void*>(std::uintptr_t(draw.firstIndex) * indexSize));
        for (const auto& attribute : pipeline->second.attributes)
            gl_.DisableVertexAttribArray(attribute.location);
    }

    Result<void> presentViewport(ViewportRect to, SamplerDesc::Filter filter, std::array<float, 4> bars) override
    {
        if (!frame_ || !offscreen_)
            return std::unexpected("There is no viewport to present.");
        gl_.Disable(GL_SCISSOR_TEST);
        gl_.BindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        gl_.ClearColor(bars[0], bars[1], bars[2], bars[3]);
        gl_.Clear(GL_COLOR_BUFFER_BIT);
        const int top = int(drawable_.height) - to.y;
        gl_.BindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer_);
        gl_.BlitFramebuffer(0, 0, GLint(size_.width), GLint(size_.height),
            to.x, top - to.height, to.x + to.width, top, GL_COLOR_BUFFER_BIT,
            filter == SamplerDesc::Filter::Nearest ? GL_NEAREST : GL_LINEAR);
        return present();
    }

    Result<void> present() override
    {
        if (!frame_)
            return std::unexpected("No OpenGL frame to present.");
        discardFrame();
        if (const auto status = check(); !status)
            return status;
        if (!SDL_GL_SwapWindow(window_.nativeWindow()))
            return std::unexpected(SDL_GetError());
        if (paceInSoftware_)
            SDL_Delay(16);
        return {};
    }

    void discardFrame() override
    {
        active_ = 0;
        frame_ = false;
    }

private:
    Result<void> prepareViewport(Extent target)
    {
        if (target.width == viewportSize_.width && target.height == viewportSize_.height)
            return {};
        if (!framebuffer_) {
            gl_.GenFramebuffers(1, &framebuffer_);
            gl_.GenTextures(1, &viewportTexture_);
        }
        gl_.BindTexture(GL_TEXTURE_2D, viewportTexture_);
        gl_.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, GLsizei(target.width), GLsizei(target.height),
            0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        gl_.BindFramebuffer(GL_FRAMEBUFFER, framebuffer_);
        gl_.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, viewportTexture_, 0);
        if (const auto status = check(); !status)
            return status;
        if (gl_.CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
            return std::unexpected("OpenGL could not allocate the game viewport.");
        viewportSize_ = target;
        return {};
    }

    Result<void> check() const
    {
        const auto code = gl_.GetError();
        if (code != GL_NO_ERROR)
            return std::unexpected("OpenGL error " + std::to_string(code) + ".");
        return {};
    }

    Result<GLuint> compile(const ShaderArtifact& artifact)
    {
        if (artifact.format != ShaderFormat::Glsl || artifact.entry != "main" || artifact.bytes.empty() ||
            artifact.bytes.size() > std::size_t(std::numeric_limits<GLint>::max()))
            return std::unexpected("OpenGL shaders need GLSL source with a main entry point.");
        const auto shader = gl_.CreateShader(artifact.stage == ShaderStage::Vertex ? GL_VERTEX_SHADER : GL_FRAGMENT_SHADER);
        const auto* source = reinterpret_cast<const GLchar*>(artifact.bytes.data());
        const auto size = GLint(artifact.bytes.size());
        gl_.ShaderSource(shader, 1, &source, &size);
        gl_.CompileShader(shader);
        GLint ok = GL_FALSE;
        gl_.GetShaderiv(shader, GL_COMPILE_STATUS, &ok);
        if (ok)
            return shader;
        GLint length = 0;
        gl_.GetShaderiv(shader, GL_INFO_LOG_LENGTH, &length);
        std::string log(std::max(length, 0), '\0');
        gl_.GetShaderInfoLog(shader, length, &length, log.data());
        log.resize(std::max(length, 0));
        gl_.DeleteShader(shader);
        return std::unexpected(std::string(artifact.stage == ShaderStage::Vertex ? "Vertex" : "Fragment") +
            " shader did not compile: " + log);
    }

    const GlBinding* binding(BindingSlot slot, BindingKind kind) const
    {
        const auto pipeline = pipelines_.find(active_);
        if (!frame_ || pipeline == pipelines_.end())
            return nullptr;
        const auto entry = pipeline->second.bindings.find({slot.set, slot.binding});
        return entry != pipeline->second.bindings.end() && entry->second.kind == kind ? &entry->second : nullptr;
    }

    SdlWindow& window_;
    SDL_GLContext context_;
    Gl gl_;
    GLuint vao_ = 0;
    GLuint framebuffer_ = 0, viewportTexture_ = 0;
    bool paceInSoftware_ = false;
    bool offscreen_ = false;
    bool frame_ = false;
    Extent size_, drawable_, viewportSize_;
    std::uint64_t id_ = 0;
    std::uint64_t active_ = 0;
    std::unordered_map<std::uint64_t, BufferState> buffers_;
    std::unordered_map<std::uint64_t, GLuint> textures_;
    std::unordered_map<std::uint64_t, GLuint> samplers_;
    std::unordered_map<std::uint64_t, PipelineState> pipelines_;
};

} // namespace

Result<std::unique_ptr<Device>> OpenGLFactory::createDevice(Window& window)
{
    auto* sdlWindow = dynamic_cast<SdlWindow*>(&window);
    if (!sdlWindow)
        return std::unexpected("OpenGL requires an SDL3 game window.");
    const auto context = SDL_GL_CreateContext(sdlWindow->nativeWindow());
    if (!context)
        return std::unexpected(SDL_GetError());
    Gl gl;
    if (const auto loaded = gl.load(); !loaded) {
        SDL_GL_DestroyContext(context);
        return std::unexpected(loaded.error());
    }
    return std::make_unique<GlDevice>(*sdlWindow, context, gl);
}

} // namespace flow::render
