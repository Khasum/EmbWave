cmake_minimum_required(VERSION 3.16)
project(EmbWave VERSION 0.1.0 LANGUAGES CXX)
include(CTest)

option(EMBWAVE_BUILD_DESKTOP "Build the Qt desktop monitor" ${WIN32})
set(collector_default OFF)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(collector_default ON)
endif()
option(EMBWAVE_BUILD_COLLECTOR "Build the Linux collector" ${collector_default})
if(EMBWAVE_BUILD_COLLECTOR)
    add_subdirectory(collector)
endif()
if(NOT EMBWAVE_BUILD_DESKTOP)
    return()
endif()

cmake_minimum_required(VERSION 3.21)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(MSVC)
    add_compile_options(/utf-8 /permissive- /W4)
else()
    add_compile_options(-Wall -Wextra -Wpedantic)
endif()

find_package(Qt6 6.5 REQUIRED COMPONENTS Core Widgets)
add_library(demo_source STATIC desktop/monitor.cpp)
target_include_directories(demo_source PUBLIC desktop)
target_link_libraries(demo_source PUBLIC Qt6::Core)

add_library(monitor_ui STATIC
    desktop/trend.cpp
    desktop/overview.cpp
    desktop/process_page.cpp
    desktop/dashboard_page.cpp
    desktop/window.cpp)
target_link_libraries(monitor_ui PUBLIC demo_source Qt6::Widgets)
add_executable(EmbWave WIN32 desktop/main.cpp)
target_link_libraries(EmbWave PRIVATE monitor_ui)

if(BUILD_TESTING)
    add_executable(demo_test tests/demo_test.cpp)
    target_link_libraries(demo_test PRIVATE demo_source)
    add_test(NAME demo_source_test COMMAND demo_test)
    find_package(Qt6 6.5 REQUIRED COMPONENTS Test)
    add_executable(ui_test tests/ui_test.cpp)
    target_link_libraries(ui_test PRIVATE monitor_ui Qt6::Test)
    add_test(NAME ui_smoke COMMAND ui_test -platform offscreen)
    set_tests_properties(ui_smoke PROPERTIES TIMEOUT 30)
endif()
