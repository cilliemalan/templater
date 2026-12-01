# The on-disk template cache.
templater_library(cache hash.cpp)
target_link_libraries(templater_cache PRIVATE OpenSSL::Crypto)
