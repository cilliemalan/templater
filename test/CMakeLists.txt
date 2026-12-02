add_executable(testtemplater
    cache/cache_test.cpp
    cache/hash_test.cpp
    config/config_test.cpp
    log/log_test.cpp
    engine/data_test.cpp
    engine/handlebars_test.cpp
    engine/hostile_test.cpp
    engine/render_test.cpp
    engine/stack_test.cpp
    engine/template_test.cpp
    engine/value_test.cpp
    server/auth_test.cpp
    server/envelope_test.cpp
    server/load_test.cpp
    server/metrics_test.cpp
    server/render_service_test.cpp
    server/server_test.cpp
    server/tls_test.cpp
)
target_link_libraries(testtemplater PRIVATE
    templater_cache
    templater_config
    templater_engine
    templater_log
    templater_server
    templater_warnings
    yyjson
    GTest::gtest_main
    OpenSSL::SSL
    Threads::Threads
)
target_compile_definitions(testtemplater PRIVATE
    TEMPLATER_HANDLEBARS_SPEC="${CMAKE_CURRENT_SOURCE_DIR}/handlebars/spec.json"
)

include(GoogleTest)
gtest_discover_tests(testtemplater)

if(TEMPLATER_STATIC)
    add_test(NAME static-check COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/static-check.sh" $<TARGET_FILE:templater>)
endif()

add_test(NAME shutdown-signals COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/shutdown-test.sh" $<TARGET_FILE:templater>)

add_test(NAME configure-refuses-non-linux
    COMMAND "${CMAKE_COMMAND}" -S "${CMAKE_SOURCE_DIR}" -B "${CMAKE_BINARY_DIR}/non-linux"
        -G "${CMAKE_GENERATOR}" -DCMAKE_SYSTEM_NAME=FreeBSD)
set_tests_properties(configure-refuses-non-linux PROPERTIES
    PASS_REGULAR_EXPRESSION "builds for Linux only")

# Not tests: run them by hand, in a release build.
add_executable(engine_bench bench/engine_bench.cpp)
target_link_libraries(engine_bench PRIVATE templater_engine templater_warnings)

add_executable(load_bench bench/load_bench.cpp)
target_link_libraries(load_bench PRIVATE templater_warnings Threads::Threads)

add_executable(soak bench/soak.cpp)
target_link_libraries(soak PRIVATE templater_warnings Threads::Threads)

if(TEMPLATER_FUZZ)
    add_subdirectory(fuzz)
endif()
