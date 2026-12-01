add_library(libtemplater STATIC
    server.cpp
)
set_target_properties(libtemplater PROPERTIES OUTPUT_NAME templater)
target_include_directories(libtemplater PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(libtemplater PRIVATE uwebsockets)
