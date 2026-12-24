# Independently loadable C++ business operators.
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/npm_basic ${CMAKE_BINARY_DIR}/npm_basic_plugin)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/baseliner ${CMAKE_BINARY_DIR}/baseliner_contract)

add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/retail_metrics ${CMAKE_BINARY_DIR}/retail_metrics)
