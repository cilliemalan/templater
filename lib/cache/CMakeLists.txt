# The in-memory template cache.
templater_library(cache cache.cpp hash.cpp)
target_link_libraries(templater_cache PUBLIC templater_engine PRIVATE OpenSSL::Crypto)
