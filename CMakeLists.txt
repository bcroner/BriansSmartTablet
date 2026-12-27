cmake_minimum_required(VERSION 3.20)
project(BriansSmartTablet VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(brians_smarttablet_shell INTERFACE)
target_include_directories(brians_smarttablet_shell INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/tablet_shell)

add_executable(brians_smarttablet src/main.cpp)
target_link_libraries(brians_smarttablet PRIVATE brians_smarttablet_shell)
