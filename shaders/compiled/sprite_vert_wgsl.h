// Generated from sprite_vert's SPIR-V by cmake/compile_wgsl.cmake (Tint). Do not edit.
#pragma once

namespace coldx::shaders {

inline constexpr char sprite_vert_wgsl[] = R"wgsl(
struct S {
  transform : mat4x4<f32>,
}

@group(1u) @binding(0u) var<uniform> Transform : S;

var<private> v : vec4<f32>;

var<private> v_1 : vec2<f32>;

var<private> v_2 : vec4<f32>;

var<private> v_3 : vec4<f32>;

fn main_inner(v_4 : vec2<f32>, v_5 : vec2<f32>, v_6 : vec4<f32>, v_7 : vec4<f32>) {
  v = (vec4<f32>(v_4.x, v_4.y, 0.0f, 1.0f) * transpose(Transform.transform));
  v_1 = v_5;
  v_2 = v_6;
  v_3 = v_7;
}

struct tint_symbol_1 {
  @builtin(position)
  tint_symbol : vec4<f32>,
  @location(0u)
  m : vec2<f32>,
  @location(1u)
  m_1 : vec4<f32>,
  @location(2u) @interpolate(flat)
  m_2 : vec4<f32>,
}

@vertex
fn main(@location(0u) v_8 : vec2<f32>, @location(1u) v_9 : vec2<f32>, @location(2u) v_10 : vec4<f32>, @location(3u) v_11 : vec4<f32>) -> tint_symbol_1 {
  main_inner(v_8, v_9, v_10, v_11);
  return tint_symbol_1(v, v_1, v_2, v_3);
}
)wgsl";

} // namespace coldx::shaders
