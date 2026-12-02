# Settings, from the environment.
templater_library(config config.cpp)
# Only for Template::stack_per_nesting_level.
target_link_libraries(templater_config PRIVATE templater_engine)
