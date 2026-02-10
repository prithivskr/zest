cmake_minimum_required(VERSION 3.20)

project(zest LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(zest_lib
  src/types/sorted_set.cpp
  src/kv/store.cpp
  src/kv/store_value.cpp
  src/wal/write_ahead_log.cpp
  src/commands/command_parser.cpp
  src/commands/command_catalog.cpp
)
target_include_directories(zest_lib PUBLIC src src/types src/kv)

add_executable(zest_cli
  src/main.cpp
)
target_link_libraries(zest_cli PRIVATE zest_lib)

include(CTest)

if(BUILD_TESTING)
  find_package(Catch2 3 CONFIG REQUIRED)

  add_executable(zest_tests
    tests/test_sorted_set.cpp
    tests/test_store.cpp
    tests/test_command_parser.cpp
    tests/test_write_ahead_log.cpp
  )
  target_link_libraries(zest_tests PRIVATE zest_lib Catch2::Catch2WithMain)

  include(Catch)
  catch_discover_tests(zest_tests)
endif()
