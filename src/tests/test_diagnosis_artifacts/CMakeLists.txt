add_executable(test_artifact_store test_artifact_store.cpp)
target_include_directories(test_artifact_store PRIVATE ${CMAKE_SOURCE_DIR})
add_thirddepen(test_artifact_store arrow rapidjson sqlite)
target_link_libraries(test_artifact_store flowsql_artifact_store flowsql_common OpenSSL::Crypto)
target_compile_options(test_artifact_store PRIVATE -UNDEBUG)
set_target_properties(test_artifact_store PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/output)
add_test(NAME test_artifact_store COMMAND $<TARGET_FILE:test_artifact_store>)
set_tests_properties(test_artifact_store PROPERTIES TIMEOUT 30)

add_executable(test_artifact_exports test_artifact_exports.cpp)
target_include_directories(test_artifact_exports PRIVATE ${CMAKE_SOURCE_DIR})
add_thirddepen(test_artifact_exports arrow rapidjson sqlite)
target_link_libraries(test_artifact_exports flowsql_artifact_store flowsql_common OpenSSL::Crypto)
target_compile_options(test_artifact_exports PRIVATE -UNDEBUG)
set_target_properties(test_artifact_exports PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/output)
add_test(NAME test_artifact_exports COMMAND $<TARGET_FILE:test_artifact_exports>)
set_tests_properties(test_artifact_exports PROPERTIES TIMEOUT 30)

add_executable(test_artifact_worker test_artifact_worker.cpp
    ${CMAKE_SOURCE_DIR}/services/diagnosis_artifacts/artifact_renderer.cpp)
target_include_directories(test_artifact_worker PRIVATE ${CMAKE_SOURCE_DIR})
add_thirddepen(test_artifact_worker arrow rapidjson sqlite)
target_link_libraries(test_artifact_worker flowsql_diagnosis_artifacts flowsql_common OpenSSL::Crypto)
target_compile_options(test_artifact_worker PRIVATE -UNDEBUG)
target_compile_definitions(test_artifact_worker PRIVATE FLOWSQL_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
set_target_properties(test_artifact_worker PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/output)
add_test(NAME test_artifact_worker COMMAND $<TARGET_FILE:test_artifact_worker>)
set_tests_properties(test_artifact_worker PROPERTIES TIMEOUT 30)

add_executable(test_artifact_contract test_artifact_contract.cpp
    ${CMAKE_SOURCE_DIR}/services/data_access/access_store.cpp)
target_include_directories(test_artifact_contract PRIVATE ${CMAKE_SOURCE_DIR})
add_thirddepen(test_artifact_contract arrow rapidjson sqlite httplib)
target_link_libraries(test_artifact_contract flowsql_diagnosis_artifacts flowsql_data_access flowsql_database
    flowsql_common OpenSSL::Crypto)
target_compile_options(test_artifact_contract PRIVATE -UNDEBUG)
target_compile_definitions(test_artifact_contract PRIVATE FLOWSQL_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
set_target_properties(test_artifact_contract PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/output)
add_test(NAME test_artifact_contract COMMAND $<TARGET_FILE:test_artifact_contract>)
set_tests_properties(test_artifact_contract PROPERTIES TIMEOUT 60 WORKING_DIRECTORY ${CMAKE_BINARY_DIR}/output)

add_executable(test_result_statistics test_result_statistics.cpp
    ${CMAKE_SOURCE_DIR}/services/visualization/result_statistics.cpp)
target_include_directories(test_result_statistics PRIVATE ${CMAKE_SOURCE_DIR})
add_thirddepen(test_result_statistics arrow rapidjson)
target_link_libraries(test_result_statistics flowsql_common OpenSSL::Crypto)
target_compile_options(test_result_statistics PRIVATE -UNDEBUG)
set_target_properties(test_result_statistics PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/output)
add_test(NAME test_result_statistics COMMAND $<TARGET_FILE:test_result_statistics>)
set_tests_properties(test_result_statistics PROPERTIES TIMEOUT 30)

add_test(NAME test_artifact_renderer COMMAND ${CMAKE_COMMAND} -E env
    "FLOWSQL_ARTIFACT_RENDERER=${CMAKE_BINARY_DIR}/output/artifacts/render.mjs" ${FLOWSQL_TEST_NODE} --test
    ${CMAKE_CURRENT_SOURCE_DIR}/model.test.mjs)
set_tests_properties(test_artifact_renderer PROPERTIES TIMEOUT 30)

add_test(NAME test_artifact_browser COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/test_artifact_browser.py ${CMAKE_BINARY_DIR}/output ${FLOWSQL_TEST_NODE})
set_tests_properties(test_artifact_browser PROPERTIES TIMEOUT 180 WORKING_DIRECTORY ${CMAKE_BINARY_DIR}/output
    RESOURCE_LOCK visualization_browser)

add_test(NAME test_artifact_export_renderer COMMAND ${CMAKE_COMMAND} -E env
    "FLOWSQL_ARTIFACT_EXPORTER=${CMAKE_BINARY_DIR}/output/artifacts/export.mjs" ${FLOWSQL_TEST_NODE} --test
    ${CMAKE_CURRENT_SOURCE_DIR}/export.test.mjs)
set_tests_properties(test_artifact_export_renderer PROPERTIES TIMEOUT 150 RESOURCE_LOCK visualization_browser)

add_test(NAME test_artifact_export_browser COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/test_artifact_browser.py ${CMAKE_BINARY_DIR}/output ${FLOWSQL_TEST_NODE} export)
set_tests_properties(test_artifact_export_browser PROPERTIES TIMEOUT 240 WORKING_DIRECTORY ${CMAKE_BINARY_DIR}/output
    RESOURCE_LOCK visualization_browser)

add_test(NAME test_artifact_access COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/test_artifact_access.py ${CMAKE_BINARY_DIR}/output ${FLOWSQL_TEST_NODE})
set_tests_properties(test_artifact_access PROPERTIES TIMEOUT 180 WORKING_DIRECTORY ${CMAKE_BINARY_DIR}/output
    RESOURCE_LOCK visualization_browser)
