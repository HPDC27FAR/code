cmake_minimum_required(VERSION 3.18)
project(FAR LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Threads REQUIRED)
find_path(YLT_INCLUDE_DIR ylt/coro_rpc/coro_rpc_server.hpp REQUIRED)
find_path(JERASURE_INCLUDE_DIR jerasure.h REQUIRED)
find_path(JERASURE_CODE_DIR reed_sol.h PATH_SUFFIXES jerasure REQUIRED)
find_path(GF_INCLUDE_DIR gf_complete.h REQUIRED)
find_path(TINYXML2_INCLUDE_DIR tinyxml2.h REQUIRED)
find_library(JERASURE_LIB Jerasure REQUIRED)
find_library(GF_LIB gf_complete REQUIRED)
find_library(TINYXML2_LIB tinyxml2 REQUIRED)

add_library(far_core STATIC
    src/metadata.cpp
    src/ec/utils.cpp
    src/ec/erasure_code.cpp
    src/ec/rs.cpp
    src/ec/lrc.cpp)
target_include_directories(far_core PUBLIC
    include include/ec ${YLT_INCLUDE_DIR} ${JERASURE_INCLUDE_DIR}
    ${JERASURE_CODE_DIR} ${GF_INCLUDE_DIR} ${TINYXML2_INCLUDE_DIR})
target_link_libraries(far_core PUBLIC Threads::Threads ${JERASURE_LIB} ${GF_LIB})

foreach(role client coordinator proxy datanode)
    add_executable(run_${role} src/${role}/run_${role}.cpp src/${role}/${role}.cpp)
    target_link_libraries(run_${role} PRIVATE far_core)
endforeach()
target_sources(run_coordinator PRIVATE src/coordinator/auxs.cpp src/coordinator/placement.cpp)
target_link_libraries(run_coordinator PRIVATE ${TINYXML2_LIB})
target_link_libraries(run_proxy PRIVATE ${TINYXML2_LIB})
