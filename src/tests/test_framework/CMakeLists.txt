project(test_framework)

file(GLOB_RECURSE DIR_SRCS *.cpp)
list(FILTER DIR_SRCS EXCLUDE REGEX "test_docker_deploy_config\\.cpp$")
list(FILTER DIR_SRCS EXCLUDE REGEX "test_native_deploy_config\\.cpp$")
list(FILTER DIR_SRCS EXCLUDE REGEX "test_pcap_upload_contract\\.cpp$")
list(FILTER DIR_SRCS EXCLUDE REGEX "test_plugin_loader\\.cpp$")
list(FILTER DIR_SRCS EXCLUDE REGEX "test_stream_config_contract\\.cpp$")

# 只在独立测试目标中编译计数点，服务和其他测试继续使用原共享库。
list(FILTER DIR_SRCS EXCLUDE REGEX "test_dataframe_filter\\.cpp$")
add_executable(test_dataframe_filter test_dataframe_filter.cpp
    ${CMAKE_SOURCE_DIR}/framework/core/dataframe.cpp
    ${CMAKE_SOURCE_DIR}/framework/core/filter_expression.cpp
    ${CMAKE_SOURCE_DIR}/framework/core/filter_binding.cpp
    ${CMAKE_SOURCE_DIR}/framework/core/filter_executor.cpp)
target_include_directories(test_dataframe_filter PRIVATE ${CMAKE_SOURCE_DIR})
add_thirddepen(test_dataframe_filter arrow rapidjson)
target_link_libraries(test_dataframe_filter flowsql_common)
target_compile_definitions(test_dataframe_filter PRIVATE FLOWSQL_TEST_FILTER_COUNTS)
target_compile_options(test_dataframe_filter PRIVATE -UNDEBUG -include ${CMAKE_CURRENT_SOURCE_DIR}/filter_counts.h)
set_target_properties(test_dataframe_filter PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/output)
add_test(NAME test_dataframe_filter COMMAND $<TARGET_FILE:test_dataframe_filter>)

add_executable(${PROJECT_NAME} ${DIR_SRCS})

target_include_directories(${PROJECT_NAME} PUBLIC ${CMAKE_SOURCE_DIR})

add_thirddepen(${PROJECT_NAME} arrow rapidjson)

add_dependencies(${PROJECT_NAME} flowsql_common)
target_link_libraries(${PROJECT_NAME} flowsql_common)

# Pipeline 和 ChannelAdapter 源码直接编译进测试（测试不依赖 scheduler.so）
target_sources(${PROJECT_NAME} PRIVATE
    ${CMAKE_SOURCE_DIR}/framework/core/pipeline.cpp
    ${CMAKE_SOURCE_DIR}/framework/core/channel_adapter.cpp
)

# 测试二进制必须启用 assert，取消顶层 -DNDEBUG
target_compile_options(${PROJECT_NAME} PRIVATE -UNDEBUG)

set_target_properties(${PROJECT_NAME} PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/output
)

add_test(NAME test_framework COMMAND ${CMAKE_BINARY_DIR}/output/test_framework)

add_executable(test_pcap_upload_contract
    test_pcap_upload_contract.cpp
    ${CMAKE_SOURCE_DIR}/services/web/db/database.cpp
    ${CMAKE_SOURCE_DIR}/services/web/web_plugin.cpp
    ${CMAKE_SOURCE_DIR}/services/web/web_server.cpp
)
target_include_directories(test_pcap_upload_contract PUBLIC ${CMAKE_SOURCE_DIR}
    PRIVATE ${CMAKE_BINARY_DIR}/channels/config)
add_thirddepen(test_pcap_upload_contract httplib rapidjson sqlite)
target_compile_options(test_pcap_upload_contract PRIVATE -UNDEBUG)
set_target_properties(test_pcap_upload_contract PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/output
)
add_test(NAME test_pcap_upload_contract COMMAND ${CMAKE_BINARY_DIR}/output/test_pcap_upload_contract)

