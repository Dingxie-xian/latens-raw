cmake_minimum_required(VERSION 3.22.1)
project(rawpipeline_tests LANGUAGES CXX)

if(ANDROID)
    add_library(rawpipeline_parallel INTERFACE)
    target_compile_options(rawpipeline_parallel INTERFACE -fopenmp)
    target_link_options(rawpipeline_parallel INTERFACE -fopenmp -static-openmp)
endif()

enable_testing()

add_executable(display_transform_test display_transform_test.cpp ../../main/cpp/display_transform.cpp)
target_include_directories(display_transform_test PRIVATE ../../main/cpp)
target_compile_definitions(display_transform_test PRIVATE RAWPIPELINE_MAX_WORKERS=4)
if(ANDROID)
    target_link_libraries(display_transform_test PRIVATE rawpipeline_parallel)
endif()
add_test(NAME display_transform COMMAND display_transform_test)

add_executable(exposure_meter_test exposure_meter_test.cpp ../../main/cpp/exposure_meter.cpp)
target_include_directories(exposure_meter_test PRIVATE ../../main/cpp)
add_test(NAME exposure_meter COMMAND exposure_meter_test)
