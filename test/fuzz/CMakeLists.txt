# libFuzzer targets. `ctest` runs each one briefly, from its seed corpus.
set(TEMPLATER_FUZZ_SECONDS 10 CACHE STRING "How long ctest runs each fuzzer")

foreach(name IN ITEMS parse render format_date envelope)
    add_executable(${name}_fuzzer ${name}_fuzzer.cpp)
    target_link_libraries(${name}_fuzzer PRIVATE templater_engine templater_server yyjson templater_warnings)
    target_link_options(${name}_fuzzer PRIVATE -fsanitize=fuzzer)

    # New inputs go to the build directory, never to the seeds.
    set(corpus "${CMAKE_CURRENT_BINARY_DIR}/corpus/${name}")
    file(MAKE_DIRECTORY "${corpus}")
    add_test(NAME fuzz-${name}
        COMMAND ${name}_fuzzer "-max_total_time=${TEMPLATER_FUZZ_SECONDS}"
            "-dict=${CMAKE_CURRENT_SOURCE_DIR}/templates.dict" "-artifact_prefix=${CMAKE_CURRENT_BINARY_DIR}/"
            "${corpus}" "${CMAKE_CURRENT_SOURCE_DIR}/corpus/${name}")
endforeach()
