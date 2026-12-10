cmake_minimum_required(VERSION 3.16)
project(clippy_everything LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(clippy_everything src/main.cpp)

if(MSVC)
  target_compile_options(clippy_everything PRIVATE /W4)
else()
  target_compile_options(clippy_everything PRIVATE -Wall -Wextra -Wpedantic)
endif()