function(add_plugin_loader_fixture target fixture_id external_entry)
    add_library(${target} MODULE test_plugin_loader.cpp)
    target_include_directories(${target} PRIVATE ${CMAKE_SOURCE_DIR})
    target_compile_definitions(${target} PRIVATE PLUGIN_LOADER_FIXTURE_ID=\"${fixture_id}\")
    if(external_entry)
        target_compile_definitions(${target} PRIVATE PLUGIN_LOADER_FIXTURE_EXTERNAL_ENTRY=1)
    endif()
    set_target_properties(${target} PROPERTIES
        LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/output
    )
endfunction()

add_plugin_loader_fixture(plugin_loader_fixture_a "a" TRUE)
add_plugin_loader_fixture(plugin_loader_fixture_b "b" FALSE)
add_plugin_loader_fixture(plugin_loader_fixture_c "c" FALSE)
target_compile_definitions(plugin_loader_fixture_c PRIVATE PLUGIN_LOADER_FIXTURE_TASK_RUNTIME=1)
add_plugin_loader_fixture(plugin_loader_fixture_d "d" FALSE)

add_executable(test_plugin_loader test_plugin_loader.cpp)
target_include_directories(test_plugin_loader PRIVATE ${CMAKE_SOURCE_DIR})
target_link_libraries(test_plugin_loader PRIVATE ${CMAKE_DL_LIBS})
target_compile_options(test_plugin_loader PRIVATE -UNDEBUG)
add_dependencies(test_plugin_loader
    plugin_loader_fixture_a
    plugin_loader_fixture_b
    plugin_loader_fixture_c
    plugin_loader_fixture_d
    flowsql_gateway
    flowsql_router
    flowsql_web
)
set_target_properties(test_plugin_loader PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/output
)
add_test(NAME test_plugin_loader COMMAND
    ${CMAKE_BINARY_DIR}/output/test_plugin_loader
    $<TARGET_FILE:plugin_loader_fixture_a>
    $<TARGET_FILE:plugin_loader_fixture_b>
    $<TARGET_FILE:plugin_loader_fixture_c>
    $<TARGET_FILE:flowsql_gateway>
    $<TARGET_FILE:flowsql_router>
    $<TARGET_FILE:flowsql_web>
    $<TARGET_FILE:plugin_loader_fixture_d>
)

add_executable(test_native_deploy_config
    test_native_deploy_config.cpp
    ${CMAKE_SOURCE_DIR}/services/gateway/config.cpp
)
target_include_directories(test_native_deploy_config PRIVATE ${CMAKE_SOURCE_DIR})
add_thirddepen(test_native_deploy_config yaml-cpp)
target_compile_definitions(test_native_deploy_config PRIVATE
    FLOWSQL_DEPLOY_SINGLE_PATH="${CMAKE_SOURCE_DIR}/../config/deploy-single.yaml"
    FLOWSQL_DEPLOY_MULTI_PATH="${CMAKE_SOURCE_DIR}/../config/deploy-multi.yaml"
    FLOWSQL_DEPLOY_SINGLE_OUTPUT_PATH="${CMAKE_BINARY_DIR}/output/config/deploy-single.yaml"
    FLOWSQL_DEPLOY_MULTI_OUTPUT_PATH="${CMAKE_BINARY_DIR}/output/config/deploy-multi.yaml"
    FLOWSQL_NPI_PROTOCOLS_SOURCE_PATH="${CMAKE_SOURCE_DIR}/plugins/npi/conf/protocols.yml"
    FLOWSQL_NPI_PROTOCOLS_OUTPUT_PATH="${CMAKE_BINARY_DIR}/output/config/protocols.yml"
)
target_compile_options(test_native_deploy_config PRIVATE -UNDEBUG)
add_dependencies(test_native_deploy_config flowsql flowsql_npm_metadata flowsql_npm_basic flowsql_config_channel)
if(TARGET flowsql_flow_labeling)
    add_dependencies(test_native_deploy_config flowsql_flow_labeling)
    target_compile_definitions(test_native_deploy_config PRIVATE FLOWSQL_FLOW_LABELING_BUILT=1)
else()
    target_compile_definitions(test_native_deploy_config PRIVATE FLOWSQL_FLOW_LABELING_BUILT=0)
endif()
set_target_properties(test_native_deploy_config PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/output
)
add_test(NAME test_native_deploy_config COMMAND ${CMAKE_BINARY_DIR}/output/test_native_deploy_config)

add_executable(test_docker_deploy_config test_docker_deploy_config.cpp)
target_include_directories(test_docker_deploy_config PRIVATE ${CMAKE_SOURCE_DIR})
add_thirddepen(test_docker_deploy_config yaml-cpp)
target_compile_definitions(test_docker_deploy_config PRIVATE
    FLOWSQL_DOCKERFILE_PATH="${CMAKE_SOURCE_DIR}/../Dockerfile"
    FLOWSQL_DOCKER_COMPOSE_PATH="${CMAKE_SOURCE_DIR}/../docker-compose.yml"
    FLOWSQL_BUILD_OUTPUT_PATH="${CMAKE_BINARY_DIR}/output"
)
target_compile_options(test_docker_deploy_config PRIVATE -UNDEBUG)
add_dependencies(test_docker_deploy_config
    flowsql
    flowsql_gateway
    flowsql_web
    flowsql_router
    flowsql_scheduler
    flowsql_bridge
    flowsql_builtin
    flowsql_catalog
    flowsql_binaddon
    flowsql_database
    flowsql_npm_metadata
    flowsql_npi
    flowsql_npm_basic
    flowsql_pcapfile
    flowsql_config_channel
    flowsql_task
    flowsql_stream
    flowsql_baseline
    flowsql_netadapter
    flowsql_capture_af_packet
    flowsql_capture_pfring
    flowsql_capture_af_xdp
)
if(FLOWSQL_PFRING_INCLUDE_DIR AND FLOWSQL_PFRING_LIBRARY)
    get_filename_component(pfring_runtime "${FLOWSQL_PFRING_LIBRARY}" REALPATH)
    get_filename_component(pfring_runtime_name "${pfring_runtime}" NAME)
    if(pfring_runtime_name MATCHES "\\.so(\\.|$)")
        target_compile_definitions(test_docker_deploy_config PRIVATE
            FLOWSQL_PFRING_RUNTIME_FILENAME="${pfring_runtime_name}")
    endif()
endif()
if(TARGET flowsql_flow_labeling)
    add_dependencies(test_docker_deploy_config flowsql_flow_labeling)
    target_compile_definitions(test_docker_deploy_config PRIVATE FLOWSQL_FLOW_LABELING_BUILT=1)
else()
    target_compile_definitions(test_docker_deploy_config PRIVATE FLOWSQL_FLOW_LABELING_BUILT=0)
endif()
set_target_properties(test_docker_deploy_config PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/output
)
add_test(NAME test_docker_deploy_config COMMAND ${CMAKE_BINARY_DIR}/output/test_docker_deploy_config)
add_test(NAME test_docker_build_context COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/test_docker_build_context.py)

add_executable(test_stream_config_contract test_stream_config_contract.cpp)
target_include_directories(test_stream_config_contract PRIVATE ${CMAKE_SOURCE_DIR})
add_thirddepen(test_stream_config_contract arrow rapidjson sqlite)
target_link_libraries(test_stream_config_contract flowsql_common ${CMAKE_DL_LIBS})
target_compile_options(test_stream_config_contract PRIVATE -UNDEBUG)
target_compile_definitions(test_stream_config_contract PRIVATE
    STREAM_CONFIG_PLUGIN="$<TARGET_FILE:flowsql_config_channel>"
    STREAM_BUILTIN_PLUGIN="$<TARGET_FILE:flowsql_builtin>"
    STREAM_CATALOG_PLUGIN="$<TARGET_FILE:flowsql_catalog>"
    STREAM_PROVIDER_PLUGIN="$<TARGET_FILE:flowsql_stream>")
add_dependencies(test_stream_config_contract flowsql_config_channel flowsql_builtin flowsql_catalog flowsql_stream)
set_target_properties(test_stream_config_contract PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/output)
add_test(NAME test_stream_config_contract COMMAND $<TARGET_FILE:test_stream_config_contract>)
