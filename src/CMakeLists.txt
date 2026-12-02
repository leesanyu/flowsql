cmake_minimum_required(VERSION 3.28)

# Prepare compilers and system development packages before project() probes them.
set(FLOWSQL_FLOW_LABELING "ON" CACHE STRING "Build the DPDK flow-labeling plugin: AUTO, ON, or OFF")
set_property(CACHE FLOWSQL_FLOW_LABELING PROPERTY STRINGS AUTO ON OFF)
string(TOUPPER "${FLOWSQL_FLOW_LABELING}" FLOWSQL_FLOW_LABELING_MODE)
if(NOT FLOWSQL_FLOW_LABELING_MODE MATCHES "^(AUTO|ON|OFF)$")
    message(FATAL_ERROR "FLOWSQL_FLOW_LABELING must be AUTO, ON, or OFF")
endif()
include(${CMAKE_CURRENT_LIST_DIR}/cmake/system_dependencies.cmake)
flowsql_prepare_system_dependencies()

include(${CMAKE_CURRENT_LIST_DIR}/cmake/product_version.cmake)
project(flowsql VERSION ${FLOWSQL_NUMERIC_VERSION} LANGUAGES C CXX)
include(CTest)
if(BUILD_TESTING)
    include(${CMAKE_SOURCE_DIR}/tests/test_environment/register.cmake)
endif()

# 设置编译参数
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -g -fno-strict-aliasing -Wno-invalid-offsetof -std=c++17 -Wno-deprecated -Wno-unused-value")
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wno-unused-variable -Wno-unused-but-set-variable -Wno-array-bounds")
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -ldl -lm")
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -fvisibility=hidden -Wno-parentheses -Wno-sign-compare -Wno-unknown-pragmas -Wno-format")

# TODO: 代码开发阶段采用调试模式
SET(CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS} -fPIC -O0 -Wall -g -ggdb ")
SET(CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS} -fPIC -O3 -Wall -g ")

SET(CMAKE_C_FLAGS_DEBUG "${CMAKE_C_FLAGS} -fPIC -O0 -Wall -g -ggdb")
SET(CMAKE_C_FLAGS_RELEASE "${CMAKE_C_FLAGS} -fPIC -O3 -Wall -g")

IF(DEBUG_mode)
    add_definitions(-DDEBUG -D_DEBUG)
else()
    add_definitions(-DNDEBUG)
endif()

if(CMAKE_CXX_COMPILER_VERSION VERSION_GREATER 4.8.1)
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wno-literal-suffix -Wno-unused-local-typedefs")
endif()

# 设置库输出目录
set(LIBRARY_OUTPUT_PATH ${CMAKE_BINARY_DIR}/output)
set(EXECUTABLE_OUTPUT_PATH  ${CMAKE_BINARY_DIR}/output)

# 设置 thirdparts 路径（已提到项目根）
set(THIRDPARTS_DIR ${CMAKE_SOURCE_DIR}/../thirdparts)

# 子项目
include(${CMAKE_SOURCE_DIR}/subjects.cmake)
include(${CMAKE_SOURCE_DIR}/cmake/product_runtime.cmake)
flowsql_prepare_product_runtime()
add_thirdparts()

set(FLOWSQL_FLOW_LABELING_AVAILABLE OFF)
if(FLOWSQL_FLOW_LABELING_MODE STREQUAL "OFF")
    message(STATUS "Flow Labeling: disabled by FLOWSQL_FLOW_LABELING=OFF")
else()
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(DPDK QUIET IMPORTED_TARGET libdpdk)
    endif()

    if(TARGET PkgConfig::DPDK)
        set(FLOWSQL_FLOW_LABELING_AVAILABLE ON)
        message(STATUS "Flow Labeling: enabled with system DPDK ${DPDK_VERSION}")
    elseif(FLOWSQL_FLOW_LABELING_MODE STREQUAL "ON")
        message(FATAL_ERROR
            "FLOWSQL_FLOW_LABELING=ON requires PkgConfig and the system libdpdk.pc package")
    else()
        message(STATUS
            "Flow Labeling: system libdpdk.pc not found; AUTO build skips the real plugin")
        if(CMAKE_DISABLE_FIND_PACKAGE_PkgConfig)
            # The missing-PkgConfig acceptance path is scoped to Flow Labeling. Existing
            # FindOpenSSL logic calls pkg_check_modules directly, so restore only the
            # command definition after the plugin has already been disabled.
            include(FindPkgConfig)
        endif()
    endif()
endif()

# 添加外部子项目
add_subdirectory(${CMAKE_SOURCE_DIR}/plugins/npi ${CMAKE_BINARY_DIR}/npi_plugin)

