cmake_minimum_required(VERSION 3.16)
project(TracerHandoff LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
option(HANDOFF_ASAN "Build with AddressSanitizer" OFF)
if(HANDOFF_ASAN)
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        message(FATAL_ERROR "HANDOFF_ASAN requires Clang")
    endif()
    add_compile_options(-fsanitize=address -fno-omit-frame-pointer -fno-pie)
    add_link_options(-fsanitize=address -no-pie)
endif()
add_compile_options(-Wall -Wextra -Wpedantic)
add_library(handoff network/model.cpp network/input.cpp numerics/state.cpp numerics/routing.cpp
    numerics/advance.cpp delivery/ledger.cpp delivery/junctions.cpp delivery/output.cpp
    delivery/publish.cpp operation/run.cpp certify/certify.cpp certify/cert_output.cpp)
target_include_directories(handoff PUBLIC ${PROJECT_SOURCE_DIR})
add_executable(tracer-handoff cli/main.cpp)
target_link_libraries(tracer-handoff PRIVATE handoff)
include(CTest)
if(BUILD_TESTING)
    foreach(suite plans transport deliveries certificates)
        add_executable(test-${suite} tests/${suite}.cpp)
        target_link_libraries(test-${suite} PRIVATE handoff)
        if(suite STREQUAL "certificates")
            target_compile_definitions(test-certificates PRIVATE
                HANDOFF_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
        endif()
        add_test(NAME ${suite} COMMAND test-${suite})
    endforeach()
    add_test(NAME handoff-cli COMMAND ${CMAKE_COMMAND} -DPROGRAM=$<TARGET_FILE:tracer-handoff>
        -DSOURCE=${PROJECT_SOURCE_DIR} -DWORK=${CMAKE_CURRENT_BINARY_DIR}/cli-run
        -P ${PROJECT_SOURCE_DIR}/tests/cli.cmake)
    find_program(PYTHON3_EXECUTABLE python3)
    if(NOT PYTHON3_EXECUTABLE)
        set(PYTHON3_EXECUTABLE "/opt/ccusr/task-python/bin/python3")
    endif()
    add_test(NAME cert-cli COMMAND ${CMAKE_COMMAND}
        -DPROGRAM=$<TARGET_FILE:tracer-handoff>
        -DPYTHON=${PYTHON3_EXECUTABLE}
        -DSOURCE=${PROJECT_SOURCE_DIR} -DWORK=${CMAKE_CURRENT_BINARY_DIR}/cert-run
        -P ${PROJECT_SOURCE_DIR}/tests/cert_cli.cmake)
endif()
