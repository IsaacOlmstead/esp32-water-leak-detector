cmake_minimum_required(VERSION 3.16)
project(esp32_water_leak_detector LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(water_monitor_core
    src/config.cpp
    src/csv_logger.cpp
    src/dashboard.cpp
    src/dashboard_assets.cpp
    src/flow_monitor.cpp
    src/leak_detector.cpp
    src/pressure_sensor.cpp
    src/pulse_width_filter.cpp
    src/sd_csv_api.cpp
    src/settings_store.cpp
    src/simulator.cpp
    src/state_store.cpp
    src/update_simulator.cpp
    src/version.cpp
    src/wifi_failover.cpp
)
target_include_directories(water_monitor_core PUBLIC include)

add_executable(water_monitor src/main.cpp)
target_link_libraries(water_monitor PRIVATE water_monitor_core)

include(CTest)
if(BUILD_TESTING)
    add_executable(water_monitor_tests test/test_main.cpp)
    target_link_libraries(water_monitor_tests PRIVATE water_monitor_core)
    add_test(NAME water_monitor_tests COMMAND water_monitor_tests)
endif()
