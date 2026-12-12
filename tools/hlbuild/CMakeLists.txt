# hlbuild: from your own dump to a runnable build. C++20, no dependencies beyond the standard library
# (and the few files in third_party/ once the package readers are ported).
cmake_minimum_required(VERSION 3.20)
project(hlbuild C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

# zstd's decoder, one file (BSD, third_party/zstd/LICENSE): the .nup packages' compressed files
add_library(zstd_dec STATIC third_party/zstd/zstddeclib.c)
target_include_directories(zstd_dec PUBLIC third_party/zstd)
target_compile_definitions(zstd_dec PRIVATE ZSTD_MULTITHREAD=0)

# the game's frame-counter list (games/lm3/lifter/fps_counters.txt) is part of the program: a generated include
set(HL_FPS_FILE ${CMAKE_CURRENT_SOURCE_DIR}/../../games/lm3/lifter/fps_counters.txt)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${HL_FPS_FILE})
file(READ ${HL_FPS_FILE} HL_FPS_TEXT)
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/gen/fps_counters_data.inc "R\"HLDATA(${HL_FPS_TEXT})HLDATA\"")

file(GLOB HL_SOURCES CONFIGURE_DEPENDS src/*.cpp)
list(REMOVE_ITEM HL_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/src/main.cpp)
add_library(hlcore STATIC ${HL_SOURCES})
target_include_directories(hlcore PUBLIC src third_party)
target_include_directories(hlcore PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/gen)
find_package(Threads REQUIRED)
target_link_libraries(hlcore PUBLIC Threads::Threads zstd_dec)

add_executable(hlbuild src/main.cpp)
target_link_libraries(hlbuild PRIVATE hlcore)

file(GLOB HL_TESTS CONFIGURE_DEPENDS tests/*.cpp)
add_executable(hlbuild_tests ${HL_TESTS})
target_link_libraries(hlbuild_tests PRIVATE hlcore)
target_compile_definitions(hlbuild_tests PRIVATE HL_TESTDATA="${CMAKE_CURRENT_SOURCE_DIR}/testdata" HL_REPO="${CMAKE_CURRENT_SOURCE_DIR}/../..")
enable_testing()
add_test(NAME hlbuild_tests COMMAND hlbuild_tests)
