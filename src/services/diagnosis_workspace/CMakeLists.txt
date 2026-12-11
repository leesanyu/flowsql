add_library(flowsql_diagnosis_workspace SHARED workspace_plugin.cpp auth.cpp evidence_service.cpp ../visualization/dataframe_workflow.cpp ../visualization/workflow.cpp)
target_include_directories(flowsql_diagnosis_workspace PRIVATE ${CMAKE_SOURCE_DIR})
add_thirddepen(flowsql_diagnosis_workspace httplib rapidjson arrow)
find_package(OpenSSL REQUIRED)
target_link_libraries(flowsql_diagnosis_workspace OpenSSL::Crypto flowsql_common)
set_target_properties(flowsql_diagnosis_workspace PROPERTIES LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/output)

file(GLOB workspace_sources CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/workspace/* ${CMAKE_SOURCE_DIR}/webui/*)
set(workspace_stamp ${CMAKE_CURRENT_BINARY_DIR}/workspace.stamp)
set(workspace_npm_stamp ${CMAKE_CURRENT_BINARY_DIR}/workspace-npm.stamp)
add_custom_command(OUTPUT ${workspace_npm_stamp}
    COMMAND ${CMAKE_COMMAND} -E env "PATH=${FLOWSQL_NODE_BIN}:$ENV{PATH}"
        ${FLOWSQL_NPM_EXECUTABLE} ci --ignore-scripts --no-audit --no-fund --fetch-retries=1 --fetch-timeout=30000
        --cache ${THIRDPARTS_PREFIX_DIR}/npm-cache
    COMMAND ${CMAKE_COMMAND} -E touch ${workspace_npm_stamp}
    DEPENDS ${CMAKE_SOURCE_DIR}/workspace/package.json ${CMAKE_SOURCE_DIR}/workspace/package-lock.json
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/workspace VERBATIM)
add_custom_command(OUTPUT ${workspace_stamp} ${CMAKE_BINARY_DIR}/output/diagnosis/index.html
    COMMAND ${CMAKE_COMMAND} -E env "PATH=${FLOWSQL_NODE_BIN}:$ENV{PATH}"
        ${FLOWSQL_NODE_BIN}/node ${CMAKE_SOURCE_DIR}/workspace/build.mjs ${CMAKE_BINARY_DIR}/output/diagnosis
    COMMAND ${CMAKE_COMMAND} -E touch ${workspace_stamp}
    DEPENDS ${workspace_sources} ${workspace_npm_stamp} flowsql_artifact_reader
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/workspace VERBATIM)
add_custom_target(flowsql_diagnosis_workspace_ui DEPENDS ${workspace_stamp} ${CMAKE_BINARY_DIR}/output/diagnosis/index.html)
add_custom_target(diagnosis_workspace_package
    COMMAND ${CMAKE_COMMAND} -E tar czf ${CMAKE_BINARY_DIR}/output/flowsql-diagnosis-workspace.tar.gz diagnosis
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}/output DEPENDS flowsql_diagnosis_workspace_ui VERBATIM)
add_dependencies(flowsql_diagnosis_workspace flowsql_diagnosis_workspace_ui)
