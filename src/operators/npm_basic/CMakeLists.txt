project(flowsql_npm_basic)
find_package(OpenSSL REQUIRED)

add_library(${PROJECT_NAME} SHARED
    npm_data_contract.cpp
    npm_config_adapter.cpp
    npm_result_semantics.cpp
    npm_family_result_contract.cpp
    npm_family_output_contract.cpp
    npm_analysis_contract.cpp
    npm_protocol_contract.cpp
    core/npm_module_catalog.cpp
    npm_basic_operator.cpp
    npm_basic_result_consumer.cpp
    config/npm_basic_task_config.cpp
    config/npm_parameters.cpp
    core/npm_basic_task_runtime.cpp
    core/npm_eof_flusher.cpp
    core/npm_packet_batch_view.cpp
    core/npm_packet_processor.cpp
    core/npm_protocol_context.cpp
    core/npm_session_key.cpp
    core/npm_session_table.cpp
    core/npm_task_budget.cpp
    core/npm_tcp_stream_direction.cpp
    core/npm_tcp_stream_shared.cpp
    core/npm_tcp_stream_provider.cpp
    modules/basic/npm_basic_result_projector.cpp
    modules/basic/npm_basic_periodic_stats.cpp
    modules/dns/npm_dns_contract.cpp
    modules/dns/npm_dns_module.cpp
    modules/dns/npm_dns_result_encoder.cpp
    modules/dns/npm_dns_tcp.cpp
    modules/dns/npm_dns_udp.cpp
    modules/icmp/npm_icmp_contract.cpp
    modules/icmp/npm_icmp_parser.cpp
    modules/icmp/npm_icmp_echo.cpp
    modules/icmp/npm_icmp_result_encoder.cpp
    modules/icmp/npm_icmp_module.cpp
    modules/http1/npm_http1_contract.cpp
    modules/http1/npm_http1_framer.cpp
    modules/http1/npm_http1_transactions.cpp
    modules/http1/npm_http1_result_encoder.cpp
    modules/http1/npm_http1_module.cpp
    modules/tls/npm_tls_contract.cpp
    modules/tls/npm_tls_hello.cpp
    modules/tls/npm_tls_certificate.cpp
    modules/tls/npm_tls_framer.cpp
    modules/tls/npm_tls_handshake.cpp
    modules/tls/npm_tls_result_encoder.cpp
    modules/tls/npm_tls_module.cpp
    modules/session/npm_session_analysis_module.cpp
    modules/session/npm_tcp_performance_tracker.cpp
    output/npm_result_router.cpp
    output/npm_basic_result_collector.cpp
    output/npm_basic_result_encoder.cpp
    output/npm_session_result_encoder.cpp
    npm_basic_plugin_exports.cpp
    ${CMAKE_SOURCE_DIR}/plugins/npi/packet_decoder.cpp
)

target_include_directories(${PROJECT_NAME} PUBLIC ${CMAKE_SOURCE_DIR})
add_thirddepen(${PROJECT_NAME} arrow rapidjson)
add_dependencies(${PROJECT_NAME} flowsql_common)
target_link_libraries(${PROJECT_NAME} flowsql_common OpenSSL::Crypto)

set_target_properties(${PROJECT_NAME} PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/output
)

file(READ "${CMAKE_CURRENT_SOURCE_DIR}/npm_data_contract.json" FLOWSQL_NPM_DATA_CONTRACT)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/npm_data_contract.json")
configure_file(npm_data_contract_package.h.in ${CMAKE_CURRENT_BINARY_DIR}/npm_data_contract_package.h @ONLY)
target_include_directories(${PROJECT_NAME} PRIVATE ${CMAKE_CURRENT_BINARY_DIR})

# Read-only producer metadata for processes without a packet processing runtime.
add_library(flowsql_npm_metadata SHARED npm_managed_metadata.cpp npm_published_adapter.cpp)
target_include_directories(flowsql_npm_metadata PRIVATE ${CMAKE_SOURCE_DIR})
add_thirddepen(flowsql_npm_metadata arrow rapidjson)
set_target_properties(flowsql_npm_metadata PROPERTIES LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/output)
