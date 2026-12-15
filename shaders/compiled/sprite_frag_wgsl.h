// Generated from sprite_frag's SPIR-V by cmake/compile_wgsl.cmake (Tint). Do not edit.
#pragma once

namespace coldx::shaders {

inline constexpr char sprite_frag_wgsl[] = R"wgsl(
var<private> v : vec4<f32>;

@group(2u) @binding(1u) var cxSpriteTexture_sampler : sampler;

@group(2u) @binding(0u) var cxSpriteTexture_image : texture_2d<f32>;

fn main_inner(v_1 : vec2<f32>, v_2 : vec4<f32>, v_3 : vec4<f32>) {
  v = (textureSample(cxSpriteTexture_image, cxSpriteTexture_sampler, clamp(v_1, v_3.xy, v_3.zw)) * v_2);
}

@fragment
fn main(@location(0u) v_4 : vec2<f32>, @location(1u) v_5 : vec4<f32>, @location(2u) @interpolate(flat) v_6 : vec4<f32>) -> @location(0u) vec4<f32> {
  main_inner(v_4, v_5, v_6);
  return v;
}
)wgsl";

} // namespace coldx::shaders
