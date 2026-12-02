# HTTP, and everything that ties the other libraries together.
templater_library(server envelope.cpp render_service.cpp server.cpp signals.cpp tls.cpp)
target_link_libraries(templater_server
    PUBLIC templater_config templater_log
    PRIVATE templater_cache templater_engine uwebsockets OpenSSL::SSL
)
