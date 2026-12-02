# Third-party libraries. Their headers are SYSTEM includes, so our warning flags
# do not apply to them.

include(FetchContent)

# OpenSSL 3, static, from the build system's packages.
set(OPENSSL_USE_STATIC_LIBS TRUE)
find_package(OpenSSL 3.0 REQUIRED COMPONENTS Crypto SSL)
if(OPENSSL_VERSION VERSION_GREATER_EQUAL 4)
    message(FATAL_ERROR "OpenSSL 3 is required, but OpenSSL ${OPENSSL_VERSION} was found.")
endif()
foreach(target IN ITEMS OpenSSL::Crypto OpenSSL::SSL)
    get_target_property(location ${target} IMPORTED_LOCATION)
    if(NOT location MATCHES "\\.a$")
        message(FATAL_ERROR "${target} must be a static library, but resolved to ${location}.")
    endif()
endforeach()
# Some distributions (Debian 13, for one) build libcrypto with zlib and zstd
# compression, so the static library needs theirs. Archives contribute only
# what is referenced, so linking them when OpenSSL does not use them is free.
foreach(compression IN ITEMS z zstd)
    find_library(TEMPLATER_LIB${compression} NAMES lib${compression}.a)
    if(TEMPLATER_LIB${compression})
        set_property(TARGET OpenSSL::Crypto APPEND PROPERTY
            INTERFACE_LINK_LIBRARIES "${TEMPLATER_LIB${compression}}")
    endif()
endforeach()

# uWebSockets and uSockets, with OpenSSL
FetchContent_Declare(
    uwebsockets
    GIT_REPOSITORY https://github.com/uNetworking/uWebSockets.git
    GIT_TAG v20.81.0
    GIT_SHALLOW TRUE
    GIT_SUBMODULES uSockets
    GIT_SUBMODULES_RECURSE FALSE
)
FetchContent_MakeAvailable(uwebsockets)

file(GLOB USOCKETS_SOURCES CONFIGURE_DEPENDS
    "${uwebsockets_SOURCE_DIR}/uSockets/src/*.c"
    "${uwebsockets_SOURCE_DIR}/uSockets/src/eventing/*.c"
    "${uwebsockets_SOURCE_DIR}/uSockets/src/crypto/*.c"
)
list(APPEND USOCKETS_SOURCES "${uwebsockets_SOURCE_DIR}/uSockets/src/crypto/sni_tree.cpp")
add_library(usockets STATIC ${USOCKETS_SOURCES})
target_include_directories(usockets SYSTEM PUBLIC "${uwebsockets_SOURCE_DIR}/uSockets/src")
target_compile_definitions(usockets PUBLIC LIBUS_USE_OPENSSL)
# uSockets still uses the deprecated DH API, for an option we do not use.
target_compile_options(usockets PRIVATE -Wno-deprecated-declarations)
target_link_libraries(usockets PUBLIC OpenSSL::SSL OpenSSL::Crypto)

add_library(uwebsockets INTERFACE)
target_include_directories(uwebsockets SYSTEM INTERFACE "${uwebsockets_SOURCE_DIR}/src")
# No "uWebSockets" header in responses.
target_compile_definitions(uwebsockets INTERFACE UWS_NO_ZLIB UWS_HTTPRESPONSE_NO_WRITEMARK)
target_link_libraries(uwebsockets INTERFACE usockets)

# yyjson: always static, whatever BUILD_SHARED_LIBS says.
set(BUILD_SHARED_LIBS OFF)
FetchContent_Declare(
    yyjson
    GIT_REPOSITORY https://github.com/ibireme/yyjson.git
    GIT_TAG 0.12.0
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(yyjson)
get_target_property(YYJSON_INCLUDES yyjson INTERFACE_INCLUDE_DIRECTORIES)
set_target_properties(yyjson PROPERTIES INTERFACE_SYSTEM_INCLUDE_DIRECTORIES "${YYJSON_INCLUDES}")

find_package(Threads REQUIRED)

# GoogleTest
set(BUILD_GMOCK OFF CACHE BOOL "Disable Google Mock" FORCE)
set(INSTALL_GTEST OFF CACHE BOOL "Disable GoogleTest installation" FORCE)
FetchContent_Declare(
    googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG v1.17.0
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(googletest)
