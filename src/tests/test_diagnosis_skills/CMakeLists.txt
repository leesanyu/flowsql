add_test(NAME test_diagnosis_skills COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/test_diagnosis_skills.py)
set_tests_properties(test_diagnosis_skills PROPERTIES TIMEOUT 30)

add_test(NAME test_diagnosis_models COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/test_models.py)
set_tests_properties(test_diagnosis_models PROPERTIES TIMEOUT 60)

add_test(NAME test_diagnosis_dns_fixture COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/test_dns_fixture.py $<TARGET_FILE:test_access_analysis_host>)
set_tests_properties(test_diagnosis_dns_fixture PROPERTIES TIMEOUT 180
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}/output)

add_dependencies(test_access_analysis_host flowsql_diagnosis_artifacts)
add_test(NAME test_diagnosis_standard_host COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/test_standard_host.py $<TARGET_FILE:test_access_analysis_host>)
set_tests_properties(test_diagnosis_standard_host PROPERTIES TIMEOUT 480
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}/output RESOURCE_LOCK visualization_browser)

add_test(NAME test_diagnosis_host_boundaries COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/test_host_boundaries.py $<TARGET_FILE:test_access_analysis_host>)
set_tests_properties(test_diagnosis_host_boundaries PROPERTIES TIMEOUT 420
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}/output RESOURCE_LOCK visualization_browser)

add_test(NAME test_diagnosis_apps_host COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/test_apps_host.py $<TARGET_FILE:test_access_analysis_host>)
set_tests_properties(test_diagnosis_apps_host PROPERTIES TIMEOUT 360
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}/output RESOURCE_LOCK visualization_browser)

add_test(NAME test_diagnosis_evaluation_unit COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/test_evaluation.py --unit)
set_tests_properties(test_diagnosis_evaluation_unit PROPERTIES TIMEOUT 30)

add_test(NAME test_diagnosis_evaluation COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/test_evaluation.py $<TARGET_FILE:test_access_analysis_host>)
set_tests_properties(test_diagnosis_evaluation PROPERTIES TIMEOUT 3300
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}/output RESOURCE_LOCK visualization_browser)
