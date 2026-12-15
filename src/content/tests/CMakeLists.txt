add_executable(coldx_content_pipeline_test pipeline_test.cpp)
target_link_libraries(coldx_content_pipeline_test PRIVATE coldx::content SDL3::SDL3-static)
target_include_directories(coldx_content_pipeline_test PRIVATE ${PROJECT_SOURCE_DIR}/tests ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_compile_definitions(coldx_content_pipeline_test PRIVATE
    COLDX_TEST_WAV="${PROJECT_SOURCE_DIR}/samples/demo/content/pickup.wav"
    COLDX_TEST_OGG="${PROJECT_SOURCE_DIR}/src/core/tests/data/tone.ogg"
    COLDX_TEST_FONT="${PROJECT_SOURCE_DIR}/third_party/fonts/liberation/LiberationSans-Regular.ttf")
coldx_set_warnings(coldx_content_pipeline_test)
add_test(NAME content.pipeline COMMAND coldx_content_pipeline_test)

add_executable(coldx_content_watermark_test watermark_test.cpp)
target_link_libraries(coldx_content_watermark_test PRIVATE coldx::content SDL3::SDL3-static)
target_include_directories(coldx_content_watermark_test PRIVATE ${PROJECT_SOURCE_DIR}/tests ${CMAKE_CURRENT_SOURCE_DIR}/..)
coldx_set_warnings(coldx_content_watermark_test)
add_test(NAME content.watermark COMMAND coldx_content_watermark_test)

# Needs dxc and spirv-cross; skipped (return code 77) without them.
add_executable(coldx_content_effect_build_test effect_build_test.cpp)
target_link_libraries(coldx_content_effect_build_test PRIVATE coldx::content SDL3::SDL3-static)
target_include_directories(coldx_content_effect_build_test PRIVATE ${PROJECT_SOURCE_DIR}/tests ${PROJECT_SOURCE_DIR}/shaders/examples)
target_compile_definitions(coldx_content_effect_build_test PRIVATE COLDX_TEST_EFFECTS="${PROJECT_SOURCE_DIR}/shaders/examples")
coldx_set_warnings(coldx_content_effect_build_test)
add_test(NAME content.effect_build COMMAND coldx_content_effect_build_test)
set_tests_properties(content.effect_build PROPERTIES SKIP_RETURN_CODE 77)
# Only paths that were found: a missing tool reaches the test as "COLDX_DXC-NOTFOUND", which
# looks set, and the test would try to run it rather than skip.
if(COLDX_DXC AND COLDX_SPIRV_CROSS)
    set(effect_tools "COLDX_DXC=${COLDX_DXC};COLDX_SPIRV_CROSS=${COLDX_SPIRV_CROSS}")
    if(COLDX_TINT)
        list(APPEND effect_tools "COLDX_TINT=${COLDX_TINT}")
    endif()
    set_tests_properties(content.effect_build PROPERTIES ENVIRONMENT "${effect_tools}")
endif()
