#include "webgpu_backend.h"

#include <emscripten/emscripten.h>
#include <SDL3/SDL.h>

namespace coldx::detail {

namespace {

constexpr WGPUTextureFormat TextureFormat = WGPUTextureFormat_RGBA8Unorm;

// The page's device (cmake/web_shell.html) and the canvas format the browser prefers.
EM_JS(int, coldx_webgpu_device_ready, (), { return Module.preinitializedWebGPUDevice ? 1 : 0; });
EM_JS(int, coldx_canvas_prefers_rgba, (), { return navigator.gpu.getPreferredCanvasFormat() === 'rgba8unorm' ? 1 : 0; });

// Draws the back buffer onto the canvas: one triangle over the viewport, which is the
// presented rectangle. Internal to this backend, as SDL_GPU's blit shader is to SDL.
const char* const PresentWgsl = R"(
@group(0) @binding(0) var image : texture_2d<f32>;
@group(0) @binding(1) var samp : sampler;
struct VO { @builtin(position) pos : vec4f, @location(0) uv : vec2f };
@vertex fn vs(@builtin(vertex_index) i : u32) -> VO {
    let uv = vec2f(f32((i << 1u) & 2u), f32(i & 2u));
    var o : VO;
    o.pos = vec4f(uv * vec2f(2.0, -2.0) + vec2f(-1.0, 1.0), 0.0, 1.0);
    o.uv = uv;
    return o;
}
@fragment fn fs(v : VO) -> @location(0) vec4f { return textureSample(image, samp, v.uv); }
)";

} // namespace

bool WebGpuDeviceReady() {
    return coldx_webgpu_device_ready() != 0;
}

std::unique_ptr<RenderBackend> CreateWebGpuBackend() {
    return std::make_unique<WebGpuBackend>();
}

// ---- Textures

// Counts every WebGPU texture and effect made, for their serial numbers.
std::uint64_t NextWebGpuSerial() {
    static std::uint64_t next = 0;
    return ++next;
}

WebGpuTexture::WebGpuTexture(std::shared_ptr<WebGpuToken> token, WGPUTexture texture, int width, int height)
    : token_(std::move(token)), serial_(NextWebGpuSerial()), texture_(texture), view_(wgpuTextureCreateView(texture, nullptr)), width_(width),
      height_(height) {}

WebGpuTexture::~WebGpuTexture() {
    if (token_ && token_->device) {
        if (view_) wgpuTextureViewRelease(view_);
        if (texture_) wgpuTextureRelease(texture_);
    }
}

bool WebGpuTexture::Upload(const Color* pixels) {
    if (!token_ || !token_->device) return false;
    WGPUTexelCopyTextureInfo destination = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    destination.texture = texture_;
    WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
    layout.bytesPerRow = static_cast<uint32_t>(width_) * 4;
    layout.rowsPerImage = static_cast<uint32_t>(height_);
    const WGPUExtent3D size{static_cast<uint32_t>(width_), static_cast<uint32_t>(height_), 1};
    wgpuQueueWriteTexture(token_->queue, &destination, pixels, static_cast<size_t>(width_) * height_ * 4, &layout, &size);
    return true;
}

bool WebGpuTexture::Download(const Rectangle& region, Color* out) const {
    if (!token_ || !token_->device) return false;
    return WebGpuReadTexture(*token_, texture_, region, out);
}

