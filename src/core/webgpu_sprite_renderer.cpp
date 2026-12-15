#include <cstddef>
#include <cstring>

#include <SDL3/SDL.h>

#include <coldx/core/effect.h>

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

    WebGpuBackend& backend_;
    std::shared_ptr<WebGpuToken> token_;
    // Bind groups as SDL_GPU lays them out and Tint keeps them: 0 unused (vertex textures),
    // 1 the vertex uniforms, 2 the fragment texture (binding 0) and sampler (binding 1).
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
    bool toldEffects_ = false;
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
    WGPUBindGroupLayoutDescriptor none = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    empty_ = wgpuDeviceCreateBindGroupLayout(device, &none);

    WGPUBindGroupLayoutEntry uniform = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
    uniform.binding = 0;
    uniform.visibility = WGPUShaderStage_Vertex;
    uniform.buffer.type = WGPUBufferBindingType_Uniform;
    uniform.buffer.minBindingSize = sizeof(Matrix::m);
    WGPUBindGroupLayoutDescriptor u = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    u.entryCount = 1;
    u.entries = &uniform;
    uniforms_ = wgpuDeviceCreateBindGroupLayout(device, &u);

    WGPUBindGroupLayoutEntry texture[2] = {WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT, WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT};
    texture[0].binding = 0;
    texture[0].visibility = WGPUShaderStage_Fragment;
    texture[0].texture.sampleType = WGPUTextureSampleType_Float;
    texture[0].texture.viewDimension = WGPUTextureViewDimension_2D;
    texture[1].binding = 1;
    texture[1].visibility = WGPUShaderStage_Fragment;
    texture[1].sampler.type = WGPUSamplerBindingType_Filtering;
    WGPUBindGroupLayoutDescriptor t = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    t.entryCount = 2;
    t.entries = texture;
    textures_ = wgpuDeviceCreateBindGroupLayout(device, &t);

    WGPUBindGroupDescriptor emptyGroup = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    emptyGroup.layout = empty_;
    emptyGroup_ = wgpuDeviceCreateBindGroup(device, &emptyGroup);

    const WGPUBindGroupLayout groups[3] = {empty_, uniforms_, textures_};
    WGPUPipelineLayoutDescriptor layout = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    layout.bindGroupLayoutCount = 3;
    layout.bindGroupLayouts = groups;
    layout_ = wgpuDeviceCreatePipelineLayout(device, &layout);

    auto module = [&](const char* code) {
        WGPUShaderSourceWGSL wgsl = WGPU_SHADER_SOURCE_WGSL_INIT;
        wgsl.code = WebGpuText(code);
        WGPUShaderModuleDescriptor describe = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
        describe.nextInChain = &wgsl.chain;
        return wgpuDeviceCreateShaderModule(device, &describe);
    };
    vertex_ = module(shaders::sprite_vert_wgsl);
    fragment_ = module(shaders::sprite_frag_wgsl);
    return layout_ && vertex_ && fragment_;
}

