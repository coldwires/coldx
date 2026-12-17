#pragma once

#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <webgpu/webgpu.h>

#include "render_backend.h"

// The WebGPU backend, for the web (Emscripten). Only webgpu_*.cpp include this.
namespace coldx::detail {

// Whether the page handed coldx a WebGPU device (cmake/web_shell.html asks for one before
// the game starts). Without one GraphicsDevice falls back to the CPU renderer.
bool WebGpuDeviceReady();
// A number no other WebGPU texture or effect has had (their Serial).
std::uint64_t NextWebGpuSerial();
std::unique_ptr<RenderBackend> CreateWebGpuBackend();

inline WGPUStringView WebGpuText(const char* s) { return WGPUStringView{s, std::strlen(s)}; }

// Shared by the backend and everything made from it, as DeviceToken is on SDL_GPU: cleared
// at Close, so a texture that outlives the backend skips its release.
struct WebGpuToken {
    WGPUDevice device = nullptr;
    WGPUQueue queue = nullptr;
    WGPUInstance instance = nullptr;  // for waiting on a read back
};

// Copies region of texture out, rows top to bottom, waiting for the GPU. WebGPU only reads
// back asynchronously, so the wait suspends the wasm until the browser has the pixels: the
// program must be linked with JSPI (coldx_game does it). False on failure, logged.
bool WebGpuReadTexture(const WebGpuToken& token, WGPUTexture texture, const Rectangle& region, Color* out);

class WebGpuTexture final : public BackendTexture {
public:
    WebGpuTexture(std::shared_ptr<WebGpuToken> token, WGPUTexture texture, int width, int height);
    ~WebGpuTexture() override;
    // Written on the queue at once, so it lands before anything the frame draws.
    bool Upload(const Color* pixels) override;
    bool Download(const Rectangle& region, Color* out) const override;
    WGPUTexture Handle() const { return texture_; }
    WGPUTextureView View() const { return view_; }
    // Never the same for two textures, unlike an address, which a new texture can reuse:
    // the sprite renderer keys its cached bind groups on it.
    std::uint64_t Serial() const { return serial_; }

private:
    std::shared_ptr<WebGpuToken> token_;
    std::uint64_t serial_;
    WGPUTexture texture_;
    WGPUTextureView view_;
    int width_;
    int height_;
};

class WebGpuBackend;

// An effect's WGSL fragment stage, and its pipelines, made on first use per blend state as
// GpuEffect does. An effect compiled without Tint has no WGSL: it is logged once and the
// built-in shader draws, as for an effect that fails anywhere else.
class WebGpuEffect final : public BackendEffect {
public:
    WebGpuEffect(const effect_format::Compiled& compiled, const std::string& name);
    ~WebGpuEffect() override { Release(); }
    // Null when it cannot draw, logged once.
    WGPURenderPipeline Pipeline(WebGpuBackend& backend, BlendState blend);
    // Its own group 2 (2 entries a texture slot) and group 3 (the parameters, when it has any).
    WGPUBindGroupLayout TextureLayout() const { return textures_; }
    WGPUBindGroupLayout UniformLayout() const { return uniforms_; }
    const effect_format::Compiled& Source() const { return compiled_; }
    // As WebGpuTexture's, for the same cache.
    std::uint64_t Serial() const { return serial_; }

private:
    bool Make(WebGpuBackend& backend);
    void Release();
    WGPUDevice Device() const { return token_ ? token_->device : nullptr; }

    const effect_format::Compiled& compiled_;
    const std::string& name_;
    std::shared_ptr<WebGpuToken> token_;
    WGPUShaderModule vertex_ = nullptr;
    WGPUShaderModule fragment_ = nullptr;
    WGPUBindGroupLayout empty_ = nullptr;
    WGPUBindGroupLayout vertexUniforms_ = nullptr;
    WGPUBindGroupLayout textures_ = nullptr;
    WGPUBindGroupLayout uniforms_ = nullptr;
    WGPUPipelineLayout layout_ = nullptr;
    WGPURenderPipeline pipelines_[4] = {};
    // Set by the browser when the WGSL or a pipeline is rejected, which it says later, not
    // when they are made. Shared with that callback, which may come after this is gone.
    std::shared_ptr<bool> rejected_ = std::make_shared<bool>(false);
    bool failed_ = false;
    std::uint64_t serial_;
};

// What the built-in sprite shader and every effect share: the WGSL module, the bind group
// layouts as SDL_GPU lays them out (group 0 vertex textures, unused, 1 the vertex
// uniforms, 2 a texture and sampler per slot, 3 the fragment uniforms), and the pipeline,
// which differs only in fragment stage, layout and blend.
WGPUShaderModule MakeWgslModule(WGPUDevice device, const char* code, std::size_t length);
WGPUBindGroupLayout MakeEmptyLayout(WGPUDevice device);
// Uniforms are bound at an offset given with each draw (a dynamic offset): every draw's
// live in one buffer.
WGPUBindGroupLayout MakeUniformLayout(WGPUDevice device, WGPUShaderStage stage, std::uint64_t minSize);
WGPUBindGroupLayout MakeTextureLayout(WGPUDevice device, std::size_t slots);
WGPURenderPipeline MakeSpritePipeline(WGPUDevice device, WGPUPipelineLayout layout, WGPUShaderModule vertex,
                                      WGPUShaderModule fragment, BlendState blend);

// Draws into backBuffer, then, at the end of the frame, onto the canvas through a pipeline
// of its own (WebGPU has no blit): letterboxed and scaled as Presentation says.
class WebGpuBackend final : public RenderBackend {
public:
    ~WebGpuBackend() override { Close(); }