bool WebGpuReadTexture(const WebGpuToken& token, WGPUTexture texture, const Rectangle& region, Color* out) {
    if (region.width <= 0 || region.height <= 0) return true;
    // A buffer row is a whole multiple of 256 bytes, as WebGPU requires for copies.
    const uint32_t rowBytes = static_cast<uint32_t>(region.width) * 4;
    const uint32_t stride = (rowBytes + 255) / 256 * 256;
    const uint64_t size = static_cast<uint64_t>(stride) * static_cast<uint32_t>(region.height);
    WGPUBufferDescriptor info = WGPU_BUFFER_DESCRIPTOR_INIT;
    info.usage = WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst;
    info.size = size;
    WGPUBuffer buffer = wgpuDeviceCreateBuffer(token.device, &info);
    if (!buffer) {
        SDL_Log("coldx.core: could not make a %u byte buffer to read pixels into", static_cast<unsigned>(size));
        return false;
    }

    // Its own submission, ahead of the frame being recorded: so it sees what earlier frames
    // drew, as on SDL_GPU.
    WGPUCommandEncoder encoder = wgpuDeviceCreateCommandEncoder(token.device, nullptr);
    WGPUTexelCopyTextureInfo source = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    source.texture = texture;
    source.origin = {static_cast<uint32_t>(region.x), static_cast<uint32_t>(region.y), 0};
    WGPUTexelCopyBufferInfo destination = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
    destination.buffer = buffer;
    destination.layout.bytesPerRow = stride;
    destination.layout.rowsPerImage = static_cast<uint32_t>(region.height);
    const WGPUExtent3D extent{static_cast<uint32_t>(region.width), static_cast<uint32_t>(region.height), 1};
    wgpuCommandEncoderCopyTextureToBuffer(encoder, &source, &destination, &extent);
    WGPUCommandBuffer commands = wgpuCommandEncoderFinish(encoder, nullptr);
    wgpuQueueSubmit(token.queue, 1, &commands);
    wgpuCommandBufferRelease(commands);
    wgpuCommandEncoderRelease(encoder);

    WGPUMapAsyncStatus status = WGPUMapAsyncStatus_Error;
    WGPUBufferMapCallbackInfo mapped = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
    mapped.mode = WGPUCallbackMode_WaitAnyOnly;
    mapped.userdata1 = &status;
    mapped.callback = [](WGPUMapAsyncStatus s, WGPUStringView, void* result, void*) {
        *static_cast<WGPUMapAsyncStatus*>(result) = s;
    };
    WGPUFutureWaitInfo wait = WGPU_FUTURE_WAIT_INFO_INIT;
    wait.future = wgpuBufferMapAsync(buffer, WGPUMapMode_Read, 0, size, mapped);
    const WGPUWaitStatus waited = wgpuInstanceWaitAny(token.instance, 1, &wait, UINT64_MAX);
    bool ok = waited == WGPUWaitStatus_Success && status == WGPUMapAsyncStatus_Success;
    if (ok) {
        const auto* bytes = static_cast<const uint8_t*>(wgpuBufferGetConstMappedRange(buffer, 0, size));
        ok = bytes != nullptr;
        for (int y = 0; ok && y < region.height; ++y)
            std::memcpy(out + static_cast<size_t>(y) * region.width, bytes + static_cast<size_t>(y) * stride, rowBytes);
        wgpuBufferUnmap(buffer);
    }
    if (!ok) SDL_Log("coldx.core: reading pixels back failed (wait %d, map %d)", static_cast<int>(waited), static_cast<int>(status));
    wgpuBufferRelease(buffer);
    return ok;
}

std::unique_ptr<BackendTexture> WebGpuBackend::CreateTexture(int width, int height, bool renderTarget) {
    WGPUTextureDescriptor info = WGPU_TEXTURE_DESCRIPTOR_INIT;
    info.size = {static_cast<uint32_t>(width), static_cast<uint32_t>(height), 1};
    info.format = TextureFormat;
    info.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst | WGPUTextureUsage_CopySrc |
                 (renderTarget ? WGPUTextureUsage_RenderAttachment : WGPUTextureUsage_None);
    WGPUTexture texture = wgpuDeviceCreateTexture(Device(), &info);
    if (!texture) {
        SDL_Log("coldx.core: could not create a %dx%d texture", width, height);
        return nullptr;
    }
    auto result = std::make_unique<WebGpuTexture>(token_, texture, width, height);
    if (!renderTarget) return result;

    // Texture memory starts as zeros on WebGPU, but cleared here as on SDL_GPU so the two
    // backends do the same thing.
    WGPUCommandEncoder encoder = wgpuDeviceCreateCommandEncoder(Device(), nullptr);
    WGPURenderPassColorAttachment color = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    color.view = result->View();
    color.loadOp = WGPULoadOp_Clear;
    color.storeOp = WGPUStoreOp_Store;
    color.clearValue = {0.0, 0.0, 0.0, 0.0};
    WGPURenderPassDescriptor pass = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    pass.colorAttachmentCount = 1;
    pass.colorAttachments = &color;
    WGPURenderPassEncoder p = wgpuCommandEncoderBeginRenderPass(encoder, &pass);
    wgpuRenderPassEncoderEnd(p);
    wgpuRenderPassEncoderRelease(p);
    WGPUCommandBuffer commands = wgpuCommandEncoderFinish(encoder, nullptr);
    wgpuQueueSubmit(token_->queue, 1, &commands);
    wgpuCommandBufferRelease(commands);
    wgpuCommandEncoderRelease(encoder);
    return result;
}

