foreach(mode contract lifecycle delivery)
    add_test(NAME test_diagnosis_agent_${mode} COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/run_tests.py ${mode})
    set_tests_properties(test_diagnosis_agent_${mode} PROPERTIES TIMEOUT 180)
endforeach()
add_test(NAME test_diagnosis_agent_evaluation COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/run_tests.py evaluation $<TARGET_FILE:test_access_analysis_host>)
set_tests_properties(test_diagnosis_agent_evaluation PROPERTIES TIMEOUT 3300
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}/output RESOURCE_LOCK visualization_browser)
add_test(NAME test_diagnosis_agent_investigation COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/test_investigation.py ${CMAKE_BINARY_DIR}/output)
set_tests_properties(test_diagnosis_agent_investigation PROPERTIES TIMEOUT 240)
add_test(NAME test_diagnosis_agent_investigation_model COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/test_investigation_model.py ${CMAKE_BINARY_DIR}/output)
set_tests_properties(test_diagnosis_agent_investigation_model PROPERTIES TIMEOUT 900)
