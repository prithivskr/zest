cmake_minimum_required(VERSION 3.20)

project(zest LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)

set(ZEST_PROTOBUF_CONFIG_MODE OFF)
find_package(Protobuf CONFIG QUIET)
if(Protobuf_FOUND)
  set(ZEST_PROTOBUF_CONFIG_MODE ON)
else()
  find_package(Protobuf REQUIRED)
endif()

set(ZEST_PROTO_DIR "${CMAKE_CURRENT_SOURCE_DIR}/src/proto")
set(ZEST_PROTO_FILE "${ZEST_PROTO_DIR}/messages.proto")
set(ZEST_PROTO_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated/proto")
set(ZEST_PROTO_GEN_SRC "${ZEST_PROTO_GEN_DIR}/messages.pb.cc")
set(ZEST_PROTO_GEN_HDR "${ZEST_PROTO_GEN_DIR}/messages.pb.h")

if(TARGET protobuf::protoc)
  set(ZEST_PROTOC_EXECUTABLE "$<TARGET_FILE:protobuf::protoc>")
elseif(DEFINED Protobuf_PROTOC_EXECUTABLE)
  set(ZEST_PROTOC_EXECUTABLE "${Protobuf_PROTOC_EXECUTABLE}")
else()
  find_program(ZEST_PROTOC_EXECUTABLE protoc REQUIRED)
endif()

set(ZEST_PROTOBUF_LIB "")
if(TARGET protobuf::libprotobuf)
  set(ZEST_PROTOBUF_LIB protobuf::libprotobuf)
elseif(TARGET protobuf::protobuf)
  set(ZEST_PROTOBUF_LIB protobuf::protobuf)
elseif(ZEST_PROTOBUF_CONFIG_MODE)
  message(FATAL_ERROR "Protobuf config package found but no runtime target exists")
elseif(DEFINED Protobuf_LIBRARIES)
  set(ZEST_PROTOBUF_LIB "${Protobuf_LIBRARIES}")
else()
  message(FATAL_ERROR "Unable to locate protobuf runtime library target")
endif()

add_custom_command(
  OUTPUT ${ZEST_PROTO_GEN_SRC} ${ZEST_PROTO_GEN_HDR}
  COMMAND ${CMAKE_COMMAND} -E make_directory ${ZEST_PROTO_GEN_DIR}
  COMMAND ${ZEST_PROTOC_EXECUTABLE}
          --proto_path=${ZEST_PROTO_DIR}
          --cpp_out=${ZEST_PROTO_GEN_DIR}
          ${ZEST_PROTO_FILE}
  DEPENDS ${ZEST_PROTO_FILE}
  COMMENT "Generating protobuf sources from messages.proto"
  VERBATIM
)

add_library(zest_proto STATIC
  ${ZEST_PROTO_GEN_SRC}
  ${ZEST_PROTO_GEN_HDR}
)
target_include_directories(zest_proto PUBLIC "${ZEST_PROTO_GEN_DIR}")
target_link_libraries(zest_proto PUBLIC ${ZEST_PROTOBUF_LIB})
if(DEFINED Protobuf_INCLUDE_DIRS)
  target_include_directories(zest_proto PUBLIC ${Protobuf_INCLUDE_DIRS})
endif()

add_library(zest_lib
  src/types/sorted_set.cpp
  src/kv/store.cpp
  src/kv/store_value.cpp
  src/wal/write_ahead_log.cpp
  src/commands/command_parser.cpp
  src/commands/command_catalog.cpp
)
target_include_directories(zest_lib PUBLIC src src/types src/kv)
target_link_libraries(zest_lib PUBLIC zest_proto)

add_executable(zest_cli
  src/main.cpp
)
target_link_libraries(zest_cli PRIVATE zest_lib)

add_executable(zest_server
  server.cpp
)
target_link_libraries(zest_server PRIVATE zest_proto Threads::Threads)

add_executable(zest_client
  client.cpp
)
target_link_libraries(zest_client PRIVATE zest_proto Threads::Threads)

add_executable(zest_raft_node
  src/raft/main.cpp
  src/raft/raft_node.cpp
)
target_include_directories(zest_raft_node PRIVATE src)
target_link_libraries(zest_raft_node PRIVATE zest_proto Threads::Threads)

include(CTest)

if(BUILD_TESTING)
  find_package(Catch2 3 CONFIG REQUIRED)

  add_executable(zest_tests
    tests/test_sorted_set.cpp
    tests/test_store.cpp
    tests/test_command_parser.cpp
    tests/test_write_ahead_log.cpp
    tests/test_proto_messages.cpp
  )
  target_link_libraries(zest_tests PRIVATE zest_lib Catch2::Catch2WithMain)

  include(Catch)
  catch_discover_tests(zest_tests)
endif()
