add_executable(demo main.cpp world.h play.h screens.h sheet.h)
target_link_libraries(demo PRIVATE coldx::core coldx::protect)
# The example effects' committed headers: compiled in, so no Vulkan SDK is needed here.
target_include_directories(demo PRIVATE ${PROJECT_SOURCE_DIR}/shaders/examples)
coldx_game(demo)
coldx_set_warnings(demo)
if(COLDX_HARDEN)
    coldx_harden(demo)
endif()

# A key for this build folder only, made once by coldxc. A real game keeps its key file
# out of its public repository and passes it the same way.
set(demo_key "${CMAKE_CURRENT_BINARY_DIR}/demo.key")
coldx_tool_command(coldxc coldxc_command coldxc_depends)
add_custom_command(OUTPUT "${demo_key}"
    COMMAND ${CMAKE_COMMAND} "-DTOOL=${coldxc_command}" "-DKEY=${demo_key}" -P "${CMAKE_CURRENT_SOURCE_DIR}/make_key.cmake"
    DEPENDS ${coldxc_depends}
    COMMENT "Making a content key for the demo"
    VERBATIM)

# content/content.coldx lists the content; coldxc packs it into content.rime beside
# demo.exe, which ContentManager mounts by itself. The key reaches the game through a
# source file coldx_add_content generates; coldxc --identify reads the fingerprint back.
coldx_add_content(demo
    PROJECT content/content.coldx
    KEY_FILE "${demo_key}"
    BUILD_ID "coldx-demo")

# In a browser the same run is a page of its own for tools/web_tests.py: the game on the
# test page (cmake/web_test_shell.html), with the script in its files.
if(COLDX_BUILD_TESTS AND EMSCRIPTEN)
    add_executable(coldx_demo_test main.cpp world.h play.h screens.h sheet.h)
    target_link_libraries(coldx_demo_test PRIVATE coldx::core coldx::protect)
    target_include_directories(coldx_demo_test PRIVATE ${PROJECT_SOURCE_DIR}/shaders/examples)
    coldx_set_warnings(coldx_demo_test)
    set(shell ${PROJECT_SOURCE_DIR}/cmake/web_test_shell.html)
    set_target_properties(coldx_demo_test PROPERTIES SUFFIX ".html" LINK_DEPENDS ${shell})
    target_link_options(coldx_demo_test PRIVATE -sALLOW_MEMORY_GROWTH=1 -sEXIT_RUNTIME=1 "--shell-file=${shell}"
                        "-sDEFAULT_LIBRARY_FUNCS_TO_INCLUDE=$Browser"
                        "-sEXPORTED_RUNTIME_METHODS=addRunDependency,removeRunDependency,ENV"
                        "--preload-file=${CMAKE_CURRENT_SOURCE_DIR}/tests/demo_run.txt@/demo_run.txt")
    coldx_add_content(coldx_demo_test PROJECT content/content.coldx KEY_FILE "${demo_key}" BUILD_ID "coldx-demo")
elseif(COLDX_BUILD_TESTS)
    add_test(NAME samples.demo COMMAND demo --profile test)
    set_tests_properties(samples.demo PROPERTIES
        ENVIRONMENT "COLDX_HEADLESS=1;COLDX_INPUT=${CMAKE_CURRENT_SOURCE_DIR}/tests/demo_run.txt"
        PASS_REGULAR_EXPRESSION "demo: high score saved, Tester"
        FAIL_REGULAR_EXPRESSION "not found|failed|has no parameter|ignored"
        TIMEOUT 120)
endif()
