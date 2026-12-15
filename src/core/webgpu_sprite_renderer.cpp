#include <cstddef>
#include <cstring>

#include <SDL3/SDL.h>

#include <coldx/core/effect.h>
#include <coldx/core/effect_format.h>

#include "effect_access.h"
#include "sprite_frag_wgsl.h"
#include "sprite_vert_wgsl.h"
#include "webgpu_backend.h"

namespace coldx::detail {

namespace {

constexpr uint32_t InitialCapacity = 2048;
constexpr int BlendStateCount = 4;
constexpr int SamplerCount = 4;

// The same factors as SDL_GPU's (gpu_sprite_renderer.cpp). Opaque as One and Zero, which
// writes the source unchanged, the same as no blending.
WGPUBlendState BlendFor(BlendState blend) {
    WGPUBlendState b{};
    b.color.operation = b.alpha.operation = WGPUBlendOperation_Add;
    switch (blend) {
    case BlendState::AlphaBlend:
        b.color.srcFactor = b.alpha.srcFactor = WGPUBlendFactor_One;
        b.color.dstFactor = b.alpha.dstFactor = WGPUBlendFactor_OneMinusSrcAlpha;
        break;
    case BlendState::Additive:
        b.color.srcFactor = b.alpha.srcFactor = WGPUBlendFactor_SrcAlpha;
        b.color.dstFactor = b.alpha.dstFactor = WGPUBlendFactor_One;
        break;
    case BlendState::NonPremultiplied:
        b.color.srcFactor = b.alpha.srcFactor = WGPUBlendFactor_SrcAlpha;
        b.color.dstFactor = b.alpha.dstFactor = WGPUBlendFactor_OneMinusSrcAlpha;
        break;
    case BlendState::Opaque:
        b.color.srcFactor = b.alpha.srcFactor = WGPUBlendFactor_One;
        b.color.dstFactor = b.alpha.dstFactor = WGPUBlendFactor_Zero;
        break;
    }
    return b;
}

WGPUPipelineLayout MakePipelineLayout(WGPUDevice device, const WGPUBindGroupLayout* groups, std::size_t count) {
    WGPUPipelineLayoutDescriptor layout = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    layout.bindGroupLayoutCount = count;
    layout.bindGroupLayouts = groups;
    return wgpuDeviceCreatePipelineLayout(device, &layout);
}

// The browser checks WGSL and pipelines on its own time and reports a rejection through an
// error scope, later. rejected is shared, so the report can land after the effect is gone.
void WatchErrors(WGPUDevice device) { wgpuDevicePushErrorScope(device, WGPUErrorFilter_Validation); }

void ReportErrors(WGPUDevice device, const std::shared_ptr<bool>& rejected, const std::string& name) {
    WGPUPopErrorScopeCallbackInfo info = WGPU_POP_ERROR_SCOPE_CALLBACK_INFO_INIT;
    info.mode = WGPUCallbackMode_AllowSpontaneous;
    info.userdata1 = new std::shared_ptr<bool>(rejected);
    info.userdata2 = new std::string(name);
    info.callback = [](WGPUPopErrorScopeStatus status, WGPUErrorType type, WGPUStringView message, void* flag, void* label) {
        auto* rejectedFlag = static_cast<std::shared_ptr<bool>*>(flag);
        auto* effectName = static_cast<std::string*>(label);
        if (status == WGPUPopErrorScopeStatus_Success && type != WGPUErrorType_NoError) {
            **rejectedFlag = true;
            const int length = static_cast<int>(message.length == WGPU_STRLEN ? std::strlen(message.data) : message.length);
            SDL_Log("coldx.core: effect %s: WebGPU rejected it, drawn with the built-in shader: %.*s", effectName->c_str(),
                    message.data ? length : 0, message.data ? message.data : "");
        }
        delete rejectedFlag;
        delete effectName;
    };
    wgpuDevicePopErrorScope(device, info);
}

class WebGpuSpriteRenderer final : public SpriteRenderer {
public:
    explicit WebGpuSpriteRenderer(WebGpuBackend& backend) : backend_(backend) {}
    ~WebGpuSpriteRenderer() override { Release(); }
    bool Draw(const SpriteQuad* quads, std::uint32_t count, BlendState blend, SamplerState sampler, const Effect& effect,
              const Matrix& transform) override;

private:
    WGPUDevice Device() const { return token_ ? token_->device : nullptr; }
    void Release();
    bool Layouts();
    WGPURenderPipeline Pipeline(BlendState blend);
    WGPUSampler Sampler(SamplerState sampler);
    bool EnsureIndices(uint32_t quadCount);
    WGPUBuffer UniformBuffer(const void* data, uint64_t size);
    WGPUBindGroup Group(WGPUBindGroupLayout layout, const WGPUBindGroupEntry* entries, std::size_t count);

