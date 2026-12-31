cmake_minimum_required(VERSION 3.20)
project(BriansSmartTablet VERSION 0.2.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(BRIANS_TABLET_FETCH_SDL "Download and build SDL 3 if it is not installed" OFF)
option(BRIANS_TABLET_SANITIZE "Build with address and undefined-behavior checks" OFF)

find_package(Threads REQUIRED)

if(MSVC)
  add_compile_options(/W4 /utf-8)
else()
  add_compile_options(-Wall -Wextra)
endif()
if(BRIANS_TABLET_SANITIZE)
  add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=all -g)
  add_link_options(-fsanitize=address,undefined)
endif()

add_library(brians_smarttablet_shell STATIC
  tablet_shell/canvas.cpp
  tablet_shell/image_io.cpp
  tablet_shell/local_http.cpp
  tablet_shell/session.cpp
  tablet_shell/surface.cpp
  tablet_shell/tablet_ui.cpp
  linux/evdev_decoder.cpp
  linux/hotplug.cpp)
target_include_directories(brians_smarttablet_shell PUBLIC tablet_shell linux)
target_link_libraries(brians_smarttablet_shell PUBLIC Threads::Threads)
if(WIN32)
  target_link_libraries(brians_smarttablet_shell PUBLIC ws2_32)
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  target_sources(brians_smarttablet_shell PRIVATE linux/evdev_device.cpp)
endif()

add_executable(brians_smarttablet src/main.cpp)
target_link_libraries(brians_smarttablet PRIVATE brians_smarttablet_shell)

# The app needs SDL 3. Everything else builds without it.
find_package(SDL3 QUIET CONFIG)
if(NOT SDL3_FOUND AND BRIANS_TABLET_FETCH_SDL)
  include(FetchContent)
  set(SDL_SHARED OFF)
  set(SDL_STATIC ON)
  set(SDL_TEST_LIBRARY OFF)
  FetchContent_Declare(SDL3 GIT_REPOSITORY https://github.com/libsdl-org/SDL.git GIT_TAG release-3.2.30 GIT_SHALLOW ON)
  FetchContent_MakeAvailable(SDL3)
endif()
if(TARGET SDL3::SDL3)
  add_executable(brians_smarttablet_app src/app_sdl3.cpp)
  target_link_libraries(brians_smarttablet_app PRIVATE brians_smarttablet_shell SDL3::SDL3)
  install(TARGETS brians_smarttablet_app)
else()
  message(STATUS "SDL 3 not found: building without the app. Install it, or add -DBRIANS_TABLET_FETCH_SDL=ON.")
endif()
install(TARGETS brians_smarttablet)

enable_testing()
add_executable(tablet_tests tests/tablet_tests.cpp)
target_link_libraries(tablet_tests PRIVATE brians_smarttablet_shell)
add_test(NAME tablet_tests COMMAND tablet_tests)
add_test(NAME self_test COMMAND brians_smarttablet --self-test)
