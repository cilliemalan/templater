add_executable(testtemplater
    cache/hash_test.cpp
    config/config_test.cpp
    engine/data_test.cpp
    engine/render_test.cpp
    engine/template_test.cpp
    engine/value_test.cpp
    server/server_test.cpp
)
target_link_libraries(testtemplater PRIVATE
    templater_cache
    templater_config
    templater_engine
    templater_server
    templater_warnings
    yyjson
    GTest::gtest_main
    Threads::Threads
)

include(GoogleTest)
gtest_discover_tests(testtemplater)

if(TEMPLATER_STATIC)
    add_test(NAME static-check COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/static-check.sh" $<TARGET_FILE:templater>)
endif()

add_test(NAME configure-refuses-non-linux
    COMMAND "${CMAKE_COMMAND}" -S "${CMAKE_SOURCE_DIR}" -B "${CMAKE_BINARY_DIR}/non-linux"
        -G "${CMAKE_GENERATOR}" -DCMAKE_SYSTEM_NAME=FreeBSD)
set_tests_properties(configure-refuses-non-linux PROPERTIES
    PASS_REGULAR_EXPRESSION "builds for Linux only")
