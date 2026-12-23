# Header-only: nothing to build here, only the target other projects link to (see "Importing with CMake" in README.md).
cmake_minimum_required(VERSION 3.20)

project(cpp_utils VERSION 1.0.0 LANGUAGES CXX)

set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)

add_library(cpp_utils INTERFACE)
add_library(cpp_utils::cpp_utils ALIAS cpp_utils)

# SYSTEM: no warnings from these headers in the importing project
target_include_directories(cpp_utils SYSTEM INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_features(cpp_utils INTERFACE cxx_std_20)
target_link_libraries(cpp_utils INTERFACE Threads::Threads)
