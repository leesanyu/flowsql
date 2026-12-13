project(test_task)

add_executable(${PROJECT_NAME} test_task.cpp)

target_include_directories(${PROJECT_NAME} PUBLIC ${CMAKE_SOURCE_DIR})
add_thirddepen(${PROJECT_NAME} rapidjson sqlite)

add_dependencies(${PROJECT_NAME} flowsql_task flowsql_common)
target_link_libraries(${PROJECT_NAME} flowsql_task flowsql_common)

target_compile_options(${PROJECT_NAME} PRIVATE -UNDEBUG)
set_target_properties(${PROJECT_NAME} PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/output
)

add_test(NAME test_task COMMAND $<TARGET_FILE:test_task>)
set_tests_properties(test_task PROPERTIES TIMEOUT 120 RESOURCE_LOCK task_store)

add_executable(test_task_result_contract test_task_result_contract.cpp)
target_include_directories(test_task_result_contract PRIVATE ${CMAKE_SOURCE_DIR})
add_thirddepen(test_task_result_contract arrow rapidjson)
find_package(OpenSSL REQUIRED)
target_link_libraries(test_task_result_contract flowsql_common OpenSSL::Crypto)
target_compile_options(test_task_result_contract PRIVATE -UNDEBUG)
target_compile_definitions(test_task_result_contract PRIVATE FLOWSQL_SOURCE_ROOT="${CMAKE_SOURCE_DIR}/..")
set_target_properties(test_task_result_contract PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/output)
add_test(NAME test_task_result_contract COMMAND $<TARGET_FILE:test_task_result_contract>)
set_tests_properties(test_task_result_contract PROPERTIES TIMEOUT 30)

add_executable(test_task_result_store test_task_result_store.cpp
    ${CMAKE_SOURCE_DIR}/services/scheduler/task_result_store.cpp)
target_include_directories(test_task_result_store PRIVATE ${CMAKE_SOURCE_DIR})
add_thirddepen(test_task_result_store arrow rapidjson sqlite)
target_link_libraries(test_task_result_store flowsql_common OpenSSL::Crypto)
target_compile_options(test_task_result_store PRIVATE -UNDEBUG)
set_target_properties(test_task_result_store PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/output)
add_test(NAME test_task_result_store COMMAND $<TARGET_FILE:test_task_result_store>)
set_tests_properties(test_task_result_store PROPERTIES TIMEOUT 30)

add_executable(test_task_result_execution test_task_result_execution.cpp)
target_include_directories(test_task_result_execution PRIVATE ${CMAKE_SOURCE_DIR})
add_thirddepen(test_task_result_execution arrow rapidjson)
target_link_libraries(test_task_result_execution flowsql_common OpenSSL::Crypto)
target_compile_options(test_task_result_execution PRIVATE -UNDEBUG)
foreach(component IN ITEMS config_channel builtin catalog scheduler task database)
    string(TOUPPER ${component} upper)
    target_compile_definitions(test_task_result_execution PRIVATE ${upper}_PLUGIN_PATH="$<TARGET_FILE:flowsql_${component}>")
    add_dependencies(test_task_result_execution flowsql_${component})
endforeach()
set_target_properties(test_task_result_execution PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/output)
add_test(NAME test_task_result_execution COMMAND $<TARGET_FILE:test_task_result_execution>)
set_tests_properties(test_task_result_execution PROPERTIES TIMEOUT 90 WORKING_DIRECTORY ${CMAKE_BINARY_DIR}/output)

find_package(Python3 REQUIRED COMPONENTS Interpreter)
find_program(FLOWSQL_TASK_NODE node REQUIRED)
add_test(NAME test_task_result_browser COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/test_task_result_browser.py ${CMAKE_BINARY_DIR}/output ${FLOWSQL_TASK_NODE})
set_tests_properties(test_task_result_browser PROPERTIES TIMEOUT 240 RESOURCE_LOCK visualization_browser)
add_test(NAME test_statistical_browser COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/test_statistical_browser.py ${CMAKE_BINARY_DIR}/output ${FLOWSQL_TASK_NODE})
set_tests_properties(test_statistical_browser PROPERTIES TIMEOUT 600 RESOURCE_LOCK visualization_browser)

add_executable(test_durable_job_store test_durable_job_store.cpp
    ${CMAKE_SOURCE_DIR}/services/task/task_store_sqlite.cpp
    ${CMAKE_SOURCE_DIR}/services/task/durable_job_store.cpp)
target_include_directories(test_durable_job_store PRIVATE ${CMAKE_SOURCE_DIR})
add_thirddepen(test_durable_job_store rapidjson sqlite)
target_link_libraries(test_durable_job_store flowsql_task flowsql_common)
target_compile_options(test_durable_job_store PRIVATE -UNDEBUG -Wall -Wextra -Werror)
set_target_properties(test_durable_job_store PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/output)
add_test(NAME test_durable_job_store COMMAND $<TARGET_FILE:test_durable_job_store>)
set_tests_properties(test_durable_job_store PROPERTIES TIMEOUT 30 RESOURCE_LOCK task_store)

add_executable(test_durable_jobs test_durable_jobs.cpp)
target_include_directories(test_durable_jobs PRIVATE ${CMAKE_SOURCE_DIR})
add_thirddepen(test_durable_jobs rapidjson sqlite)
target_link_libraries(test_durable_jobs flowsql_task flowsql_common OpenSSL::Crypto)
target_compile_options(test_durable_jobs PRIVATE -UNDEBUG -Wall -Wextra -Werror -Wno-unused-parameter)
set_target_properties(test_durable_jobs PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/output)
add_test(NAME test_durable_jobs COMMAND $<TARGET_FILE:test_durable_jobs>)
set_tests_properties(test_durable_jobs PROPERTIES TIMEOUT 60 RESOURCE_LOCK task_store)

add_test(NAME test_durable_jobs_browser COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/test_durable_jobs_browser.py ${CMAKE_BINARY_DIR}/output ${FLOWSQL_TASK_NODE})
set_tests_properties(test_durable_jobs_browser PROPERTIES TIMEOUT 240 RESOURCE_LOCK visualization_browser)
