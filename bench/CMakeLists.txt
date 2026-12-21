cmake_minimum_required(VERSION 3.22.1)
project(fil_single_frame_replay LANGUAGES CXX)

get_filename_component(core "${CMAKE_CURRENT_LIST_DIR}/../source/src/main/cpp" ABSOLUTE)
add_subdirectory("${core}" rawpipeline-core)

add_executable(fil_bench
    raw_bench.cpp
    "${core}/raw_develop.cpp"
    "${core}/fil_highlights.cpp"
    "${core}/single_frame.cpp"
    "${core}/chroma_denoise.cpp"
    "${core}/vulkan/raw_vulkan.cpp"
    "${core}/vulkan/fil_pipeline.cpp"
    "${core}/vulkan/chroma_pipeline.cpp"
    "${core}/vulkan/vulkan_compute.cpp"
)
add_dependencies(fil_bench rawpipeline)
option(RAW_BENCH_SCALAR_CHROMA "Use the scalar chroma reference in replay only" OFF)
if(RAW_BENCH_SCALAR_CHROMA)
    target_compile_definitions(fil_bench PRIVATE RAWPIPELINE_FORCE_SCALAR_CHROMA=1)
endif()
target_compile_features(fil_bench PRIVATE cxx_std_17)
target_compile_options(fil_bench PRIVATE -O3 -Wall -Wextra)
target_include_directories(fil_bench PRIVATE "${core}" "${CMAKE_CURRENT_BINARY_DIR}/rawpipeline-core/raw-vulkan")
target_link_libraries(fil_bench PRIVATE rawpipeline_amaze rawr_amaze rawpipeline_parallel android log)