// Its shader is made on first draw, as on SDL_GPU after a second Run: the WGSL is checked by
// the browser then, and a rejection reported later still, so nothing here can fail.
std::unique_ptr<BackendEffect> WebGpuBackend::CreateEffect(const effect_format::Compiled& compiled, const std::string& name) {
    return std::make_unique<WebGpuEffect>(compiled, name);
}

std::unique_ptr<SpriteRenderer> WebGpuBackend::CreateSpriteRenderer() {
    return CreateWebGpuSpriteRenderer(*this);
}

// ---- The device

bool WebGpuBackend::ResizeBackBuffer(int width, int height) {
    if (backBuffer_ && width_ == width && height_ == height) return true;
    ReleasePresentGroups();
    if (backBufferView_) wgpuTextureViewRelease(backBufferView_);
    if (backBuffer_) wgpuTextureRelease(backBuffer_);
    backBuffer_ = nullptr;
    backBufferView_ = nullptr;
    WGPUTextureDescriptor info = WGPU_TEXTURE_DESCRIPTOR_INIT;
    info.size = {static_cast<uint32_t>(width), static_cast<uint32_t>(height), 1};
    info.format = TextureFormat;
    info.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopySrc;
    backBuffer_ = wgpuDeviceCreateTexture(Device(), &info);
    if (!backBuffer_) {
        SDL_Log("coldx.core: could not create a %dx%d back buffer", width, height);
        width_ = height_ = 0;
        return false;
    }
    backBufferView_ = wgpuTextureCreateView(backBuffer_, nullptr);
    width_ = width;
    height_ = height;
    return true;
}

void WebGpuBackend::ConfigureSurface(int width, int height) {
    if (surfaceWidth_ == width && surfaceHeight_ == height) return;
    WGPUSurfaceConfiguration config = WGPU_SURFACE_CONFIGURATION_INIT;
    config.device = Device();
    config.format = surfaceFormat_;
    config.usage = WGPUTextureUsage_RenderAttachment;
    config.width = static_cast<uint32_t>(width);
    config.height = static_cast<uint32_t>(height);
    config.alphaMode = WGPUCompositeAlphaMode_Opaque;
    config.presentMode = WGPUPresentMode_Fifo;
    wgpuSurfaceConfigure(surface_, &config);
    surfaceWidth_ = width;
    surfaceHeight_ = height;
}

bool WebGpuBackend::Open(SDL_Window* window, bool, int width, int height) {
    if (!token_) {
        if (!WebGpuDeviceReady()) {
            SDL_Log("coldx.core: the page has no WebGPU device");
            return false;
        }
        token_ = std::make_shared<WebGpuToken>();
        token_->device = emscripten_webgpu_get_device();
        token_->queue = wgpuDeviceGetQueue(token_->device);
        // Waiting on a future (a read back) needs TimedWaitAny.
        const WGPUInstanceFeatureName waitAny = WGPUInstanceFeatureName_TimedWaitAny;
        WGPUInstanceDescriptor instance = WGPU_INSTANCE_DESCRIPTOR_INIT;
        instance.requiredFeatureCount = 1;
        instance.requiredFeatures = &waitAny;
        instance_ = wgpuCreateInstance(&instance);
        token_->instance = instance_;
        SDL_Log("coldx.core: GPU driver webgpu");
    }

    if (!window) {
        if (presentation_.Active()) {
            width = presentation_.width;
            height = presentation_.height;
        }
        return ResizeBackBuffer(width, height);
    }

    // The canvas SDL made the window on: SDL's own selector, #canvas unless a hint says
    // otherwise.
    const char* selector = SDL_GetHint(SDL_HINT_EMSCRIPTEN_CANVAS_SELECTOR);
    WGPUEmscriptenSurfaceSourceCanvasHTMLSelector source = WGPU_EMSCRIPTEN_SURFACE_SOURCE_CANVAS_HTML_SELECTOR_INIT;
    source.selector = WebGpuText(selector ? selector : "#canvas");
    WGPUSurfaceDescriptor describe = WGPU_SURFACE_DESCRIPTOR_INIT;
    describe.nextInChain = &source.chain;
    surface_ = wgpuInstanceCreateSurface(instance_, &describe);
    if (!surface_) {
        SDL_Log("coldx.core: could not make a WebGPU surface on the canvas");
        return false;
    }
    surfaceFormat_ = coldx_canvas_prefers_rgba() ? WGPUTextureFormat_RGBA8Unorm : WGPUTextureFormat_BGRA8Unorm;
    surfaceWidth_ = surfaceHeight_ = 0;
    window_ = window;

    int pixelWidth = 0;
    int pixelHeight = 0;
    SDL_GetWindowSizeInPixels(window, &pixelWidth, &pixelHeight);
    if (presentation_.Active()) {
        pixelWidth = presentation_.width;
        pixelHeight = presentation_.height;
    }
    return ResizeBackBuffer(pixelWidth, pixelHeight);
}

