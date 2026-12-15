#pragma once

#include <cstring>
#include <memory>
#include <vector>

#include <webgpu/webgpu.h>

#include "render_backend.h"

// The WebGPU backend, for the web (Emscripten). Only webgpu_*.cpp include this.
namespace coldx::detail {

// Whether the page handed coldx a WebGPU device (cmake/web_shell.html asks for one before
// the game starts). Without one GraphicsDevice falls back to the CPU renderer.
bool WebGpuDeviceReady();
std::unique_ptr<RenderBackend> CreateWebGpuBackend();

inline WGPUStringView WebGpuText(const char* s) { return WGPUStringView{s, std::strlen(s)}; }

// Shared by the backend and everything made from it, as DeviceToken is on SDL_GPU: cleared
// at Close, so a texture that outlives the backend skips its release.
struct WebGpuToken {
    WGPUDevice device = nullptr;
    WGPUQueue queue = nullptr;
};

class WebGpuTexture final : public BackendTexture {
public:
    WebGpuTexture(std::shared_ptr<WebGpuToken> token, WGPUTexture texture, int width, int height);
    ~WebGpuTexture() override;
    // Written on the queue at once, so it lands before anything the frame draws.
    bool Upload(const Color* pixels) override;
    // Not on the web yet: WebGPU reads back asynchronously, and this must return the pixels.
    bool Download(const Rectangle& region, Color* out) const override;
    WGPUTexture Handle() const { return texture_; }
    WGPUTextureView View() const { return view_; }

private:
    std::shared_ptr<WebGpuToken> token_;
    WGPUTexture texture_;
    WGPUTextureView view_;
    int width_;
    int height_;
};

// Effects are not on the web yet: the sprite renderer logs it once and draws with the
// built-in shader, as for an effect that fails anywhere else.
class WebGpuEffect final : public BackendEffect {};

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
    // Released once the frame is submitted: the frame's commands still use it until then.
    void ReleaseAfterFrame(WGPUBuffer buffer) { frameBuffers_.push_back(buffer); }
    void ReleaseAfterFrame(WGPUBindGroup group) { frameGroups_.push_back(group); }

private:
    bool ResizeBackBuffer(int width, int height);
    void ConfigureSurface(int width, int height);
    WGPURenderPipeline PresentPipeline(bool smooth);
    void ReleaseFrameObjects();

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
    // Presenting: a pipeline per filter, made on first use, and their samplers.
    WGPUBindGroupLayout presentLayout_ = nullptr;
    WGPURenderPipeline presentPipelines_[2] = {};
    WGPUSampler presentSamplers_[2] = {};
};

std::unique_ptr<SpriteRenderer> CreateWebGpuSpriteRenderer(WebGpuBackend& backend);

} // namespace coldx::detail