// Pipelines differ only in blend state, so they are made on first use of each.
WGPURenderPipeline WebGpuSpriteRenderer::Pipeline(BlendState blend) {
    const int index = static_cast<int>(blend);
    if (pipelines_[index]) return pipelines_[index];
    if (!Layouts()) return nullptr;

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
    WGPUFragmentState fragment = WGPU_FRAGMENT_STATE_INIT;
    fragment.module = fragment_;
    fragment.entryPoint = WebGpuText("main");
    fragment.targetCount = 1;
    fragment.targets = &target;

    WGPURenderPipelineDescriptor info = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    info.layout = layout_;
    info.vertex.module = vertex_;
    info.vertex.entryPoint = WebGpuText("main");
    info.vertex.bufferCount = 1;
    info.vertex.buffers = &buffer;
    info.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    info.primitive.cullMode = WGPUCullMode_None;
    info.fragment = &fragment;
    pipelines_[index] = wgpuDeviceCreateRenderPipeline(Device(), &info);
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
    if (effect && !toldEffects_) {
        SDL_Log("coldx.core: effects are not on the web yet: the built-in shader draws instead");
        toldEffects_ = true;
    }

    WGPURenderPipeline pipeline = Pipeline(blend);
    WGPUSampler sampler = Sampler(samplerState);
    if (!pipeline || !sampler || !EnsureIndices(count)) {
        failed_ = true;
        return false;
    }
    WGPUDevice device = Device();

    // This draw's own vertex and uniform buffers: the frame's commands read them when the
    // frame is submitted, so they are not reused within it.
    const uint64_t vertexBytes = static_cast<uint64_t>(count) * 4 * sizeof(SpriteVertex);
    WGPUBufferDescriptor vertexInfo = WGPU_BUFFER_DESCRIPTOR_INIT;
    vertexInfo.usage = WGPUBufferUsage_Vertex | WGPUBufferUsage_CopyDst;
    vertexInfo.size = vertexBytes;
    WGPUBuffer vertices = wgpuDeviceCreateBuffer(device, &vertexInfo);
    std::vector<SpriteVertex> packed(static_cast<size_t>(count) * 4);
    for (std::uint32_t i = 0; i < count; ++i) std::memcpy(&packed[static_cast<size_t>(i) * 4], quads[i].vertices, sizeof(SpriteVertex) * 4);
    wgpuQueueWriteBuffer(token_->queue, vertices, 0, packed.data(), vertexBytes);
    backend_.ReleaseAfterFrame(vertices);

    // The game's transform, then pixels of the current target to clip space.
    const float w = static_cast<float>(backend_.CurrentTargetWidth());
    const float h = static_cast<float>(backend_.CurrentTargetHeight());
    const Matrix toClip = transform * Matrix::CreateOrthographicOffCenter(0.0f, w, h, 0.0f, 0.0f, 1.0f);
    WGPUBufferDescriptor uniformInfo = WGPU_BUFFER_DESCRIPTOR_INIT;
    uniformInfo.usage = WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst;
    uniformInfo.size = sizeof(toClip.m);
    WGPUBuffer uniform = wgpuDeviceCreateBuffer(device, &uniformInfo);
    wgpuQueueWriteBuffer(token_->queue, uniform, 0, toClip.m, sizeof(toClip.m));
    backend_.ReleaseAfterFrame(uniform);
    WGPUBindGroupEntry uniformEntry = WGPU_BIND_GROUP_ENTRY_INIT;
    uniformEntry.binding = 0;
    uniformEntry.buffer = uniform;
    uniformEntry.size = sizeof(toClip.m);
    WGPUBindGroupDescriptor uniformGroup = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    uniformGroup.layout = uniforms_;
    uniformGroup.entryCount = 1;
    uniformGroup.entries = &uniformEntry;
    WGPUBindGroup uniforms = wgpuDeviceCreateBindGroup(device, &uniformGroup);
    backend_.ReleaseAfterFrame(uniforms);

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

    std::uint32_t first = 0;
    while (first < count) {
        const BackendTexture* texture = quads[first].texture;
        std::uint32_t end = first + 1;
        while (end < count && quads[end].texture == texture) ++end;
        WGPUBindGroupEntry entries[2] = {WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT};
        entries[0].binding = 0;
        entries[0].textureView = static_cast<const WebGpuTexture*>(texture)->View();
        entries[1].binding = 1;
        entries[1].sampler = sampler;
        WGPUBindGroupDescriptor group = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        group.layout = textures_;
        group.entryCount = 2;
        group.entries = entries;
        WGPUBindGroup bind = wgpuDeviceCreateBindGroup(device, &group);
        backend_.ReleaseAfterFrame(bind);
        wgpuRenderPassEncoderSetBindGroup(pass, 2, bind, 0, nullptr);
        wgpuRenderPassEncoderDrawIndexed(pass, (end - first) * 6, 1, first * 6, 0, 0);
        first = end;
    }
    wgpuRenderPassEncoderEnd(pass);
    wgpuRenderPassEncoderRelease(pass);
    return true;
}

} // namespace

std::unique_ptr<SpriteRenderer> CreateWebGpuSpriteRenderer(WebGpuBackend& backend) {
    return std::make_unique<WebGpuSpriteRenderer>(backend);
}

} // namespace coldx::detail
