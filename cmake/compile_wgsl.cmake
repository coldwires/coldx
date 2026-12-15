# Turns one shader's SPIR-V into WGSL with Tint and writes it into a C++ header, for the
# WebGPU backend. Run with cmake -P (compile_shader.cmake does, after dxc):
#
#   cmake -DTINT=... -DSPIRV=x_vert.spv -DNAME=x_vert -DOUTPUT=x_vert_wgsl.h -P compile_wgsl.cmake
#
# The header holds coldx::shaders::<NAME>_wgsl, the WGSL text. Tint keeps SDL_GPU's
# bind groups (1: vertex uniforms, 2: fragment textures, 3: fragment uniforms) and turns a
# combined texture and sampler at binding N into the texture at N and the sampler at N + 1.

foreach(var TINT SPIRV NAME OUTPUT)
    if(NOT DEFINED ${var})
        message(FATAL_ERROR "compile_wgsl.cmake: ${var} is not set")
    endif()
endforeach()

get_filename_component(work "${OUTPUT}" DIRECTORY)
set(wgsl "${SPIRV}.wgsl")
execute_process(COMMAND "${TINT}" "${SPIRV}" --format wgsl -o "${wgsl}"
                RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "${SPIRV}: Tint failed:\n${out}${err}")
endif()
file(READ "${wgsl}" text)
if(text MATCHES "\\)wgsl\"")
    message(FATAL_ERROR "${SPIRV}: the WGSL holds the raw string's terminator")
endif()

set(header "// Generated from ${NAME}'s SPIR-V by cmake/compile_wgsl.cmake (Tint). Do not edit.
#pragma once

namespace coldx::shaders {

inline constexpr char ${NAME}_wgsl[] = R\"wgsl(
${text})wgsl\";

} // namespace coldx::shaders
")

if(EXISTS "${OUTPUT}")
    file(READ "${OUTPUT}" existing)
    if(existing STREQUAL header)
        return()
    endif()
endif()
file(WRITE "${OUTPUT}" "${header}")
message(STATUS "Wrote ${OUTPUT}")
