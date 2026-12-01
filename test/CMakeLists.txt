add_executable(testtemplater
    server_test.cpp
)
target_link_libraries(testtemplater PRIVATE libtemplater GTest::gtest_main Threads::Threads)
