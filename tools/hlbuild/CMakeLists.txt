# hlbuild: from your own dump to a runnable build. C++20, no dependencies beyond the standard library
# (and the few files in third_party/ once the package readers are ported).
cmake_minimum_required(VERSION 3.20)
project(hlbuild CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

file(GLOB HL_SOURCES CONFIGURE_DEPENDS src/*.cpp)
list(REMOVE_ITEM HL_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/src/main.cpp)
add_library(hlcore STATIC ${HL_SOURCES})
target_include_directories(hlcore PUBLIC src)
find_package(Threads REQUIRED)
target_link_libraries(hlcore PUBLIC Threads::Threads)

add_executable(hlbuild src/main.cpp)
target_link_libraries(hlbuild PRIVATE hlcore)

file(GLOB HL_TESTS CONFIGURE_DEPENDS tests/*.cpp)
add_executable(hlbuild_tests ${HL_TESTS})
target_link_libraries(hlbuild_tests PRIVATE hlcore)
target_compile_definitions(hlbuild_tests PRIVATE HL_TESTDATA="${CMAKE_CURRENT_SOURCE_DIR}/testdata")
enable_testing()
add_test(NAME hlbuild_tests COMMAND hlbuild_tests)
