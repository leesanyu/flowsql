add_test(NAME test_diagnosis_workspace_contract COMMAND ${FLOWSQL_NODE_BIN}/node --test
    ${CMAKE_CURRENT_SOURCE_DIR}/context.test.mjs)
set_tests_properties(test_diagnosis_workspace_contract PROPERTIES TIMEOUT 30)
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
