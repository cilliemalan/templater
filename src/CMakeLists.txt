add_executable(templater main.cpp)
target_link_libraries(templater PRIVATE templater_server templater_config templater_log templater_warnings)

# Link the C and C++ standard libraries statically too.
if(TEMPLATER_STATIC)
    target_link_options(templater PRIVATE -static)
endif()
