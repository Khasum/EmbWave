cmake_minimum_required(VERSION 3.16)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(EmbWaveCollector VERSION 0.8.1 LANGUAGES CXX)
    include(CTest)
endif()
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "embwave-collector requires Linux procfs and sysfs")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
add_compile_options(-Wall -Wextra -Wpedantic)

add_library(embwave_sampling STATIC system.cpp process.cpp mounts.cpp sampler.cpp scheduler.cpp encode.cpp)
target_include_directories(embwave_sampling PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(embwave_sampling PUBLIC EMBWAVE_VERSION="${PROJECT_VERSION}")
add_library(embwave_condition STATIC condition_capture.cpp)
target_include_directories(embwave_condition PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
add_library(embwave_spool STATIC spool_store.cpp)
target_include_directories(embwave_spool PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
find_package(Threads REQUIRED)
add_executable(embwave-collector main.cpp watch.cpp watch_catalog.cpp watch_launch.cpp
    watch_symbols.cpp fast_watch.cpp point.cpp point_snapshot.cpp)
target_link_libraries(embwave-collector PRIVATE embwave_sampling embwave_condition embwave_spool
    Threads::Threads ${CMAKE_DL_LIBS})
# The target only needs libdw at the time it requests local variables.
find_path(EMBWAVE_DW_INCLUDE_DIR elfutils/libdw.h)
if(EMBWAVE_DW_INCLUDE_DIR)
    target_include_directories(embwave-collector PRIVATE "${EMBWAVE_DW_INCLUDE_DIR}")
else()
    message(STATUS "No elfutils headers found. Local snapshots disabled, metadata points remain available.")
endif()
install(TARGETS embwave-collector RUNTIME DESTINATION bin)

if(BUILD_TESTING)
    add_executable(point-pipeline ../examples/point_pipeline.cpp)
    target_compile_options(point-pipeline PRIVATE -O2 -g -fPIE)
    target_link_options(point-pipeline PRIVATE -pie -Wl,--build-id)
    target_link_libraries(point-pipeline PRIVATE Threads::Threads)
    add_executable(point-locals ../examples/point_locals.cpp)
    target_compile_options(point-locals PRIVATE -O2 -g -fPIE)
    target_link_options(point-locals PRIVATE -pie -Wl,--build-id)
    target_link_libraries(point-locals PRIVATE Threads::Threads)
    add_executable(point-multi ../examples/point_multi.cpp)
    target_compile_options(point-multi PRIVATE -O2 -g -fPIE)
    target_link_options(point-multi PRIVATE -pie -Wl,--build-id)
    target_link_libraries(point-multi PRIVATE Threads::Threads)
    add_executable(point-frames ../examples/point_frames.cpp)
    target_compile_options(point-frames PRIVATE -O2 -g -fPIE)
    target_link_options(point-frames PRIVATE -pie -Wl,--build-id)
    target_link_libraries(point-frames PRIVATE Threads::Threads)
    if(EMBWAVE_TEST_HW_BREAKPOINTS)
        add_executable(point-impact ../tests/point_impact_target.cpp)
        add_executable(point-tcp ../tests/throughput_probe.cpp)
        target_compile_definitions(point-tcp PRIVATE EMBWAVE_TCP_POINTS)
        foreach(probe IN ITEMS point-impact point-tcp)
            target_compile_options(${probe} PRIVATE -O2 -g -fPIE)
            target_link_options(${probe} PRIVATE -pie -Wl,--build-id)
            target_link_libraries(${probe} PRIVATE Threads::Threads)
        endforeach()
    endif()
    add_executable(watch_catalog_fixture ../tests/watch_catalog_fixture.cpp)
    target_compile_options(watch_catalog_fixture PRIVATE -g -O0)
    add_executable(watch_catalog_test ../tests/watch_catalog_test.cpp watch_catalog.cpp)
    target_link_libraries(watch_catalog_test PRIVATE embwave_sampling)
    add_test(NAME collector_watch_catalog COMMAND watch_catalog_test $<TARGET_FILE:watch_catalog_fixture>)
    add_executable(condition_capture_test ../tests/condition_capture_test.cpp)
    target_link_libraries(condition_capture_test PRIVATE embwave_condition)
    add_test(NAME collector_condition_capture COMMAND condition_capture_test)
    add_executable(condition_capture_benchmark ../tests/condition_capture_benchmark.cpp)
    target_link_libraries(condition_capture_benchmark PRIVATE embwave_condition)
    add_test(NAME collector_condition_capture_benchmark COMMAND condition_capture_benchmark
        --duration-ms 100)
    set_tests_properties(collector_condition_capture_benchmark PROPERTIES TIMEOUT 30)
    add_executable(scheduler_test ../tests/scheduler_test.cpp)
    target_link_libraries(scheduler_test PRIVATE embwave_sampling)
    add_test(NAME collector_scheduler COMMAND scheduler_test)
    add_executable(spool_store_test ../tests/spool_store_test.cpp)
    target_link_libraries(spool_store_test PRIVATE embwave_spool)
    add_test(NAME collector_spool_store COMMAND spool_store_test)
    add_executable(spool_store_benchmark ../tests/spool_store_benchmark.cpp)
    target_link_libraries(spool_store_benchmark PRIVATE embwave_spool)
    add_test(NAME collector_spool_store_benchmark COMMAND spool_store_benchmark --records 8 --payload-bytes 256)
    set_tests_properties(collector_spool_store_benchmark PROPERTIES TIMEOUT 30 LABELS performance)
    foreach(module IN ITEMS system process mounts encode)
        add_executable(${module}_test ../tests/${module}_test.cpp)
        target_link_libraries(${module}_test PRIVATE embwave_sampling)
        add_test(NAME collector_${module} COMMAND ${module}_test)
    endforeach()
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        add_executable(address_test ../tests/address_test.cpp)
        target_link_libraries(address_test PRIVATE embwave_sampling)
        target_link_options(address_test PRIVATE
            -Wl,--wrap=socket,--wrap=bind,--wrap=getifaddrs,--wrap=freeifaddrs)
        add_test(NAME collector_address COMMAND address_test)
        set_tests_properties(collector_address PROPERTIES SKIP_RETURN_CODE 77)
    endif()
    find_package(Python3 3.8 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_executable(watch-signals ../examples/watch_signals.cpp)
        target_compile_options(watch-signals PRIVATE -O2 -g -fPIE)
        target_link_options(watch-signals PRIVATE -pie)
        add_test(NAME watch_live COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/../tests/watch_live.py"
            $<TARGET_FILE:embwave-collector> $<TARGET_FILE:watch-signals>)
        add_test(NAME watch_launch COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/../tests/watch_launch.py"
            $<TARGET_FILE:embwave-collector> $<TARGET_FILE:watch-signals>)
        set_tests_properties(watch_live watch_launch PROPERTIES TIMEOUT 30 SKIP_RETURN_CODE 77)
        add_test(NAME fast_watch COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/../tests/fast_watch.py"
            $<TARGET_FILE:embwave-collector> $<TARGET_FILE:watch-signals> --check)
        set_tests_properties(fast_watch PROPERTIES TIMEOUT 60 SKIP_RETURN_CODE 77)
        add_test(NAME watch_symbols COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/../tests/watch_symbols.py"
            $<TARGET_FILE:embwave-collector> $<TARGET_FILE:watch-signals>)
        set_tests_properties(watch_symbols PROPERTIES TIMEOUT 30 SKIP_RETURN_CODE 77)
        add_test(NAME collector_live COMMAND "${Python3_EXECUTABLE}"
                 "${CMAKE_CURRENT_SOURCE_DIR}/../tests/collector_live.py" $<TARGET_FILE:embwave-collector>)
        set_tests_properties(collector_live PROPERTIES TIMEOUT 20)
        add_test(NAME collector_timeout COMMAND "${Python3_EXECUTABLE}"
                 "${CMAKE_CURRENT_SOURCE_DIR}/../tests/collector_live.py" $<TARGET_FILE:embwave-collector>
                 --timeouts)
        set_tests_properties(collector_timeout PROPERTIES TIMEOUT 25)
        add_test(NAME collector_perf_ring_impact COMMAND "${Python3_EXECUTABLE}"
                 "${CMAKE_CURRENT_SOURCE_DIR}/../tests/perf_ring_impact.py" $<TARGET_FILE:embwave-collector> --count 3 --interval-ms 500)
        set_tests_properties(collector_perf_ring_impact PROPERTIES TIMEOUT 20 LABELS performance)
        add_test(NAME collector_m15_fault_matrix COMMAND "${Python3_EXECUTABLE}"
                 "${CMAKE_CURRENT_SOURCE_DIR}/../tests/m15_fault_matrix.py" $<TARGET_FILE:embwave-collector>)
        set_tests_properties(collector_m15_fault_matrix PROPERTIES TIMEOUT 45 LABELS integration)
        add_test(NAME collector_condition_capture_benchmark_json COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/../tests/condition_capture_benchmark.py"
            $<TARGET_FILE:condition_capture_benchmark>)
        set_tests_properties(collector_condition_capture_benchmark_json PROPERTIES TIMEOUT 35)
        add_test(NAME collector_spool_protocol COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/../tests/spool_protocol.py"
            $<TARGET_FILE:embwave-collector>)
        set_tests_properties(collector_spool_protocol PROPERTIES TIMEOUT 20)
        add_test(NAME collector_spool_protocol_restart COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/../tests/spool_restart_protocol.py"
            $<TARGET_FILE:embwave-collector>)
        set_tests_properties(collector_spool_protocol_restart PROPERTIES TIMEOUT 20)
        if(EMBWAVE_TEST_HW_BREAKPOINTS)
            add_test(NAME collector_spool_protocol_live COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/../tests/spool_protocol_live.py"
                $<TARGET_FILE:embwave-collector> $<TARGET_FILE:point-pipeline>)
            set_tests_properties(collector_spool_protocol_live PROPERTIES TIMEOUT 45
                SKIP_RETURN_CODE 77 LABELS hardware)
        endif()
    endif()
endif()