void WebGpuBackend::ResizeHeadless(int width, int height) {
    if (token_ && !window_ && width > 0 && height > 0 && !presentation_.Active()) ResizeBackBuffer(width, height);
}

void WebGpuBackend::SetPresentation(const Presentation& presentation) {
    presentation_ = presentation;
    if (token_ && !window_ && presentation.Active()) ResizeBackBuffer(presentation.width, presentation.height);
}

void WebGpuBackend::ReleaseWindow() {
    if (surface_) {
        wgpuSurfaceUnconfigure(surface_);
        wgpuSurfaceRelease(surface_);
    }
    surface_ = nullptr;
    surfaceWidth_ = surfaceHeight_ = 0;
    window_ = nullptr;
}

void WebGpuBackend::ReleaseFrameObjects() {
    for (WGPUBuffer b : frameBuffers_) wgpuBufferRelease(b);
    for (WGPUBindGroup g : frameGroups_) wgpuBindGroupRelease(g);
    frameBuffers_.clear();
    frameGroups_.clear();
}

void WebGpuBackend::ReleasePresentGroups() {
    for (auto& g : presentGroups_) {
        if (g && Device()) wgpuBindGroupRelease(g);
        g = nullptr;
    }
}

void WebGpuBackend::Close() {
    if (!token_) return;
    ReleaseWindow();
    ReleaseFrameObjects();
    ReleasePresentGroups();
    for (auto& p : presentPipelines_) {
        if (p) wgpuRenderPipelineRelease(p);
        p = nullptr;
    }
    for (auto& s : presentSamplers_) {
        if (s) wgpuSamplerRelease(s);
        s = nullptr;
    }
    if (presentLayout_) wgpuBindGroupLayoutRelease(presentLayout_);
    presentLayout_ = nullptr;
    if (backBufferView_) wgpuTextureViewRelease(backBufferView_);
    if (backBuffer_) wgpuTextureRelease(backBuffer_);
    backBuffer_ = nullptr;
    backBufferView_ = nullptr;
    if (token_->queue) wgpuQueueRelease(token_->queue);
    if (token_->device) wgpuDeviceRelease(token_->device);
    token_->device = nullptr;
    token_->queue = nullptr;
    token_->instance = nullptr;
    token_.reset();
    if (instance_) wgpuInstanceRelease(instance_);
    instance_ = nullptr;
    width_ = height_ = targetWidth_ = targetHeight_ = 0;
    presentation_ = {};
    presented_ = {};
    inFrame_ = false;
    encoder_ = nullptr;
    target_ = nullptr;
}

