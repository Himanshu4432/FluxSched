cmake_minimum_required(VERSION 3.18)
project(FluxSched VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(FLUXSCHED_ENABLE_BPF "Enable Linux 6.12+ sched_ext libbpf loader" OFF)

add_library(fluxsched_core STATIC
  src/policy.cpp
  src/classifier.cpp
)

target_include_directories(fluxsched_core PUBLIC include bpf)
target_compile_options(fluxsched_core PRIVATE -Wall -Wextra -Wpedantic)

if(FLUXSCHED_ENABLE_BPF)
  target_compile_definitions(fluxsched_core PUBLIC FLUXSCHED_ENABLE_BPF)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(LIBBPF REQUIRED libbpf)
  target_include_directories(fluxsched_core PRIVATE ${LIBBPF_INCLUDE_DIRS} ${CMAKE_BINARY_DIR})
  target_link_libraries(fluxsched_core PUBLIC ${LIBBPF_LIBRARIES} elf z)
endif()

add_executable(fluxsched src/main.cpp)
target_link_libraries(fluxsched PRIVATE fluxsched_core)

enable_testing()
add_executable(test_fluxsched tests/test_fluxsched.cpp)
target_link_libraries(test_fluxsched PRIVATE fluxsched_core)
add_test(NAME fluxsched_unit_tests COMMAND test_fluxsched)
