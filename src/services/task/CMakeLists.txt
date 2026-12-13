project(flowsql_task)

file(GLOB DIR_SRCS CONFIGURE_DEPENDS *.cpp)

add_library(${PROJECT_NAME} SHARED ${DIR_SRCS})

target_include_directories(${PROJECT_NAME} PUBLIC ${CMAKE_SOURCE_DIR})

add_thirddepen(${PROJECT_NAME} rapidjson sqlite)

add_dependencies(${PROJECT_NAME} flowsql_common)
find_package(OpenSSL REQUIRED)
target_link_libraries(${PROJECT_NAME} flowsql_common OpenSSL::Crypto)

set_target_properties(${PROJECT_NAME} PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/output
)
