# HTTP, and everything that ties the other libraries together.
templater_library(server auth.cpp envelope.cpp metrics.cpp render_service.cpp server.cpp signals.cpp tls.cpp)
target_link_libraries(templater_server
    PUBLIC templater_config templater_log OpenSSL::SSL
    PRIVATE templater_cache templater_engine uwebsockets
)
