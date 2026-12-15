# dump2native: turns your own dump of the game into a runnable build. C++20, standard library and third_party/ only.
cmake_minimum_required(VERSION 3.20)
project(dump2native C CXX)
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

# the game's frame-counter list (lm3/lifter/fps_counters.txt) is part of the program: a generated include
set(HL_FPS_FILE ${CMAKE_CURRENT_SOURCE_DIR}/../lm3/lifter/fps_counters.txt)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${HL_FPS_FILE})
file(READ ${HL_FPS_FILE} HL_FPS_TEXT)
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/gen/fps_counters_data.inc "R\"HLDATA(${HL_FPS_TEXT})HLDATA\"")

file(GLOB HL_SOURCES CONFIGURE_DEPENDS src/*.cpp)
add_executable(dump2native ${HL_SOURCES})
target_include_directories(dump2native PRIVATE src third_party ${CMAKE_CURRENT_BINARY_DIR}/gen)
find_package(Threads REQUIRED)
target_link_libraries(dump2native PRIVATE Threads::Threads zstd_dec)

if(WIN32)
  set(HL_VERSION dev CACHE STRING "The version the menu shows, a release passes its tag")
  add_executable(booside WIN32 ../menu/main.cpp ../menu/files.cpp ../menu/update.cpp ../menu/booside.rc)
  target_compile_definitions(booside PRIVATE HL_VERSION="${HL_VERSION}" _WIN32_WINNT=0x0A00)
  target_link_options(booside PRIVATE -static)
  if(MINGW)
    # MinGW links its own default-manifest.o, which clashes with booside.rc's, so -B finds an empty one first
    file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/nomanifest/empty.c "")
    execute_process(COMMAND ${CMAKE_C_COMPILER} -c ${CMAKE_CURRENT_BINARY_DIR}/nomanifest/empty.c -o ${CMAKE_CURRENT_BINARY_DIR}/nomanifest/default-manifest.o)
    target_link_options(booside PRIVATE -B${CMAKE_CURRENT_BINARY_DIR}/nomanifest/)
  endif()
  target_link_libraries(booside PRIVATE Threads::Threads ole32 uuid shell32)
  set_target_properties(booside PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/..")
endif()
