get_filename_component(_TEST_NAME ${CMAKE_CURRENT_LIST_DIR} NAME)

add_executable(${_TEST_NAME}_tests
    ${_TEST_NAME}_tests.cpp
)
target_link_libraries(${_TEST_NAME}_tests
    test_common
    orcaslicer_webgui_model
    orcaslicer_webgui_engine
    Catch2::Catch2WithMain
)
if (TARGET libslic3r)
    target_sources(${_TEST_NAME}_tests PRIVATE ${CMAKE_SOURCE_DIR}/src/libslic3r/AABBMesh.cpp)
    target_include_directories(${_TEST_NAME}_tests PRIVATE ${CMAKE_SOURCE_DIR}/src/libslic3r)
    target_link_libraries(${_TEST_NAME}_tests libslic3r nanosvg orcaslicer_webgui_printers orcaslicer_webgui_mcp)
    target_compile_definitions(${_TEST_NAME}_tests PRIVATE ORCA_WEBGUI_HAS_LIBSLIC3R=1)
    target_sources(${_TEST_NAME}_tests PRIVATE test_printer_host.cpp test_web_mcp.cpp)
endif ()

set_property(TARGET ${_TEST_NAME}_tests PROPERTY FOLDER "tests")
orcaslicer_discover_tests(${_TEST_NAME}_tests)
