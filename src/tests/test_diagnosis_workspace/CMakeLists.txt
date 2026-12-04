add_executable(test_diagnosis_workspace_auth test_auth.cpp ../../services/diagnosis_workspace/auth.cpp)
target_include_directories(test_diagnosis_workspace_auth PRIVATE ${CMAKE_SOURCE_DIR})
add_thirddepen(test_diagnosis_workspace_auth httplib rapidjson)
target_link_libraries(test_diagnosis_workspace_auth OpenSSL::Crypto)
target_compile_options(test_diagnosis_workspace_auth PRIVATE -UNDEBUG)
add_test(NAME test_diagnosis_workspace_auth COMMAND test_diagnosis_workspace_auth)
set_tests_properties(test_diagnosis_workspace_auth PROPERTIES TIMEOUT 30)
add_test(NAME test_diagnosis_workspace_auth_http COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/test_auth_http.py ${CMAKE_BINARY_DIR}/output)
set_tests_properties(test_diagnosis_workspace_auth_http PROPERTIES TIMEOUT 180)
add_test(NAME test_diagnosis_workspace_auth_ui COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/test_auth_ui.py ${CMAKE_BINARY_DIR}/output ${FLOWSQL_NODE_BIN}/node)
set_tests_properties(test_diagnosis_workspace_auth_ui PROPERTIES TIMEOUT 210 RESOURCE_LOCK visualization_browser)
add_test(NAME test_diagnosis_workspace_theme_ui COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/test_theme_ui.py ${CMAKE_BINARY_DIR}/output ${FLOWSQL_NODE_BIN}/node)
set_tests_properties(test_diagnosis_workspace_theme_ui PROPERTIES TIMEOUT 120 RESOURCE_LOCK visualization_browser)
add_test(NAME test_diagnosis_workspace_contract COMMAND ${FLOWSQL_NODE_BIN}/node --test
    ${CMAKE_CURRENT_SOURCE_DIR}/context.test.mjs)
set_tests_properties(test_diagnosis_workspace_contract PROPERTIES TIMEOUT 30)
add_test(NAME test_diagnosis_workspace_process_contract COMMAND ${FLOWSQL_NODE_BIN}/node --test
    ${CMAKE_CURRENT_SOURCE_DIR}/activity.test.mjs)
set_tests_properties(test_diagnosis_workspace_process_contract PROPERTIES TIMEOUT 30)
add_test(NAME test_diagnosis_workspace_process_ui COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/test_process_ui.py ${CMAKE_BINARY_DIR}/output ${FLOWSQL_NODE_BIN}/node)
set_tests_properties(test_diagnosis_workspace_process_ui PROPERTIES TIMEOUT 180 RESOURCE_LOCK visualization_browser)
add_test(NAME test_diagnosis_workspace_entry COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/test_entry.py ${CMAKE_BINARY_DIR}/output ${FLOWSQL_NODE_BIN}/node)
set_tests_properties(test_diagnosis_workspace_entry PROPERTIES TIMEOUT 240 RESOURCE_LOCK visualization_browser)
add_executable(test_diagnosis_workspace_evidence test_evidence.cpp
    ../../services/diagnosis_workspace/evidence_service.cpp
    ../../services/visualization/dataframe_workflow.cpp ../../services/visualization/workflow.cpp)
target_include_directories(test_diagnosis_workspace_evidence PRIVATE ${CMAKE_SOURCE_DIR})
add_thirddepen(test_diagnosis_workspace_evidence arrow rapidjson)
target_link_libraries(test_diagnosis_workspace_evidence flowsql_common OpenSSL::Crypto)
target_compile_options(test_diagnosis_workspace_evidence PRIVATE -UNDEBUG)
add_test(NAME test_diagnosis_workspace_evidence COMMAND test_diagnosis_workspace_evidence)
set_tests_properties(test_diagnosis_workspace_evidence PROPERTIES TIMEOUT 30)
foreach(mode conversation recovery delivery)
    add_test(NAME test_diagnosis_workspace_${mode} COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/test_${mode}.py ${CMAKE_BINARY_DIR}/output ${FLOWSQL_NODE_BIN}/node)
    set_tests_properties(test_diagnosis_workspace_${mode} PROPERTIES TIMEOUT 240 RESOURCE_LOCK visualization_browser)
endforeach()

add_test(NAME test_diagnosis_workspace_state_contract COMMAND ${FLOWSQL_NODE_BIN}/node --test
    ${CMAKE_CURRENT_SOURCE_DIR}/state.test.mjs)
set_tests_properties(test_diagnosis_workspace_state_contract PROPERTIES TIMEOUT 30)
add_test(NAME test_diagnosis_workspace_continuity COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/test_continuity.py ${CMAKE_BINARY_DIR}/output ${FLOWSQL_NODE_BIN}/node)
set_tests_properties(test_diagnosis_workspace_continuity PROPERTIES TIMEOUT 210 RESOURCE_LOCK visualization_browser)
add_test(NAME test_diagnosis_workspace_real_experience COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/test_real_experience.py ${CMAKE_BINARY_DIR}/output ${FLOWSQL_NODE_BIN}/node)
set_tests_properties(test_diagnosis_workspace_real_experience PROPERTIES TIMEOUT 750 RESOURCE_LOCK visualization_browser)