add_subdirectory(${CMAKE_SOURCE_DIR}/plugins/baseline ${CMAKE_BINARY_DIR}/baseline_plugin)

# Block-stream channel providers
add_subdirectory(${CMAKE_SOURCE_DIR}/channels ${CMAKE_BINARY_DIR}/channels)

# Stage 1: 框架核心
add_subdirectory(${CMAKE_SOURCE_DIR}/framework ${CMAKE_BINARY_DIR}/framework)
if(FLOWSQL_FLOW_LABELING_AVAILABLE)
    add_subdirectory(${CMAKE_SOURCE_DIR}/plugins/flow_labeling ${CMAKE_BINARY_DIR}/flow_labeling_plugin)
endif()
add_subdirectory(${CMAKE_SOURCE_DIR}/operators ${CMAKE_BINARY_DIR}/operators)

# Stage 2: C++ ↔ Python 桥接
add_subdirectory(${CMAKE_SOURCE_DIR}/services/bridge ${CMAKE_BINARY_DIR}/bridge)

# Stage 2: Web 管理系统
add_subdirectory(${CMAKE_SOURCE_DIR}/services/web ${CMAKE_BINARY_DIR}/web)
add_subdirectory(${CMAKE_SOURCE_DIR}/services/visualization ${CMAKE_BINARY_DIR}/visualization)

# Stage 2: Scheduler 调度服务
add_subdirectory(${CMAKE_SOURCE_DIR}/services/scheduler ${CMAKE_BINARY_DIR}/scheduler)

# Stage 3: Database 数据库通道服务
add_subdirectory(${CMAKE_SOURCE_DIR}/services/database ${CMAKE_BINARY_DIR}/database)
add_subdirectory(${CMAKE_SOURCE_DIR}/services/data_access ${CMAKE_BINARY_DIR}/data_access)
add_subdirectory(${CMAKE_SOURCE_DIR}/services/diagnosis_artifacts ${CMAKE_BINARY_DIR}/diagnosis_artifacts)

# Stage 12: Stream 流式通道服务
add_subdirectory(${CMAKE_SOURCE_DIR}/services/stream ${CMAKE_BINARY_DIR}/stream)

# Stage 8: Catalog 目录服务
add_subdirectory(${CMAKE_SOURCE_DIR}/services/builtin ${CMAKE_BINARY_DIR}/builtin)
add_subdirectory(${CMAKE_SOURCE_DIR}/services/catalog ${CMAKE_BINARY_DIR}/catalog)
add_subdirectory(${CMAKE_SOURCE_DIR}/services/binaddon ${CMAKE_BINARY_DIR}/binaddon)

# Stage 9: Task 异步任务服务
add_subdirectory(${CMAKE_SOURCE_DIR}/services/task ${CMAKE_BINARY_DIR}/task)

# Stage 3: Gateway 服务
add_subdirectory(${CMAKE_SOURCE_DIR}/services/gateway ${CMAKE_BINARY_DIR}/gateway)

# Stage 3: Router Agency 插件
add_subdirectory(${CMAKE_SOURCE_DIR}/services/router ${CMAKE_BINARY_DIR}/router)

# 通用入口（flowsql 可执行文件）
add_subdirectory(${CMAKE_SOURCE_DIR}/app ${CMAKE_BINARY_DIR}/app)

add_custom_target(diagnosis_skills_package
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/../tools/diagnosis_skills.py package
        --output ${CMAKE_BINARY_DIR}/output/flowsql-dns-diagnosis.tar.gz
    COMMENT "Build reproducible DNS diagnosis skill package"
    VERBATIM)
add_custom_target(diagnosis_host_package
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/../tools/diagnosis_skills.py host-package
        --output ${CMAKE_BINARY_DIR}/output/flowsql-diagnosis-host.tar.gz
    COMMENT "Build external diagnosis host tools, configuration and skills"
    VERBATIM)

add_custom_target(diagnosis_agent_package
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/diagnosis_agent/package.py
        --output ${CMAKE_BINARY_DIR}/output/flowsql-diagnosis-agent.tar.gz
    COMMENT "Build independent diagnosis Agent source package"
    VERBATIM)

add_subdirectory(${CMAKE_SOURCE_DIR}/services/diagnosis_workspace ${CMAKE_BINARY_DIR}/diagnosis_workspace)