    bool Open(SDL_Window* window, bool vsync, int width, int height) override;
    void ReleaseWindow() override;
    void Close() override;
    bool HasDevice() const override { return token_ != nullptr; }
    void SetVSync(bool) override {}  // a browser always presents with the display
    void ResizeHeadless(int width, int height) override;
    void SetPresentation(const Presentation& presentation) override;
    bool BeginFrame() override;
    void EndFrame() override;
    bool InFrame() const override { return inFrame_; }
    void Clear(Color color) override;
    void SetTarget(const BackendTexture* target, int width, int height) override;
    int BackBufferWidth() const override { return width_; }
    int BackBufferHeight() const override { return height_; }
    Rectangle PresentedArea() const override { return presented_; }
    bool ReadBackBuffer(Color* pixels) const override;
    std::unique_ptr<BackendTexture> CreateTexture(int width, int height, bool renderTarget) override;
    std::unique_ptr<BackendEffect> CreateEffect(const effect_format::Compiled& compiled, const std::string& name) override;
    std::unique_ptr<SpriteRenderer> CreateSpriteRenderer() override;

    const std::shared_ptr<WebGpuToken>& Token() const { return token_; }
    WGPUDevice Device() const { return token_ ? token_->device : nullptr; }
    // Null outside a frame. The current target is the back buffer unless the game set one.
    WGPUCommandEncoder Encoder() const { return inFrame_ ? encoder_ : nullptr; }
    WGPUTextureView CurrentTarget() const { return inFrame_ ? target_ : nullptr; }
    int CurrentTargetWidth() const { return targetWidth_; }
    int CurrentTargetHeight() const { return targetHeight_; }
    // Counts frames begun, so what is reused across frames knows when one starts.
    std::uint64_t FrameNumber() const { return frameNumber_; }
    // Released once the frame is submitted: the frame's commands still use it until then.
    void ReleaseAfterFrame(WGPUBuffer buffer) { frameBuffers_.push_back(buffer); }
    void ReleaseAfterFrame(WGPUBindGroup group) { frameGroups_.push_back(group); }

private:
    bool ResizeBackBuffer(int width, int height);
    void ConfigureSurface(int width, int height);
    WGPURenderPipeline PresentPipeline(bool smooth);
    void ReleaseFrameObjects();
    void ReleasePresentGroups();

    SDL_Window* window_ = nullptr;
    std::shared_ptr<WebGpuToken> token_;
    WGPUInstance instance_ = nullptr;
    WGPUSurface surface_ = nullptr;
    WGPUTextureFormat surfaceFormat_ = WGPUTextureFormat_BGRA8Unorm;
    int surfaceWidth_ = 0;
    int surfaceHeight_ = 0;
    WGPUTexture backBuffer_ = nullptr;
    WGPUTextureView backBufferView_ = nullptr;
    int width_ = 0;
    int height_ = 0;
    Presentation presentation_;
    Rectangle presented_;
    bool inFrame_ = false;
    WGPUCommandEncoder encoder_ = nullptr;
    WGPUTexture frameTexture_ = nullptr;  // the canvas's texture this frame
    WGPUTextureView target_ = nullptr;
    int targetWidth_ = 0;
    int targetHeight_ = 0;
    std::vector<WGPUBuffer> frameBuffers_;
    std::vector<WGPUBindGroup> frameGroups_;
    std::uint64_t frameNumber_ = 0;
    // Presenting's bind group per filter, made once for each back buffer.
    WGPUBindGroup presentGroups_[2] = {};
    // Presenting: a pipeline per filter, made on first use, and their samplers.
    WGPUBindGroupLayout presentLayout_ = nullptr;
    WGPURenderPipeline presentPipelines_[2] = {};
    WGPUSampler presentSamplers_[2] = {};
};

std::unique_ptr<SpriteRenderer> CreateWebGpuSpriteRenderer(WebGpuBackend& backend);

} // namespace coldx::detail
