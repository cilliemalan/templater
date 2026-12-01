add_executable(templater main.cpp)
target_link_libraries(templater PRIVATE libtemplater)

# Link the C and C++ standard libraries statically. Windows and macOS have no
# fully static linking.
if(WIN32 OR APPLE)
    set(TEMPLATER_STATIC_DEFAULT OFF)
else()
    set(TEMPLATER_STATIC_DEFAULT ON)
endif()
option(TEMPLATER_STATIC "Link the templater executable statically" ${TEMPLATER_STATIC_DEFAULT})
if(TEMPLATER_STATIC AND NOT (WIN32 OR APPLE))
    target_link_options(templater PRIVATE -static)
endif()