if(BUILD_TESTING)
    add_subdirectory(${CMAKE_SOURCE_DIR}/tests/test_diagnosis_workspace ${CMAKE_BINARY_DIR}/test_diagnosis_workspace)
    add_subdirectory(${CMAKE_SOURCE_DIR}/tests/test_diagnosis_agent ${CMAKE_BINARY_DIR}/test_diagnosis_agent)
    if(FLOWSQL_FLOW_LABELING_AVAILABLE)
        add_subdirectory(${CMAKE_SOURCE_DIR}/tests/test_flow_labeling ${CMAKE_BINARY_DIR}/test_flow_labeling)
    endif()
    add_subdirectory(${CMAKE_SOURCE_DIR}/tests/test_npi ${CMAKE_BINARY_DIR}/test_npi)
    add_subdirectory(${CMAKE_SOURCE_DIR}/tests/test_netadapter ${CMAKE_BINARY_DIR}/test_netadapter)
    add_subdirectory(${CMAKE_SOURCE_DIR}/tests/test_packet_contract ${CMAKE_BINARY_DIR}/test_packet_contract)
    add_subdirectory(${CMAKE_SOURCE_DIR}/tests/test_npm_basic ${CMAKE_BINARY_DIR}/test_npm_basic)
    add_subdirectory(${CMAKE_SOURCE_DIR}/tests/test_pcapfile_import ${CMAKE_BINARY_DIR}/test_pcapfile_import)
    add_subdirectory(${CMAKE_SOURCE_DIR}/tests/test_framework ${CMAKE_BINARY_DIR}/test_framework)
    add_subdirectory(${CMAKE_SOURCE_DIR}/tests/test_config_channel ${CMAKE_BINARY_DIR}/test_config_channel)
    add_subdirectory(${CMAKE_SOURCE_DIR}/tests/test_kafka_connection_auth ${CMAKE_BINARY_DIR}/test_kafka_connection_auth)
    add_subdirectory(${CMAKE_SOURCE_DIR}/tests/test_kafka_log_source ${CMAKE_BINARY_DIR}/test_kafka_log_source)
    add_subdirectory(${CMAKE_SOURCE_DIR}/tests/test_kafka_result_sink ${CMAKE_BINARY_DIR}/test_kafka_result_sink)
    add_subdirectory(${CMAKE_SOURCE_DIR}/tests/test_kafka_packet_source ${CMAKE_BINARY_DIR}/test_kafka_packet_source)
    add_subdirectory(${CMAKE_SOURCE_DIR}/tests/test_kafka_packet_sink ${CMAKE_BINARY_DIR}/test_kafka_packet_sink)
    add_subdirectory(${CMAKE_SOURCE_DIR}/tests/test_bridge ${CMAKE_BINARY_DIR}/test_bridge)
    add_subdirectory(${CMAKE_SOURCE_DIR}/tests/test_scheduler_e2e ${CMAKE_BINARY_DIR}/test_scheduler_e2e)
    add_subdirectory(${CMAKE_SOURCE_DIR}/tests/test_sql_workflow ${CMAKE_BINARY_DIR}/test_sql_workflow)
    add_subdirectory(${CMAKE_SOURCE_DIR}/tests/test_database ${CMAKE_BINARY_DIR}/test_database)
    add_subdirectory(${CMAKE_SOURCE_DIR}/tests/test_data_access ${CMAKE_BINARY_DIR}/test_data_access)
    add_subdirectory(${CMAKE_SOURCE_DIR}/tests/test_diagnosis_skills ${CMAKE_BINARY_DIR}/test_diagnosis_skills)
    add_subdirectory(${CMAKE_SOURCE_DIR}/tests/test_diagnosis_artifacts ${CMAKE_BINARY_DIR}/test_diagnosis_artifacts)
    add_subdirectory(${CMAKE_SOURCE_DIR}/tests/test_stream ${CMAKE_BINARY_DIR}/test_stream)
    add_subdirectory(${CMAKE_SOURCE_DIR}/tests/test_builtin ${CMAKE_BINARY_DIR}/test_builtin)
    add_subdirectory(${CMAKE_SOURCE_DIR}/tests/test_task ${CMAKE_BINARY_DIR}/test_task)
    add_subdirectory(${CMAKE_SOURCE_DIR}/tests/test_baseline ${CMAKE_BINARY_DIR}/test_baseline)
    add_subdirectory(${CMAKE_SOURCE_DIR}/tests/test_baseliner_contract ${CMAKE_BINARY_DIR}/test_baseliner_contract)
    add_subdirectory(${CMAKE_SOURCE_DIR}/tests/test_router ${CMAKE_BINARY_DIR}/test_router)
    add_subdirectory(${CMAKE_SOURCE_DIR}/tests/test_environment ${CMAKE_BINARY_DIR}/test_environment)
    add_subdirectory(${CMAKE_SOURCE_DIR}/tests/test_visualization ${CMAKE_BINARY_DIR}/test_visualization)
    flowsql_finalize_environment("${CMAKE_SOURCE_DIR}")
endif()
flowsql_stamp_product_libraries("${CMAKE_SOURCE_DIR}")
