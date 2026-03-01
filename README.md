# Zest

Zest is a small, fast C++20, in-memory data store for distributed systems that implements Raft consensus.

It ships as two executables:
- `zest_node`: a Raft node + an interactive REPL (TUI) for sending commands.
- `zest_grpc`: a gRPC façade that forwards `Execute` requests to a Raft node over Zest’s internal protobuf/TCP protocol.

## Overview
- Each node keeps an in-memory `Store`
- Mutating commands are appended to the Raft log on the leader and replicated to followers
- Nodes persist state in the working directory:
  - `raft_state_<node>.txt` (current term / vote)
  - `raft_log_<node>.bin` (replicated log)
  - `raft_snapshot_<node>.bin` + `raft_commit_<node>.txt` (snapshot + commit index)
- Clients can connect to any node. If the node isn’t the leader, it responds with
  a `NOT_LEADER` error and a leader hint so clients can retry

Example commands:
```text
SET mykey "hello"
GET mykey
INCR counter
LPUSH mylist a b c
ZADD leaderboard 10 alice 20 bob
GET mykey |> copy_of_mykey
```

See [Reference.md](Reference.md) for the full command reference

## Build from source

Prereqs: CMake (>= 3.20), a C++20 compiler, Protobuf + gRPC. Tests additionally
use Catch2 v3.

```sh
cmake -S . -B build
cmake --build build -j
ctest --test-dir build
```

## Homebrew install

```sh
brew tap prithivskr/zest https://github.com/prithivskr/zest.git
brew install --HEAD prithivskr/zest/zest
```

## Run a local 3-node cluster

Start three terminals:

```sh
./build/zest_node node1 5001 node2@127.0.0.1:5002,node3@127.0.0.1:5003
./build/zest_node node2 5002 node1@127.0.0.1:5001,node3@127.0.0.1:5003
./build/zest_node node3 5003 node1@127.0.0.1:5001,node2@127.0.0.1:5002
```

Each `zest_node` process opens a REPL connected to its own listen port.
Type commands; use `QUIT` to exit.

## gRPC gateway

```sh
./build/zest_grpc <grpc_listen_addr> <raft_host> <raft_port> [default_target_node] [default_timeout_ms]
# example:
./build/zest_grpc 0.0.0.0:6000 127.0.0.1 5001 node1 1000
```

## Generate C++ gRPC stubs

```sh
protoc \
  -I src/proto \
  --cpp_out=generated \
  --grpc_out=generated \
  --plugin=protoc-gen-grpc="$(which grpc_cpp_plugin)" \
  src/proto/messages.proto \
  src/proto/api.proto
```
