# One static library per responsibility. Each sees only the headers of the
# libraries it links, so a forbidden dependency fails to compile.
function(templater_library name)
    add_library(templater_${name} STATIC ${ARGN})
    target_include_directories(templater_${name} PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
    target_link_libraries(templater_${name} PRIVATE templater_warnings)
endfunction()

add_subdirectory(engine)
add_subdirectory(cache)
add_subdirectory(config)
add_subdirectory(log)
add_subdirectory(server)
