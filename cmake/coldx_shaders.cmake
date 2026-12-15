# Shader compilation needs dxc and spirv-cross, both in the Vulkan SDK. Only regenerating
# shaders needs them. The compiled headers are committed, so a normal build does not.

find_program(COLDX_DXC dxc HINTS "$ENV{VULKAN_SDK}/Bin" "$ENV{VULKAN_SDK}/bin")
find_program(COLDX_SPIRV_CROSS spirv-cross HINTS "$ENV{VULKAN_SDK}/Bin" "$ENV{VULKAN_SDK}/bin")
# Tint (Dawn's SPIR-V to WGSL compiler) makes the WGSL headers the WebGPU backend uses. It is
# not in the Vulkan SDK: build it from Dawn, and set TINT_DIR to its folder or put it on PATH.
find_program(COLDX_TINT tint HINTS "$ENV{TINT_DIR}")
if(COLDX_DXC AND NOT COLDX_TINT)
    message(WARNING "Tint not found: regenerating shaders will leave their WGSL headers as they are")
endif()

# Adds a target that compiles each .vert.hlsl / .frag.hlsl in SOURCES into a header in
# OUTPUT_DIR, named after the shader (sprite.vert.hlsl -> sprite_vert.h). The target is not
# part of the default build. Build it by name after editing a shader.
function(coldx_compile_shaders target)
    cmake_parse_arguments(ARG "" "OUTPUT_DIR" "SOURCES;INCLUDE_DIRS" ${ARGN})
    if(NOT COLDX_DXC OR NOT COLDX_SPIRV_CROSS)
        add_custom_target(${target}
            COMMAND ${CMAKE_COMMAND} -E echo "${target}: dxc and spirv-cross not found. Install the Vulkan SDK and reconfigure."
            COMMAND ${CMAKE_COMMAND} -E false)
        return()
    endif()

    set(include_dir "${COLDX_SHADER_INCLUDE_DIR}")
    set(outputs)
    foreach(source IN LISTS ARG_SOURCES)
        get_filename_component(source "${source}" ABSOLUTE)
        get_filename_component(file_name "${source}" NAME)
        string(REGEX REPLACE "\\.(vert|frag)\\.hlsl$" "_\\1.h" header_name "${file_name}")
        string(MAKE_C_IDENTIFIER "${header_name}" header_name)
        string(REGEX REPLACE "_h$" ".h" header_name "${header_name}")
        set(output "${ARG_OUTPUT_DIR}/${header_name}")
        add_custom_command(
            OUTPUT "${output}"
            COMMAND ${CMAKE_COMMAND}
                "-DDXC=${COLDX_DXC}"
                "-DSPIRV_CROSS=${COLDX_SPIRV_CROSS}"
                "-DTINT=$<$<BOOL:${COLDX_TINT}>:${COLDX_TINT}>"
                "-DSOURCE=${source}"
                "-DOUTPUT=${output}"
                "-DINCLUDE_DIR=${include_dir}"
                "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/${target}"
                -P "${COLDX_SHADER_SCRIPT}"
            DEPENDS "${source}" "${include_dir}/coldx.hlsli" "${COLDX_SHADER_SCRIPT}"
            COMMENT "Compiling ${file_name}"
            VERBATIM)
        list(APPEND outputs "${output}")
    endforeach()
    add_custom_target(${target} DEPENDS ${outputs})
endfunction()

# Adds a target that compiles each effect in SOURCES (HLSL against coldx.hlsli, see
# coldx/core/effect.h) into a header in OUTPUT_DIR for Effect::FromMemory: glow.hlsl ->
# glow.h, holding effects::glow. Like coldx_compile_shaders it is not part of the default
# build, so the headers are committed and nobody else needs the Vulkan SDK. The same compiler
# as coldxc's [effect], so both give the same bytes. With Tint found, each also carries WGSL for
# the WebGPU backend.
function(coldx_compile_effects target)
    cmake_parse_arguments(ARG "" "OUTPUT_DIR;TOOL" "SOURCES" ${ARGN})
    if(NOT ARG_TOOL)
        set(ARG_TOOL coldxc)
    endif()
    if(NOT COLDX_DXC OR NOT COLDX_SPIRV_CROSS)
        add_custom_target(${target}
            COMMAND ${CMAKE_COMMAND} -E echo "${target}: dxc and spirv-cross not found. Install the Vulkan SDK and reconfigure."
            COMMAND ${CMAKE_COMMAND} -E false)
        return()
    endif()
    coldx_tool_command(${ARG_TOOL} tool_command tool_depends)  # cmake/coldx_content.cmake
    set(outputs)
    foreach(source IN LISTS ARG_SOURCES)
        get_filename_component(source "${source}" ABSOLUTE)
        get_filename_component(file_name "${source}" NAME)
        string(REGEX REPLACE "\\..*$" "" stem "${file_name}")
        string(MAKE_C_IDENTIFIER "${stem}" stem)
        set(output "${ARG_OUTPUT_DIR}/${stem}.h")
        add_custom_command(
            OUTPUT "${output}"
            COMMAND ${CMAKE_COMMAND} -E env "COLDX_DXC=${COLDX_DXC}" "COLDX_SPIRV_CROSS=${COLDX_SPIRV_CROSS}"
                "COLDX_TINT=$<$<BOOL:${COLDX_TINT}>:${COLDX_TINT}>"
                ${tool_command} --compile-effect "${source}" --output "${output}"
            DEPENDS "${source}" ${tool_depends}
            COMMENT "Compiling effect ${file_name}"
            VERBATIM)
        list(APPEND outputs "${output}")
    endforeach()
    add_custom_target(${target} DEPENDS ${outputs})
endfunction()

get_filename_component(COLDX_SHADER_INCLUDE_DIR "${CMAKE_CURRENT_LIST_DIR}/../shaders/include" ABSOLUTE CACHE)
set(COLDX_SHADER_SCRIPT "${CMAKE_CURRENT_LIST_DIR}/compile_shader.cmake" CACHE INTERNAL "")
