# HTTP, and everything that ties the other libraries together.
templater_library(server server.cpp)
target_link_libraries(templater_server
    PUBLIC templater_config
    PRIVATE templater_cache templater_engine uwebsockets OpenSSL::SSL
)
