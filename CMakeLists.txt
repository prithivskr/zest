cmake_minimum_required(VERSION 3.20)

project(zest LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(zest_types
  src/types/sorted_set.cpp
)
target_include_directories(zest_types PUBLIC src/types)

include(CTest)

if(BUILD_TESTING)
  find_package(Catch2 3 CONFIG REQUIRED)

  add_executable(zest_tests
    tests/test_sorted_set.cpp
  )
  target_link_libraries(zest_tests PRIVATE zest_types Catch2::Catch2WithMain)

  include(Catch)
  catch_discover_tests(zest_tests)
endif()
