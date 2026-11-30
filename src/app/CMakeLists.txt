# --- flowsql 可执行文件（通用入口） ---
# Guardian 模式需要解析 gateway.yaml，因此链接 gateway 的 config.cpp 和 yaml-cpp
add_executable(flowsql
    main.cpp
    ${CMAKE_SOURCE_DIR}/services/gateway/config.cpp
)
target_include_directories(flowsql PUBLIC ${CMAKE_SOURCE_DIR})
add_thirddepen(flowsql httplib yaml-cpp)

set_target_properties(flowsql PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/output
)

set(FLOWSQL_RUNTIME_CONFIG_SOURCE_DIR ${CMAKE_SOURCE_DIR}/../config)
set(FLOWSQL_RUNTIME_CONFIG_OUTPUT_DIR ${CMAKE_BINARY_DIR}/output/config)
set(FLOWSQL_NPI_PROTOCOLS_SOURCE ${CMAKE_SOURCE_DIR}/plugins/npi/conf/protocols.yml)
set(FLOWSQL_RUNTIME_CONFIG_INITIALIZER ${CMAKE_CURRENT_BINARY_DIR}/initialize_runtime_config.cmake)
# flowsql.yml contains user-managed channels; initialize it once instead of syncing it on every build.
file(GENERATE OUTPUT ${FLOWSQL_RUNTIME_CONFIG_INITIALIZER} CONTENT [=[
if(NOT EXISTS "${DESTINATION}")
    configure_file("${SOURCE}" "${DESTINATION}" COPYONLY)
endif()
]=])
configure_file(${CMAKE_SOURCE_DIR}/cmake/flowsql-worker.in
    ${CMAKE_BINARY_DIR}/output/flowsql-worker @ONLY)
file(CHMOD ${CMAKE_BINARY_DIR}/output/flowsql-worker
    PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)
configure_file(${CMAKE_SOURCE_DIR}/cmake/stage_runtime.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/stage_runtime.cmake @ONLY)
add_custom_target(flowsql_runtime_config
    COMMAND ${CMAKE_COMMAND} -E make_directory
        ${FLOWSQL_RUNTIME_CONFIG_OUTPUT_DIR}
    COMMAND ${CMAKE_COMMAND}
        "-DSOURCE=${FLOWSQL_RUNTIME_CONFIG_SOURCE_DIR}/flowsql.yml"
        "-DDESTINATION=${FLOWSQL_RUNTIME_CONFIG_OUTPUT_DIR}/flowsql.yml"
        -P ${FLOWSQL_RUNTIME_CONFIG_INITIALIZER}
    COMMAND ${CMAKE_COMMAND} -P ${CMAKE_CURRENT_BINARY_DIR}/stage_runtime.cmake
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        ${FLOWSQL_RUNTIME_CONFIG_SOURCE_DIR}/semantics
        ${FLOWSQL_RUNTIME_CONFIG_OUTPUT_DIR}/semantics
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        ${FLOWSQL_RUNTIME_CONFIG_SOURCE_DIR}/agent-data-access
        ${FLOWSQL_RUNTIME_CONFIG_OUTPUT_DIR}/agent-data-access
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        ${FLOWSQL_RUNTIME_CONFIG_SOURCE_DIR}/diagnosis-artifacts
        ${FLOWSQL_RUNTIME_CONFIG_OUTPUT_DIR}/diagnosis-artifacts
    COMMAND ${CMAKE_COMMAND} -E make_directory
        ${FLOWSQL_RUNTIME_CONFIG_OUTPUT_DIR}/diagnosis-skills
    COMMAND ${CMAKE_COMMAND}
        "-DSOURCE=${FLOWSQL_RUNTIME_CONFIG_SOURCE_DIR}/diagnosis-skills/models.json"
        "-DDESTINATION=${FLOWSQL_RUNTIME_CONFIG_OUTPUT_DIR}/diagnosis-skills/models.json"
        -P ${FLOWSQL_RUNTIME_CONFIG_INITIALIZER}
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${FLOWSQL_RUNTIME_CONFIG_SOURCE_DIR}/diagnosis-skills/models.schema.json
        ${FLOWSQL_RUNTIME_CONFIG_OUTPUT_DIR}/diagnosis-skills/models.schema.json
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${FLOWSQL_NPI_PROTOCOLS_SOURCE}
        ${FLOWSQL_RUNTIME_CONFIG_OUTPUT_DIR}/protocols.yml
    DEPENDS
        ${FLOWSQL_RUNTIME_CONFIG_INITIALIZER}
        ${FLOWSQL_RUNTIME_CONFIG_SOURCE_DIR}/flowsql.yml
        ${FLOWSQL_RUNTIME_CONFIG_SOURCE_DIR}/deploy-single.yaml
        ${FLOWSQL_RUNTIME_CONFIG_SOURCE_DIR}/deploy-multi.yaml
        ${FLOWSQL_RUNTIME_CONFIG_SOURCE_DIR}/deploy-visualization.yaml
        ${FLOWSQL_NPI_PROTOCOLS_SOURCE}
    COMMENT "Initializing channel config and syncing runtime assets to output/config"
    VERBATIM
)
add_dependencies(flowsql_runtime_config flowsql_version)
add_dependencies(flowsql flowsql_runtime_config flowsql_version)

# 构建后将 web/static 复制到 output/static（前端静态文件）
# flowsql_web 目标已负责同步静态资源；这里避免并发 copy_directory 造成竞态失败。
if(NOT TARGET flowsql_web)
    add_custom_command(TARGET flowsql POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            ${CMAKE_SOURCE_DIR}/services/web/static
            ${CMAKE_BINARY_DIR}/output/static
        COMMENT "Copying web static files to output/static"
    )
endif()