    WebGpuBackend& backend_;
    std::shared_ptr<WebGpuToken> token_;
    WGPUBindGroupLayout empty_ = nullptr;
    WGPUBindGroupLayout uniforms_ = nullptr;
    WGPUBindGroupLayout textures_ = nullptr;
    WGPUBindGroup emptyGroup_ = nullptr;
    WGPUPipelineLayout layout_ = nullptr;
    WGPUShaderModule vertex_ = nullptr;
    WGPUShaderModule fragment_ = nullptr;
    WGPURenderPipeline pipelines_[BlendStateCount] = {};
    WGPUSampler samplers_[SamplerCount] = {};
    WGPUBuffer indices_ = nullptr;
    uint32_t capacity_ = 0;
    bool failed_ = false;
};

void WebGpuSpriteRenderer::Release() {
    if (Device()) {
        for (auto* p : pipelines_)
            if (p) wgpuRenderPipelineRelease(p);
        for (auto* s : samplers_)
            if (s) wgpuSamplerRelease(s);
        if (vertex_) wgpuShaderModuleRelease(vertex_);
        if (fragment_) wgpuShaderModuleRelease(fragment_);
        if (layout_) wgpuPipelineLayoutRelease(layout_);
        if (emptyGroup_) wgpuBindGroupRelease(emptyGroup_);
        if (empty_) wgpuBindGroupLayoutRelease(empty_);
        if (uniforms_) wgpuBindGroupLayoutRelease(uniforms_);
        if (textures_) wgpuBindGroupLayoutRelease(textures_);
        if (indices_) wgpuBufferRelease(indices_);
    }
    for (auto& p : pipelines_) p = nullptr;
    for (auto& s : samplers_) s = nullptr;
    vertex_ = fragment_ = nullptr;
    layout_ = nullptr;
    emptyGroup_ = nullptr;
    empty_ = uniforms_ = textures_ = nullptr;
    indices_ = nullptr;
    capacity_ = 0;
}

bool WebGpuSpriteRenderer::Layouts() {
    if (layout_) return true;
    WGPUDevice device = Device();
    empty_ = MakeEmptyLayout(device);
    uniforms_ = MakeUniformLayout(device, WGPUShaderStage_Vertex, sizeof(Matrix::m));
    textures_ = MakeTextureLayout(device, 1);
    WGPUBindGroupDescriptor emptyGroup = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    emptyGroup.layout = empty_;
    emptyGroup_ = wgpuDeviceCreateBindGroup(device, &emptyGroup);
    const WGPUBindGroupLayout groups[3] = {empty_, uniforms_, textures_};
    layout_ = MakePipelineLayout(device, groups, 3);
    vertex_ = MakeWgslModule(device, shaders::sprite_vert_wgsl, std::strlen(shaders::sprite_vert_wgsl));
    fragment_ = MakeWgslModule(device, shaders::sprite_frag_wgsl, std::strlen(shaders::sprite_frag_wgsl));
    return layout_ && vertex_ && fragment_;
}

// Pipelines differ only in blend state, so they are made on first use of each.
WGPURenderPipeline WebGpuSpriteRenderer::Pipeline(BlendState blend) {
    const int index = static_cast<int>(blend);
    if (pipelines_[index]) return pipelines_[index];
    if (!Layouts()) return nullptr;
    pipelines_[index] = MakeSpritePipeline(Device(), layout_, vertex_, fragment_, blend);
    if (!pipelines_[index]) SDL_Log("coldx.core: SpriteBatch: could not make a WebGPU pipeline");
    return pipelines_[index];
}

WGPUSampler WebGpuSpriteRenderer::Sampler(SamplerState sampler) {
    if (sampler == SamplerState::Default) sampler = SamplerState::LinearClamp;
    const int index = static_cast<int>(sampler) - static_cast<int>(SamplerState::PointClamp);
    if (!samplers_[index]) {
        const bool point = sampler == SamplerState::PointClamp || sampler == SamplerState::PointWrap;
        const bool wrap = sampler == SamplerState::PointWrap || sampler == SamplerState::LinearWrap;
        WGPUSamplerDescriptor info = WGPU_SAMPLER_DESCRIPTOR_INIT;
        info.magFilter = info.minFilter = point ? WGPUFilterMode_Nearest : WGPUFilterMode_Linear;
        info.mipmapFilter = WGPUMipmapFilterMode_Nearest;
        info.addressModeU = info.addressModeV = info.addressModeW =
            wrap ? WGPUAddressMode_Repeat : WGPUAddressMode_ClampToEdge;
        samplers_[index] = wgpuDeviceCreateSampler(Device(), &info);
    }
    return samplers_[index];
}

// The index buffer never changes once filled, so it is only remade when more sprites come.
bool WebGpuSpriteRenderer::EnsureIndices(uint32_t quadCount) {
    if (quadCount <= capacity_) return true;
    uint32_t capacity = capacity_ ? capacity_ : InitialCapacity;
    while (capacity < quadCount) capacity *= 2;
    if (indices_) wgpuBufferRelease(indices_);
    std::vector<uint32_t> data(static_cast<size_t>(capacity) * 6);
    for (uint32_t i = 0; i < capacity; ++i) {
        const uint32_t v = i * 4;
        uint32_t* q = data.data() + static_cast<size_t>(i) * 6;
        q[0] = v; q[1] = v + 1; q[2] = v + 2;
        q[3] = v + 1; q[4] = v + 3; q[5] = v + 2;
    }
    WGPUBufferDescriptor info = WGPU_BUFFER_DESCRIPTOR_INIT;
    info.usage = WGPUBufferUsage_Index | WGPUBufferUsage_CopyDst;
    info.size = data.size() * sizeof(uint32_t);
    indices_ = wgpuDeviceCreateBuffer(Device(), &info);
    if (!indices_) {
        SDL_Log("coldx.core: SpriteBatch: could not make an index buffer for %u sprites", capacity);
        capacity_ = 0;
        return false;
    }
    wgpuQueueWriteBuffer(token_->queue, indices_, 0, data.data(), info.size);
    capacity_ = capacity;
    return true;
}

// Uniform buffers and bind groups for this draw only. The frame's commands read them when
// the frame is submitted, so they are released after that, never reused within it.
WGPUBuffer WebGpuSpriteRenderer::UniformBuffer(const void* data, uint64_t size) {
    WGPUBufferDescriptor info = WGPU_BUFFER_DESCRIPTOR_INIT;
    info.usage = WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst;
    info.size = size;
    WGPUBuffer buffer = wgpuDeviceCreateBuffer(Device(), &info);
    wgpuQueueWriteBuffer(token_->queue, buffer, 0, data, size);
    backend_.ReleaseAfterFrame(buffer);
    return buffer;
}

WGPUBindGroup WebGpuSpriteRenderer::Group(WGPUBindGroupLayout layout, const WGPUBindGroupEntry* entries, std::size_t count) {
    WGPUBindGroupDescriptor group = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    group.layout = layout;
    group.entryCount = count;
    group.entries = entries;
    WGPUBindGroup bind = wgpuDeviceCreateBindGroup(Device(), &group);
    backend_.ReleaseAfterFrame(bind);
    return bind;
}

bool WebGpuSpriteRenderer::Draw(const SpriteQuad* quads, std::uint32_t count, BlendState blend,
                                SamplerState samplerState, const Effect& effect, const Matrix& transform) {
    if (count == 0) return true;
    WGPUCommandEncoder encoder = backend_.Encoder();
    WGPUTextureView target = backend_.CurrentTarget();
    if (!encoder || !target) {
        SDL_Log("coldx.core: SpriteBatch drawn outside Draw, nothing drawn");
        return false;
    }
    // A new device (a second Run) invalidates everything made on the old one.
    if (Device() != backend_.Device()) {
        Release();
        token_ = backend_.Token();
        failed_ = false;
    }
    if (failed_) return false;

    // An effect that cannot draw is logged once by the effect, and the built-in shader draws.
    WebGpuEffect* custom = effect ? static_cast<WebGpuEffect*>(&EffectAccess::Backend(effect)) : nullptr;
    WGPURenderPipeline pipeline = custom ? custom->Pipeline(backend_, blend) : nullptr;
    if (!pipeline) {
        custom = nullptr;
        pipeline = Pipeline(blend);
    }
    WGPUSampler sampler = Sampler(samplerState);
    if (!pipeline || !sampler || !Layouts() || !EnsureIndices(count)) {
        failed_ = true;
        return false;
    }

    const uint64_t vertexBytes = static_cast<uint64_t>(count) * 4 * sizeof(SpriteVertex);
    WGPUBufferDescriptor vertexInfo = WGPU_BUFFER_DESCRIPTOR_INIT;
    vertexInfo.usage = WGPUBufferUsage_Vertex | WGPUBufferUsage_CopyDst;
    vertexInfo.size = vertexBytes;
    WGPUBuffer vertices = wgpuDeviceCreateBuffer(Device(), &vertexInfo);
    std::vector<SpriteVertex> packed(static_cast<size_t>(count) * 4);
    for (std::uint32_t i = 0; i < count; ++i) std::memcpy(&packed[static_cast<size_t>(i) * 4], quads[i].vertices, sizeof(SpriteVertex) * 4);
    wgpuQueueWriteBuffer(token_->queue, vertices, 0, packed.data(), vertexBytes);
    backend_.ReleaseAfterFrame(vertices);

    // The game's transform, then pixels of the current target to clip space.
    const float w = static_cast<float>(backend_.CurrentTargetWidth());
    const float h = static_cast<float>(backend_.CurrentTargetHeight());
    const Matrix toClip = transform * Matrix::CreateOrthographicOffCenter(0.0f, w, h, 0.0f, 0.0f, 1.0f);
    WGPUBindGroupEntry uniformEntry = WGPU_BIND_GROUP_ENTRY_INIT;
    uniformEntry.binding = 0;
    uniformEntry.buffer = UniformBuffer(toClip.m, sizeof(toClip.m));
    uniformEntry.size = sizeof(toClip.m);
    WGPUBindGroup uniforms = Group(uniforms_, &uniformEntry, 1);

    // The effect's parameters as they are now, each moved from its HLSL offset to its WGSL one.
    WGPUBindGroup parameters = nullptr;
    if (custom && custom->UniformLayout()) {
        const effect_format::Compiled& compiled = custom->Source();
        const std::vector<std::uint8_t>& hlsl = EffectAccess::Uniforms(effect);
        std::vector<std::uint8_t> wgsl(effect_format::WgslUniformSize(compiled), 0);
        for (const effect_format::Parameter& p : compiled.parameters)
            std::memcpy(wgsl.data() + p.wgslOffset, hlsl.data() + p.offset, effect_format::SizeOf(p.type));
        WGPUBindGroupEntry entry = WGPU_BIND_GROUP_ENTRY_INIT;
        entry.binding = 0;
        entry.buffer = UniformBuffer(wgsl.data(), wgsl.size());
        entry.size = wgsl.size();
        parameters = Group(custom->UniformLayout(), &entry, 1);
    }

    WGPURenderPassColorAttachment color = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    color.view = target;
    color.loadOp = WGPULoadOp_Load;
    color.storeOp = WGPUStoreOp_Store;
    WGPURenderPassDescriptor passInfo = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    passInfo.colorAttachmentCount = 1;
    passInfo.colorAttachments = &color;
    WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(encoder, &passInfo);
    wgpuRenderPassEncoderSetPipeline(pass, pipeline);
    wgpuRenderPassEncoderSetVertexBuffer(pass, 0, vertices, 0, vertexBytes);
    wgpuRenderPassEncoderSetIndexBuffer(pass, indices_, WGPUIndexFormat_Uint32, 0, static_cast<uint64_t>(capacity_) * 6 * 4);
    wgpuRenderPassEncoderSetBindGroup(pass, 0, emptyGroup_, 0, nullptr);
    wgpuRenderPassEncoderSetBindGroup(pass, 1, uniforms, 0, nullptr);
    if (parameters) wgpuRenderPassEncoderSetBindGroup(pass, 3, parameters, 0, nullptr);

    // Every slot gets the draw's sampler, as on SDL_GPU.
    const std::size_t slots = custom ? EffectAccess::TextureCount(effect) : 1;
    std::vector<WGPUBindGroupEntry> entries(slots * 2, WGPU_BIND_GROUP_ENTRY_INIT);
    std::uint32_t first = 0;
    while (first < count) {
        const BackendTexture* texture = quads[first].texture;
        std::uint32_t end = first + 1;
        while (end < count && quads[end].texture == texture) ++end;
        for (std::size_t slot = 0; slot < slots; ++slot) {
            const BackendTexture* bound = slot == 0 ? texture : EffectAccess::Texture(effect, slot, texture);
            entries[slot * 2].binding = static_cast<uint32_t>(slot * 2);
            entries[slot * 2].textureView = static_cast<const WebGpuTexture*>(bound)->View();
            entries[slot * 2 + 1].binding = static_cast<uint32_t>(slot * 2 + 1);
            entries[slot * 2 + 1].sampler = sampler;
        }
        WGPUBindGroup bind = Group(custom ? custom->TextureLayout() : textures_, entries.data(), entries.size());
        wgpuRenderPassEncoderSetBindGroup(pass, 2, bind, 0, nullptr);
        wgpuRenderPassEncoderDrawIndexed(pass, (end - first) * 6, 1, first * 6, 0, 0);
        first = end;
    }
    wgpuRenderPassEncoderEnd(pass);
    wgpuRenderPassEncoderRelease(pass);
    return true;
}

} // namespace

WGPUShaderModule MakeWgslModule(WGPUDevice device, const char* code, std::size_t length) {
    WGPUShaderSourceWGSL wgsl = WGPU_SHADER_SOURCE_WGSL_INIT;
    wgsl.code = WGPUStringView{code, length};
    WGPUShaderModuleDescriptor describe = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    describe.nextInChain = &wgsl.chain;
    return wgpuDeviceCreateShaderModule(device, &describe);
}

WGPUBindGroupLayout MakeEmptyLayout(WGPUDevice device) {
    WGPUBindGroupLayoutDescriptor none = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    return wgpuDeviceCreateBindGroupLayout(device, &none);
}

WGPUBindGroupLayout MakeUniformLayout(WGPUDevice device, WGPUShaderStage stage, std::uint64_t minSize) {
    WGPUBindGroupLayoutEntry uniform = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
    uniform.binding = 0;
    uniform.visibility = stage;
    uniform.buffer.type = WGPUBufferBindingType_Uniform;
    uniform.buffer.minBindingSize = minSize;
    WGPUBindGroupLayoutDescriptor u = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    u.entryCount = 1;
    u.entries = &uniform;
    return wgpuDeviceCreateBindGroupLayout(device, &u);
}

// The texture at slot N at binding 2N and its sampler at 2N + 1, as Tint lays them out.
WGPUBindGroupLayout MakeTextureLayout(WGPUDevice device, std::size_t slots) {
    std::vector<WGPUBindGroupLayoutEntry> entries(slots * 2, WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT);
    for (std::size_t slot = 0; slot < slots; ++slot) {
        WGPUBindGroupLayoutEntry& texture = entries[slot * 2];
        texture.binding = static_cast<uint32_t>(slot * 2);
        texture.visibility = WGPUShaderStage_Fragment;
        texture.texture.sampleType = WGPUTextureSampleType_Float;
        texture.texture.viewDimension = WGPUTextureViewDimension_2D;
        WGPUBindGroupLayoutEntry& sampler = entries[slot * 2 + 1];
        sampler.binding = static_cast<uint32_t>(slot * 2 + 1);
        sampler.visibility = WGPUShaderStage_Fragment;
        sampler.sampler.type = WGPUSamplerBindingType_Filtering;
    }
    WGPUBindGroupLayoutDescriptor t = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    t.entryCount = entries.size();
    t.entries = entries.data();
    return wgpuDeviceCreateBindGroupLayout(device, &t);
}

WGPURenderPipeline MakeSpritePipeline(WGPUDevice device, WGPUPipelineLayout layout, WGPUShaderModule vertex,
                                      WGPUShaderModule fragment, BlendState blend) {
    WGPUVertexAttribute attributes[4] = {WGPU_VERTEX_ATTRIBUTE_INIT, WGPU_VERTEX_ATTRIBUTE_INIT,
                                         WGPU_VERTEX_ATTRIBUTE_INIT, WGPU_VERTEX_ATTRIBUTE_INIT};
    attributes[0].format = WGPUVertexFormat_Float32x2;
    attributes[0].offset = offsetof(SpriteVertex, x);
    attributes[0].shaderLocation = 0;
    attributes[1].format = WGPUVertexFormat_Float32x2;
    attributes[1].offset = offsetof(SpriteVertex, u);
    attributes[1].shaderLocation = 1;
    attributes[2].format = WGPUVertexFormat_Unorm8x4;
    attributes[2].offset = offsetof(SpriteVertex, color);
    attributes[2].shaderLocation = 2;
    attributes[3].format = WGPUVertexFormat_Float32x4;
    attributes[3].offset = offsetof(SpriteVertex, bounds);
    attributes[3].shaderLocation = 3;
    WGPUVertexBufferLayout buffer = WGPU_VERTEX_BUFFER_LAYOUT_INIT;
    buffer.stepMode = WGPUVertexStepMode_Vertex;
    buffer.arrayStride = sizeof(SpriteVertex);
    buffer.attributeCount = 4;
    buffer.attributes = attributes;

    const WGPUBlendState blendState = BlendFor(blend);
    WGPUColorTargetState target = WGPU_COLOR_TARGET_STATE_INIT;
    target.format = WGPUTextureFormat_RGBA8Unorm;
    target.blend = &blendState;
    target.writeMask = WGPUColorWriteMask_All;
    WGPUFragmentState fragmentState = WGPU_FRAGMENT_STATE_INIT;
    fragmentState.module = fragment;
    fragmentState.entryPoint = WebGpuText("main");
    fragmentState.targetCount = 1;
    fragmentState.targets = &target;

    WGPURenderPipelineDescriptor info = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    info.layout = layout;
    info.vertex.module = vertex;
    info.vertex.entryPoint = WebGpuText("main");
    info.vertex.bufferCount = 1;
    info.vertex.buffers = &buffer;
    info.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    info.primitive.cullMode = WGPUCullMode_None;
    info.fragment = &fragmentState;
    return wgpuDeviceCreateRenderPipeline(device, &info);
}

// ---- WebGpuEffect

void WebGpuEffect::Release() {
    if (Device()) {
        for (auto* p : pipelines_)
            if (p) wgpuRenderPipelineRelease(p);
        if (layout_) wgpuPipelineLayoutRelease(layout_);
        for (auto* l : {empty_, vertexUniforms_, textures_, uniforms_})
            if (l) wgpuBindGroupLayoutRelease(l);
        if (vertex_) wgpuShaderModuleRelease(vertex_);
        if (fragment_) wgpuShaderModuleRelease(fragment_);
    }
    for (auto& p : pipelines_) p = nullptr;
    layout_ = nullptr;
    empty_ = vertexUniforms_ = textures_ = uniforms_ = nullptr;
    vertex_ = fragment_ = nullptr;
}

bool WebGpuEffect::Make(WebGpuBackend& backend) {
    if (fragment_ && Device() == backend.Device()) return true;
    Release();
    token_ = backend.Token();
    if (compiled_.wgsl.empty()) {
        SDL_Log("coldx.core: effect %s has no WGSL (compiled without Tint), drawn with the built-in shader", name_.c_str());
        return false;
    }
    WGPUDevice device = Device();
    WatchErrors(device);
    vertex_ = MakeWgslModule(device, shaders::sprite_vert_wgsl, std::strlen(shaders::sprite_vert_wgsl));
    fragment_ = MakeWgslModule(device, reinterpret_cast<const char*>(compiled_.wgsl.data()), compiled_.wgsl.size());
    ReportErrors(device, rejected_, name_);
    empty_ = MakeEmptyLayout(device);
    vertexUniforms_ = MakeUniformLayout(device, WGPUShaderStage_Vertex, sizeof(Matrix::m));
    textures_ = MakeTextureLayout(device, compiled_.textures.size());
    std::vector<WGPUBindGroupLayout> groups = {empty_, vertexUniforms_, textures_};
    if (!compiled_.parameters.empty()) {
        uniforms_ = MakeUniformLayout(device, WGPUShaderStage_Fragment, effect_format::WgslUniformSize(compiled_));
        groups.push_back(uniforms_);
    }
    layout_ = MakePipelineLayout(device, groups.data(), groups.size());
    if (!vertex_ || !fragment_ || !layout_) {
        SDL_Log("coldx.core: effect %s: could not make its WebGPU shader, drawn with the built-in shader", name_.c_str());
        return false;
    }
    return true;
}

WGPURenderPipeline WebGpuEffect::Pipeline(WebGpuBackend& backend, BlendState blend) {
    if (Device() != backend.Device()) {  // first use, or a second Run's device: another try
        failed_ = false;
        *rejected_ = false;
        if (!Make(backend)) failed_ = true;
    }
    if (failed_ || *rejected_) return nullptr;
    const int index = static_cast<int>(blend);
    if (!pipelines_[index]) {
        WatchErrors(Device());
        pipelines_[index] = MakeSpritePipeline(Device(), layout_, vertex_, fragment_, blend);
        ReportErrors(Device(), rejected_, name_);
        if (!pipelines_[index]) {
            SDL_Log("coldx.core: effect %s: could not make a WebGPU pipeline, drawn with the built-in shader", name_.c_str());
            failed_ = true;
        }
    }
    return pipelines_[index];
}

std::unique_ptr<SpriteRenderer> CreateWebGpuSpriteRenderer(WebGpuBackend& backend) {
    return std::make_unique<WebGpuSpriteRenderer>(backend);
}

} // namespace coldx::detail