bool WebGpuBackend::BeginFrame() {
    if (window_) {
        int w = 0;
        int h = 0;
        SDL_GetWindowSizeInPixels(window_, &w, &h);
        if (w <= 0 || h <= 0) return false;
        ConfigureSurface(w, h);
        WGPUSurfaceTexture current = WGPU_SURFACE_TEXTURE_INIT;
        wgpuSurfaceGetCurrentTexture(surface_, &current);
        if (current.status != WGPUSurfaceGetCurrentTextureStatus_SuccessOptimal &&
            current.status != WGPUSurfaceGetCurrentTextureStatus_SuccessSuboptimal) {
            surfaceWidth_ = surfaceHeight_ = 0;  // configure again next frame
            return false;
        }
        frameTexture_ = current.texture;
        const Presentation& p = presentation_;
        if (p.Active()) {
            if (!ResizeBackBuffer(p.width, p.height)) return false;
            presented_ = FitRectangle(w, h, p.width, p.height, p.mode);
        } else {
            if (!ResizeBackBuffer(w, h)) return false;
            presented_ = Rectangle(0, 0, w, h);
        }
    }
    encoder_ = wgpuDeviceCreateCommandEncoder(Device(), nullptr);
    inFrame_ = true;
    ++frameNumber_;
    target_ = backBufferView_;
    targetWidth_ = width_;
    targetHeight_ = height_;
    return true;
}

WGPURenderPipeline WebGpuBackend::PresentPipeline(bool smooth) {
    WGPURenderPipeline& pipeline = presentPipelines_[smooth ? 1 : 0];
    if (pipeline) return pipeline;
    WGPUDevice device = Device();

    if (!presentLayout_) {
        WGPUBindGroupLayoutEntry entries[2] = {WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT, WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT};
        entries[0].binding = 0;
        entries[0].visibility = WGPUShaderStage_Fragment;
        entries[0].texture.sampleType = WGPUTextureSampleType_Float;
        entries[0].texture.viewDimension = WGPUTextureViewDimension_2D;
        entries[1].binding = 1;
        entries[1].visibility = WGPUShaderStage_Fragment;
        entries[1].sampler.type = WGPUSamplerBindingType_Filtering;
        WGPUBindGroupLayoutDescriptor layout = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
        layout.entryCount = 2;
        layout.entries = entries;
        presentLayout_ = wgpuDeviceCreateBindGroupLayout(device, &layout);
    }
    WGPUSamplerDescriptor sampler = WGPU_SAMPLER_DESCRIPTOR_INIT;
    sampler.magFilter = sampler.minFilter = smooth ? WGPUFilterMode_Linear : WGPUFilterMode_Nearest;
    presentSamplers_[smooth ? 1 : 0] = wgpuDeviceCreateSampler(device, &sampler);

    WGPUShaderSourceWGSL wgsl = WGPU_SHADER_SOURCE_WGSL_INIT;
    wgsl.code = WebGpuText(PresentWgsl);
    WGPUShaderModuleDescriptor module = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    module.nextInChain = &wgsl.chain;
    WGPUShaderModule shader = wgpuDeviceCreateShaderModule(device, &module);

    WGPUPipelineLayoutDescriptor layout = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    layout.bindGroupLayoutCount = 1;
    layout.bindGroupLayouts = &presentLayout_;
    WGPUPipelineLayout pipelineLayout = wgpuDeviceCreatePipelineLayout(device, &layout);

    WGPUColorTargetState target = WGPU_COLOR_TARGET_STATE_INIT;
    target.format = surfaceFormat_;
    target.writeMask = WGPUColorWriteMask_All;
    WGPUFragmentState fragment = WGPU_FRAGMENT_STATE_INIT;
    fragment.module = shader;
    fragment.entryPoint = WebGpuText("fs");
    fragment.targetCount = 1;
    fragment.targets = &target;
    WGPURenderPipelineDescriptor info = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    info.layout = pipelineLayout;
    info.vertex.module = shader;
    info.vertex.entryPoint = WebGpuText("vs");
    info.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    info.fragment = &fragment;
    pipeline = wgpuDeviceCreateRenderPipeline(device, &info);
    wgpuPipelineLayoutRelease(pipelineLayout);
    wgpuShaderModuleRelease(shader);
    if (!pipeline) SDL_Log("coldx.core: could not make the WebGPU present pipeline");
    return pipeline;
}

