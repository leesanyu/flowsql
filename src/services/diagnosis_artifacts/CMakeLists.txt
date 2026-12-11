add_library(flowsql_artifact_store STATIC artifact_store.cpp display_validation.cpp)
target_include_directories(flowsql_artifact_store PUBLIC ${CMAKE_SOURCE_DIR})
add_thirddepen(flowsql_artifact_store arrow rapidjson sqlite)
target_link_libraries(flowsql_artifact_store flowsql_common OpenSSL::Crypto)
set_target_properties(flowsql_artifact_store PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(flowsql_diagnosis_artifacts SHARED artifact_plugin.cpp artifact_renderer.cpp artifact_exports.cpp task_report.cpp)
target_include_directories(flowsql_diagnosis_artifacts PUBLIC ${CMAKE_SOURCE_DIR})
add_thirddepen(flowsql_diagnosis_artifacts arrow rapidjson sqlite httplib)
target_link_libraries(flowsql_diagnosis_artifacts flowsql_artifact_store flowsql_common OpenSSL::Crypto)
set_target_properties(flowsql_diagnosis_artifacts PROPERTIES LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/output)

set(reader ${CMAKE_SOURCE_DIR}/artifacts)
set(reader_npm ${CMAKE_CURRENT_BINARY_DIR}/reader-npm.stamp)
add_custom_command(OUTPUT ${reader_npm}
    COMMAND ${CMAKE_COMMAND} -E env "PATH=${FLOWSQL_NODE_BIN}:$ENV{PATH}"
        ${FLOWSQL_NPM_EXECUTABLE} ci --no-audit --no-fund --fetch-retries=1 --fetch-timeout=30000
        --cache ${THIRDPARTS_PREFIX_DIR}/npm-cache
    COMMAND ${CMAKE_COMMAND} -E touch ${reader_npm}
    DEPENDS ${reader}/package.json ${reader}/package-lock.json
    WORKING_DIRECTORY ${reader} VERBATIM)
file(GLOB reader_sources CONFIGURE_DEPENDS ${reader}/src/* ${CMAKE_SOURCE_DIR}/webui/*)
set(reader_stamp ${CMAKE_CURRENT_BINARY_DIR}/reader.stamp)
add_custom_command(OUTPUT ${reader_stamp} ${CMAKE_BINARY_DIR}/output/artifacts/index.html
    COMMAND ${CMAKE_COMMAND} -E env "PATH=${FLOWSQL_NODE_BIN}:$ENV{PATH}"
        ${FLOWSQL_NPM_EXECUTABLE} run build -- ${CMAKE_BINARY_DIR}/output/artifacts
    COMMAND ${CMAKE_COMMAND} -E touch ${reader_stamp}
    DEPENDS ${reader_npm} ${reader_sources} ${reader}/build.mjs ${reader}/index.html ${reader}/style.css
    WORKING_DIRECTORY ${reader} VERBATIM)
add_custom_target(flowsql_artifact_reader DEPENDS ${reader_stamp} ${CMAKE_BINARY_DIR}/output/artifacts/index.html)
add_dependencies(flowsql_diagnosis_artifacts flowsql_artifact_reader)
