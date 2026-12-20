project(test_database)

# 插件层端到端测试（通过 PluginLoader 加载 .so，走 IDatabaseFactory/IDatabaseChannel）
add_executable(${PROJECT_NAME} test_plugin_e2e.cpp)

target_include_directories(${PROJECT_NAME} PUBLIC ${CMAKE_SOURCE_DIR})

add_thirddepen(${PROJECT_NAME} arrow rapidjson)

# 注意：不直接链接 flowsql_database，避免 .so 被加载两次导致堆损坏
# flowsql_database 通过 PluginLoader 在运行时动态加载
add_dependencies(${PROJECT_NAME} flowsql_common flowsql_database)
target_link_libraries(${PROJECT_NAME} flowsql_common)
# 测试二进制必须启用 assert，取消顶层 -DNDEBUG
target_compile_options(${PROJECT_NAME} PRIVATE -UNDEBUG)

set_target_properties(${PROJECT_NAME} PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/output
)

# 连接池单元测试
add_executable(test_connection_pool test_connection_pool.cpp)
target_include_directories(test_connection_pool PUBLIC ${CMAKE_SOURCE_DIR})
add_thirddepen(test_connection_pool arrow rapidjson)
add_dependencies(test_connection_pool flowsql_common flowsql_database)
target_link_libraries(test_connection_pool flowsql_common flowsql_database)
target_compile_options(test_connection_pool PRIVATE -UNDEBUG)
set_target_properties(test_connection_pool PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/output
)

# SQLite 驱动独立测试（每个测试自建自清，不依赖其他测试）
add_executable(test_sqlite test_sqlite.cpp test_sqlite_result.cpp)
target_include_directories(test_sqlite PUBLIC ${CMAKE_SOURCE_DIR})
add_thirddepen(test_sqlite arrow rapidjson)
add_dependencies(test_sqlite flowsql_common flowsql_database)
target_link_libraries(test_sqlite flowsql_common flowsql_database)
target_compile_options(test_sqlite PRIVATE -UNDEBUG)
set_target_properties(test_sqlite PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/output
)

# MySQL 驱动独立测试（需要运行中的 MySQL，通过环境变量配置连接参数）
add_executable(test_mysql test_mysql.cpp)
target_include_directories(test_mysql PUBLIC ${CMAKE_SOURCE_DIR})
add_thirddepen(test_mysql arrow rapidjson)
add_dependencies(test_mysql flowsql_common flowsql_database)
target_link_libraries(test_mysql flowsql_common flowsql_database)
target_compile_options(test_mysql PRIVATE -UNDEBUG)
set_target_properties(test_mysql PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/output
)

# ClickHouse 驱动独立测试（需要运行中的 ClickHouse，通过环境变量配置连接参数）
add_executable(test_clickhouse test_clickhouse.cpp)
target_include_directories(test_clickhouse PUBLIC ${CMAKE_SOURCE_DIR})
add_thirddepen(test_clickhouse arrow rapidjson)
add_dependencies(test_clickhouse flowsql_common flowsql_database)
target_link_libraries(test_clickhouse flowsql_common flowsql_database)
target_compile_options(test_clickhouse PRIVATE -UNDEBUG)
set_target_properties(test_clickhouse PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/output
)

# PostgreSQL 驱动独立测试（需要运行中的 PostgreSQL，通过环境变量配置连接参数）
add_executable(test_postgres test_postgres.cpp)
target_include_directories(test_postgres PUBLIC ${CMAKE_SOURCE_DIR})
add_thirddepen(test_postgres arrow rapidjson)
add_dependencies(test_postgres flowsql_common flowsql_database)
target_link_libraries(test_postgres flowsql_common flowsql_database)
target_compile_options(test_postgres PRIVATE -UNDEBUG)
set_target_properties(test_postgres PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/output
)

# DatabasePlugin 持久化管理单元测试（直接链接 flowsql_database）
add_executable(test_database_manager test_database_manager.cpp)
target_include_directories(test_database_manager PUBLIC ${CMAKE_SOURCE_DIR})
add_thirddepen(test_database_manager arrow rapidjson yaml-cpp)
target_compile_definitions(test_database_manager PRIVATE
    FLOWSQL_CMAKE_COMMAND="${CMAKE_COMMAND}"
    FLOWSQL_RUNTIME_CONFIG_INITIALIZER="${CMAKE_BINARY_DIR}/app/initialize_runtime_config.cmake"
)
add_dependencies(test_database_manager flowsql_common flowsql_database)
target_link_libraries(test_database_manager flowsql_common flowsql_database)
find_package(OpenSSL REQUIRED)
target_link_libraries(test_database_manager OpenSSL::Crypto)
target_compile_options(test_database_manager PRIVATE -UNDEBUG)
set_target_properties(test_database_manager PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/output
)