void WebGpuBackend::EndFrame() {
    if (inFrame_ && frameTexture_) {
        const Presentation& p = presentation_;
        const bool smooth = p.Active() && p.smooth;
        WGPUTextureView canvas = wgpuTextureCreateView(frameTexture_, nullptr);
        WGPURenderPassColorAttachment color = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
        color.view = canvas;
        color.loadOp = WGPULoadOp_Clear;
        color.storeOp = WGPUStoreOp_Store;
        // The bars around a scaled image take the letterbox colour. A 1:1 image covers all.
        color.clearValue = {p.letterbox.r / 255.0, p.letterbox.g / 255.0, p.letterbox.b / 255.0, 1.0};
        WGPURenderPassDescriptor pass = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
        pass.colorAttachmentCount = 1;
        pass.colorAttachments = &color;
        WGPURenderPassEncoder encoder = wgpuCommandEncoderBeginRenderPass(encoder_, &pass);
        if (WGPURenderPipeline pipeline = PresentPipeline(smooth)) {
            WGPUBindGroup& bind = presentGroups_[smooth ? 1 : 0];
            if (!bind) {
                WGPUBindGroupEntry entries[2] = {WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT};
                entries[0].binding = 0;
                entries[0].textureView = backBufferView_;
                entries[1].binding = 1;
                entries[1].sampler = presentSamplers_[smooth ? 1 : 0];
                WGPUBindGroupDescriptor group = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
                group.layout = presentLayout_;
                group.entryCount = 2;
                group.entries = entries;
                bind = wgpuDeviceCreateBindGroup(Device(), &group);
            }
            wgpuRenderPassEncoderSetPipeline(encoder, pipeline);
            wgpuRenderPassEncoderSetBindGroup(encoder, 0, bind, 0, nullptr);
            wgpuRenderPassEncoderSetViewport(encoder, static_cast<float>(presented_.x), static_cast<float>(presented_.y),
                                             static_cast<float>(presented_.width), static_cast<float>(presented_.height),
                                             0.0f, 1.0f);
            wgpuRenderPassEncoderDraw(encoder, 3, 1, 0, 0);
        }
        wgpuRenderPassEncoderEnd(encoder);
        wgpuRenderPassEncoderRelease(encoder);
        wgpuTextureViewRelease(canvas);
    }
    if (encoder_) {
        WGPUCommandBuffer commands = wgpuCommandEncoderFinish(encoder_, nullptr);
        wgpuQueueSubmit(token_->queue, 1, &commands);
        wgpuCommandBufferRelease(commands);
        wgpuCommandEncoderRelease(encoder_);
    }
    // The canvas shows the frame once control returns to the browser: there is no present
    // call on the web.
    if (frameTexture_) wgpuTextureRelease(frameTexture_);
    ReleaseFrameObjects();
    encoder_ = nullptr;
    frameTexture_ = nullptr;
    inFrame_ = false;
    target_ = nullptr;
    targetWidth_ = targetHeight_ = 0;
}

void WebGpuBackend::Clear(Color color) {
    WGPURenderPassColorAttachment attachment = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    attachment.view = target_;
    attachment.loadOp = WGPULoadOp_Clear;
    attachment.storeOp = WGPUStoreOp_Store;
    attachment.clearValue = {color.r / 255.0, color.g / 255.0, color.b / 255.0, color.a / 255.0};
    WGPURenderPassDescriptor pass = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    pass.colorAttachmentCount = 1;
    pass.colorAttachments = &attachment;
    WGPURenderPassEncoder encoder = wgpuCommandEncoderBeginRenderPass(encoder_, &pass);
    wgpuRenderPassEncoderEnd(encoder);
    wgpuRenderPassEncoderRelease(encoder);
}

void WebGpuBackend::SetTarget(const BackendTexture* target, int width, int height) {
    if (target) {
        target_ = static_cast<const WebGpuTexture*>(target)->View();
        targetWidth_ = width;
        targetHeight_ = height;
    } else {
        target_ = backBufferView_;
        targetWidth_ = width_;
        targetHeight_ = height_;
    }
}

bool WebGpuBackend::ReadBackBuffer(Color* pixels) const {
    if (!token_ || !backBuffer_) return false;
    return WebGpuReadTexture(*token_, backBuffer_, Rectangle(0, 0, width_, height_), pixels);
}

} // namespace coldx::detail
