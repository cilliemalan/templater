# Templates and data in, output out. No network, disk or globals.
templater_library(engine compare.cpp data.cpp date.cpp render.cpp template.cpp utf8.cpp value.cpp)
target_link_libraries(templater_engine PRIVATE yyjson)