# Exercise the scheduler with a recording lease around each real database channel.
add_executable(test_database_transfer test_database_transfer.cpp)
target_include_directories(test_database_transfer PRIVATE ${CMAKE_SOURCE_DIR})
add_thirddepen(test_database_transfer arrow rapidjson)
target_compile_options(test_database_transfer PRIVATE -UNDEBUG)
target_link_libraries(test_database_transfer flowsql_common OpenSSL::Crypto)
add_dependencies(test_database_transfer flowsql_database flowsql_scheduler flowsql_catalog flowsql_config_channel flowsql_builtin)
set_target_properties(test_database_transfer PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/output)
add_test(NAME test_database_transfer COMMAND $<TARGET_FILE:test_database_transfer>)
set_tests_properties(test_database_transfer PROPERTIES WORKING_DIRECTORY ${CMAKE_BINARY_DIR}/output TIMEOUT 240)

add_executable(test_native_query test_native_query.cpp ${CMAKE_SOURCE_DIR}/framework/core/channel_adapter.cpp)
target_include_directories(test_native_query PRIVATE ${CMAKE_SOURCE_DIR})
add_thirddepen(test_native_query arrow rapidjson)
target_compile_options(test_native_query PRIVATE -UNDEBUG)
target_link_libraries(test_native_query flowsql_common OpenSSL::Crypto)
add_dependencies(test_native_query flowsql_config_channel flowsql_database flowsql_builtin flowsql_catalog flowsql_scheduler)
set_target_properties(test_native_query PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/output)

foreach(database_test test_database test_native_query test_connection_pool test_sqlite test_mysql test_postgres test_clickhouse)
    add_test(NAME ${database_test} COMMAND $<TARGET_FILE:${database_test}>)
    set_tests_properties(${database_test} PROPERTIES WORKING_DIRECTORY ${CMAKE_BINARY_DIR}/output TIMEOUT 180)
endforeach()

add_test(NAME test_database_manager COMMAND $<TARGET_FILE:test_database_manager> --integration)
add_test(NAME test_database_manager_unit COMMAND $<TARGET_FILE:test_database_manager> --unit)
set_tests_properties(test_database_manager test_database_manager_unit PROPERTIES WORKING_DIRECTORY ${CMAKE_BINARY_DIR}/output TIMEOUT 180)

add_executable(test_managed_dataset test_managed_dataset.cpp)
target_include_directories(test_managed_dataset PRIVATE ${CMAKE_SOURCE_DIR})
add_thirddepen(test_managed_dataset arrow rapidjson)
target_compile_options(test_managed_dataset PRIVATE -UNDEBUG)
target_link_libraries(test_managed_dataset flowsql_common flowsql_database)
set_target_properties(test_managed_dataset PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/output)
add_test(NAME test_managed_dataset COMMAND $<TARGET_FILE:test_managed_dataset>)
add_dependencies(test_managed_dataset flowsql_npm_metadata)
target_compile_definitions(test_managed_dataset PRIVATE NPM_METADATA_PATH="$<TARGET_FILE:flowsql_npm_metadata>")

# An independently deployed directory reader. Neither target links a producer runtime.
add_library(fixture_order_metadata SHARED fixture_order_metadata.cpp)
target_include_directories(fixture_order_metadata PRIVATE ${CMAKE_SOURCE_DIR})
add_thirddepen(fixture_order_metadata arrow rapidjson)
set_target_properties(fixture_order_metadata PROPERTIES LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/output)

add_executable(test_managed_orders test_managed_orders.cpp)
target_include_directories(test_managed_orders PRIVATE ${CMAKE_SOURCE_DIR})
add_thirddepen(test_managed_orders arrow rapidjson)
target_compile_options(test_managed_orders PRIVATE -UNDEBUG)
target_link_libraries(test_managed_orders flowsql_common)
set_target_properties(test_managed_orders PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/output)
add_dependencies(test_managed_orders flowsql_database fixture_order_metadata)
add_test(NAME test_managed_orders COMMAND $<TARGET_FILE:test_managed_orders>
    $<TARGET_FILE:flowsql_database> $<TARGET_FILE:fixture_order_metadata>)

add_executable(test_window_database_sink test_window_database_sink.cpp
    ${CMAKE_SOURCE_DIR}/services/database/window_sink.cpp
    ${CMAKE_SOURCE_DIR}/services/scheduler/scheduler_stream_window.cpp)
target_include_directories(test_window_database_sink PRIVATE ${CMAKE_SOURCE_DIR})
add_thirddepen(test_window_database_sink arrow rapidjson)
target_compile_options(test_window_database_sink PRIVATE -UNDEBUG)
target_link_libraries(test_window_database_sink flowsql_common flowsql_database)
set_target_properties(test_window_database_sink PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/output)
add_test(NAME test_window_database_sink COMMAND $<TARGET_FILE:test_window_database_sink>)
