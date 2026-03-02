#include "api.grpc.pb.h"
#include "messages.pb.h"

#include <fcntl.h>
#include <grpcpp/grpcpp.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace
{

using Clock = std::chrono::steady_clock;
using Ns = std::chrono::nanoseconds;
using Us = std::chrono::microseconds;

struct Options
{
  int write_ops = 1000;
  int read_ops = 1000;
  int concurrency = 8;
  int base_port = 5001;
  int grpc_port = 6000;
  int rpc_timeout_ms = 1000;
  int startup_timeout_ms = 30000;
  bool keep_artifacts = false;
  std::string run_dir;
  std::string node_bin;
  std::string grpc_bin;
};

struct ChildProcess
{
  pid_t pid = -1;
  int stdin_fd = -1;
};

struct PhaseMetrics
{
  std::string name;
  int total_ops = 0;
  int failures = 0;
  Ns elapsed { 0 };
  std::vector<std::int64_t> latencies_us;
};

std::optional<int> parse_positive_int(std::string_view value)
{
  if (value.empty())
  {
    return std::nullopt;
  }

  int parsed = 0;
  for (char c : value)
  {
    if (c < '0' || c > '9')
    {
      return std::nullopt;
    }
    const int digit = c - '0';
    if (parsed > (std::numeric_limits<int>::max() - digit) / 10)
    {
      return std::nullopt;
    }
    parsed = parsed * 10 + digit;
  }

  if (parsed <= 0)
  {
    return std::nullopt;
  }
  return parsed;
}

void print_usage(const char* program)
{
  std::cout
      << "Usage: " << program << " [options]\n\n"
      << "Runs a 3-node Zest cluster and benchmarks write/read throughput with\n"
      << "persistent gRPC connections using generated C++ stubs.\n\n"
      << "Options:\n"
      << "  --write-ops N           Number of write operations (default: 1000)\n"
      << "  --read-ops N            Number of read operations (default: 1000)\n"
      << "  --concurrency N         Parallel workers per phase (default: 8)\n"
      << "  --base-port N           Base Raft port; uses N,N+1,N+2 (default: 5001)\n"
      << "  --grpc-port N           gRPC gateway port (default: 6000)\n"
      << "  --rpc-timeout-ms N      Per-request timeout (default: 1000)\n"
      << "  --startup-timeout-ms N  Cluster readiness timeout (default: 30000)\n"
      << "  --run-dir DIR           Working directory for logs/state (default: temp)\n"
      << "  --node-bin PATH         Path to zest_node executable\n"
      << "  --grpc-bin PATH         Path to zest_grpc executable\n"
      << "  --keep-artifacts        Keep run directory after exit\n"
      << "  --help                  Show this help\n";
}

bool parse_args(int argc, char** argv, Options& options, std::string& error)
{
  for (int i = 1; i < argc; ++i)
  {
    const std::string_view arg(argv[i]);
    auto read_value = [&](const char* flag_name) -> std::optional<std::string_view> {
      if (i + 1 >= argc)
      {
        error = std::string("missing value for ") + flag_name;
        return std::nullopt;
      }
      return std::string_view(argv[++i]);
    };

    if (arg == "--help" || arg == "-h")
    {
      print_usage(argv[0]);
      std::exit(0);
    }
    if (arg == "--keep-artifacts")
    {
      options.keep_artifacts = true;
      continue;
    }
    if (arg == "--write-ops")
    {
      auto value = read_value("--write-ops");
      if (!value.has_value())
      {
        return false;
      }
      auto parsed = parse_positive_int(*value);
      if (!parsed.has_value())
      {
        error = "invalid --write-ops";
        return false;
      }
      options.write_ops = *parsed;
      continue;
    }
    if (arg == "--read-ops")
    {
      auto value = read_value("--read-ops");
      if (!value.has_value())
      {
        return false;
      }
      auto parsed = parse_positive_int(*value);
      if (!parsed.has_value())
      {
        error = "invalid --read-ops";
        return false;
      }
      options.read_ops = *parsed;
      continue;
    }
    if (arg == "--concurrency")
    {
      auto value = read_value("--concurrency");
      if (!value.has_value())
      {
        return false;
      }
      auto parsed = parse_positive_int(*value);
      if (!parsed.has_value())
      {
        error = "invalid --concurrency";
        return false;
      }
      options.concurrency = *parsed;
      continue;
    }
    if (arg == "--base-port")
    {
      auto value = read_value("--base-port");
      if (!value.has_value())
      {
        return false;
      }
      auto parsed = parse_positive_int(*value);
      if (!parsed.has_value())
      {
        error = "invalid --base-port";
        return false;
      }
      options.base_port = *parsed;
      continue;
    }
    if (arg == "--grpc-port")
    {
      auto value = read_value("--grpc-port");
      if (!value.has_value())
      {
        return false;
      }
      auto parsed = parse_positive_int(*value);
      if (!parsed.has_value())
      {
        error = "invalid --grpc-port";
        return false;
      }
      options.grpc_port = *parsed;
      continue;
    }
    if (arg == "--rpc-timeout-ms")
    {
      auto value = read_value("--rpc-timeout-ms");
      if (!value.has_value())
      {
        return false;
      }
      auto parsed = parse_positive_int(*value);
      if (!parsed.has_value())
      {
        error = "invalid --rpc-timeout-ms";
        return false;
      }
      options.rpc_timeout_ms = *parsed;
      continue;
    }
    if (arg == "--startup-timeout-ms")
    {
      auto value = read_value("--startup-timeout-ms");
      if (!value.has_value())
      {
        return false;
      }
      auto parsed = parse_positive_int(*value);
      if (!parsed.has_value())
      {
        error = "invalid --startup-timeout-ms";
        return false;
      }
      options.startup_timeout_ms = *parsed;
      continue;
    }
    if (arg == "--run-dir")
    {
      auto value = read_value("--run-dir");
      if (!value.has_value())
      {
        return false;
      }
      options.run_dir = std::string(*value);
      continue;
    }
    if (arg == "--node-bin")
    {
      auto value = read_value("--node-bin");
      if (!value.has_value())
      {
        return false;
      }
      options.node_bin = std::string(*value);
      continue;
    }
    if (arg == "--grpc-bin")
    {
      auto value = read_value("--grpc-bin");
      if (!value.has_value())
      {
        return false;
      }
      options.grpc_bin = std::string(*value);
      continue;
    }

    error = "unknown argument: " + std::string(arg);
    return false;
  }

  return true;
}

std::string read_env_or_empty(const char* name)
{
  const char* value = std::getenv(name);
  return value == nullptr ? std::string() : std::string(value);
}

bool is_executable_file(const std::string& path)
{
  if (path.empty() || !std::filesystem::exists(path))
  {
    return false;
  }
  return ::access(path.c_str(), X_OK) == 0;
}

std::optional<std::string> make_temp_dir()
{
  std::string templ = "/tmp/zest-bench.XXXXXX";
  std::vector<char> buffer(templ.begin(), templ.end());
  buffer.push_back('\0');
  char* dir = ::mkdtemp(buffer.data());
  if (dir == nullptr)
  {
    return std::nullopt;
  }
  return std::string(dir);
}

bool is_process_alive(pid_t pid)
{
  if (pid <= 0)
  {
    return false;
  }
  return ::kill(pid, 0) == 0;
}

bool wait_for_process_exit(pid_t pid, std::chrono::milliseconds timeout)
{
  const auto deadline = Clock::now() + timeout;
  while (Clock::now() < deadline)
  {
    int status = 0;
    const pid_t rc = ::waitpid(pid, &status, WNOHANG);
    if (rc == pid)
    {
      return true;
    }
    if (rc < 0)
    {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }

  int status = 0;
  const pid_t rc = ::waitpid(pid, &status, WNOHANG);
  return rc == pid || rc < 0;
}

bool launch_child(const std::string& executable,
    const std::vector<std::string>& args,
    const std::string& run_dir,
    const std::string& log_path,
    bool keep_stdin_open,
    ChildProcess& out,
    std::string& error)
{
  int stdin_pipe[2] = { -1, -1 };
  if (keep_stdin_open)
  {
    if (::pipe(stdin_pipe) != 0)
    {
      error = "failed to create stdin pipe for child";
      return false;
    }
  }

  const pid_t pid = ::fork();
  if (pid < 0)
  {
    if (keep_stdin_open)
    {
      ::close(stdin_pipe[0]);
      ::close(stdin_pipe[1]);
    }
    error = "fork failed";
    return false;
  }

  if (pid == 0)
  {
    if (::chdir(run_dir.c_str()) != 0)
    {
      _exit(127);
    }

    if (keep_stdin_open)
    {
      ::close(stdin_pipe[1]);
      if (::dup2(stdin_pipe[0], STDIN_FILENO) < 0)
      {
        _exit(127);
      }
      ::close(stdin_pipe[0]);
    }
    else
    {
      const int devnull = ::open("/dev/null", O_RDONLY);
      if (devnull >= 0)
      {
        (void)::dup2(devnull, STDIN_FILENO);
        ::close(devnull);
      }
    }

    const int log_fd = ::open(log_path.c_str(), O_CREAT | O_WRONLY | O_TRUNC, 0644);
    if (log_fd < 0)
    {
      _exit(127);
    }
    if (::dup2(log_fd, STDOUT_FILENO) < 0 || ::dup2(log_fd, STDERR_FILENO) < 0)
    {
      _exit(127);
    }
    ::close(log_fd);

    std::vector<char*> argv_ptrs;
    argv_ptrs.reserve(args.size() + 2);
    argv_ptrs.push_back(const_cast<char*>(executable.c_str()));
    for (const std::string& arg : args)
    {
      argv_ptrs.push_back(const_cast<char*>(arg.c_str()));
    }
    argv_ptrs.push_back(nullptr);

    ::execv(executable.c_str(), argv_ptrs.data());
    _exit(127);
  }

  out.pid = pid;
  out.stdin_fd = -1;
  if (keep_stdin_open)
  {
    ::close(stdin_pipe[0]);
    out.stdin_fd = stdin_pipe[1];
  }

  return true;
}

void stop_processes(std::vector<ChildProcess>& processes)
{
  for (auto& proc : processes)
  {
    if (proc.stdin_fd >= 0)
    {
      const char quit[] = "QUIT\n";
      (void)::write(proc.stdin_fd, quit, sizeof(quit) - 1);
      ::close(proc.stdin_fd);
      proc.stdin_fd = -1;
    }
  }

  std::this_thread::sleep_for(std::chrono::milliseconds(150));

  for (const auto& proc : processes)
  {
    if (proc.pid > 0 && is_process_alive(proc.pid))
    {
      (void)::kill(proc.pid, SIGTERM);
    }
  }

  for (const auto& proc : processes)
  {
    if (proc.pid > 0)
    {
      (void)wait_for_process_exit(proc.pid, std::chrono::milliseconds(1000));
    }
  }

  for (const auto& proc : processes)
  {
    if (proc.pid > 0 && is_process_alive(proc.pid))
    {
      (void)::kill(proc.pid, SIGKILL);
    }
  }

  for (const auto& proc : processes)
  {
    if (proc.pid > 0)
    {
      int status = 0;
      (void)::waitpid(proc.pid, &status, WNOHANG);
    }
  }
}

class GrpcClient
{
  public:
  explicit GrpcClient(std::shared_ptr<grpc::Channel> channel)
      : channel_(std::move(channel))
  { }

  [[nodiscard]] std::shared_ptr<grpc::Channel> channel() const { return channel_; }

  bool health(int timeout_ms) const
  {
    auto stub = zest::api::v1::RaftCommandService::NewStub(channel_);
    grpc::ClientContext context;
    context.set_deadline(std::chrono::system_clock::now() + std::chrono::milliseconds(timeout_ms));
    zest::api::v1::HealthRequest request;
    zest::api::v1::HealthResponse response;
    const grpc::Status status = stub->Health(&context, request, &response);
    return status.ok() && response.ok();
  }

  bool execute_with_retry(const std::string& command,
      int rpc_timeout_ms,
      std::string_view client_id,
      std::uint64_t seq_num,
      int attempts = 3) const
  {
    auto stub = zest::api::v1::RaftCommandService::NewStub(channel_);
    for (int i = 0; i < attempts; ++i)
    {
      if (execute_once(*stub, command, rpc_timeout_ms, client_id, seq_num))
      {
        return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return false;
  }

  private:
  static bool execute_once(zest::api::v1::RaftCommandService::StubInterface& stub,
      const std::string& command,
      int rpc_timeout_ms,
      std::string_view client_id,
      std::uint64_t seq_num)
  {
    grpc::ClientContext context;
    context.set_deadline(std::chrono::system_clock::now()
        + std::chrono::milliseconds(std::max(50, rpc_timeout_ms + 50)));

    zest::api::v1::ExecuteRequest request;
    request.set_command(command);
    request.set_timeout_ms(static_cast<std::uint32_t>(std::max(1, rpc_timeout_ms)));
    request.set_client_id(std::string(client_id));
    request.set_seq_num(seq_num);

    zest::ClientResponse response;
    const grpc::Status status = stub.Execute(&context, request, &response);
    return status.ok() && response.ok();
  }

  std::shared_ptr<grpc::Channel> channel_;
};

std::int64_t percentile_99_us(std::vector<std::int64_t> values)
{
  if (values.empty())
  {
    return 0;
  }

  std::sort(values.begin(), values.end());
  const std::size_t n = values.size();
  const std::size_t rank = (n * 99 + 99) / 100;
  const std::size_t index = std::min<std::size_t>(n - 1, std::max<std::size_t>(0, rank - 1));
  return values[index];
}

double average_us(const std::vector<std::int64_t>& values)
{
  if (values.empty())
  {
    return 0.0;
  }
  const long double sum = std::accumulate(values.begin(), values.end(), static_cast<long double>(0));
  return static_cast<double>(sum / static_cast<long double>(values.size()));
}

double throughput_ops_per_sec(int successes, Ns elapsed)
{
  const auto elapsed_ns = elapsed.count();
  if (elapsed_ns <= 0 || successes <= 0)
  {
    return 0.0;
  }
  return static_cast<double>(successes) * 1'000'000'000.0 / static_cast<double>(elapsed_ns);
}

std::string make_write_command(int index)
{
  return "SET benchkey" + std::to_string(index) + " value" + std::to_string(index);
}

std::string make_read_command(int index, int key_count)
{
  const int key = ((index - 1) % key_count) + 1;
  return "GET benchkey" + std::to_string(key);
}

PhaseMetrics run_phase(const std::string& name,
    int total_ops,
    int concurrency,
    int rpc_timeout_ms,
    const std::shared_ptr<grpc::Channel>& channel,
    bool write_phase,
    int write_key_count)
{
  struct WorkerResult
  {
    int failures = 0;
    std::vector<std::int64_t> latencies_us;
  };

  PhaseMetrics metrics;
  metrics.name = name;
  metrics.total_ops = total_ops;

  const int worker_count = std::max(1, concurrency);
  const int per_worker = (total_ops + worker_count - 1) / worker_count;

  std::vector<WorkerResult> worker_results(worker_count);
  std::vector<std::thread> workers;
  workers.reserve(worker_count);

  const auto start = Clock::now();
  for (int worker_index = 0; worker_index < worker_count; ++worker_index)
  {
    const int begin = worker_index * per_worker + 1;
    if (begin > total_ops)
    {
      break;
    }
    const int end = std::min(total_ops, (worker_index + 1) * per_worker);

    workers.emplace_back([&, worker_index, begin, end]() {
      auto& out = worker_results[worker_index];
      out.latencies_us.reserve(std::max(0, end - begin + 1));

      auto stub = zest::api::v1::RaftCommandService::NewStub(channel);
      const std::string client_id = "bench-w" + std::to_string(worker_index + 1);

      for (int i = begin; i <= end; ++i)
      {
        const std::string command = write_phase
            ? make_write_command(i)
            : make_read_command(i, write_key_count);

        const auto call_start = Clock::now();
        bool ok = false;
        for (int attempt = 0; attempt < 3; ++attempt)
        {
          grpc::ClientContext context;
          context.set_deadline(std::chrono::system_clock::now()
              + std::chrono::milliseconds(std::max(50, rpc_timeout_ms + 50)));

          zest::api::v1::ExecuteRequest request;
          request.set_command(command);
          request.set_timeout_ms(static_cast<std::uint32_t>(std::max(1, rpc_timeout_ms)));
          request.set_client_id(client_id);
          request.set_seq_num(static_cast<std::uint64_t>(i));

          zest::ClientResponse response;
          const grpc::Status status = stub->Execute(&context, request, &response);
          if (status.ok() && response.ok())
          {
            ok = true;
            break;
          }
          std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }

        const auto call_end = Clock::now();
        out.latencies_us.push_back(
            std::chrono::duration_cast<Us>(call_end - call_start).count());
        if (!ok)
        {
          ++out.failures;
        }
      }
    });
  }

  for (auto& worker : workers)
  {
    worker.join();
  }

  const auto end = Clock::now();
  metrics.elapsed = std::chrono::duration_cast<Ns>(end - start);

  for (const auto& result : worker_results)
  {
    metrics.failures += result.failures;
    metrics.latencies_us.insert(metrics.latencies_us.end(),
        result.latencies_us.begin(), result.latencies_us.end());
  }

  return metrics;
}

bool wait_for_cluster_ready(const std::vector<ChildProcess>& processes,
    const GrpcClient& client,
    int rpc_timeout_ms,
    int startup_timeout_ms)
{
  const auto deadline = Clock::now() + std::chrono::milliseconds(startup_timeout_ms);
  while (Clock::now() < deadline)
  {
    for (const auto& proc : processes)
    {
      if (!is_process_alive(proc.pid))
      {
        return false;
      }
    }

    if (client.health(500)
        && client.execute_with_retry("SET benchwarmup ready", rpc_timeout_ms, "bench-ready", 1)
        && client.execute_with_retry("GET benchwarmup", rpc_timeout_ms, "bench-ready", 2))
    {
      return true;
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(250));
  }

  return false;
}

} // namespace

int main(int argc, char** argv)
{
  Options options;
  std::string parse_error;
  if (!parse_args(argc, argv, options, parse_error))
  {
    std::cerr << parse_error << "\n";
    print_usage(argv[0]);
    return 1;
  }

  const std::string build_dir = [&]() {
    const std::string env_build = read_env_or_empty("BUILD_DIR");
    if (!env_build.empty())
    {
      return env_build;
    }
    return (std::filesystem::current_path() / "build").string();
  }();

  if (options.node_bin.empty())
  {
    const std::string env_node = read_env_or_empty("NODE_BIN");
    options.node_bin = env_node.empty()
        ? (std::filesystem::path(build_dir) / "zest_node").string()
        : env_node;
  }
  if (options.grpc_bin.empty())
  {
    const std::string env_grpc = read_env_or_empty("GRPC_BIN");
    options.grpc_bin = env_grpc.empty()
        ? (std::filesystem::path(build_dir) / "zest_grpc").string()
        : env_grpc;
  }

  if (!is_executable_file(options.node_bin))
  {
    std::cerr << "Missing executable: " << options.node_bin << "\n";
    return 1;
  }
  if (!is_executable_file(options.grpc_bin))
  {
    std::cerr << "Missing executable: " << options.grpc_bin << "\n";
    return 1;
  }

  bool delete_run_dir = false;
  if (options.run_dir.empty())
  {
    auto temp_dir = make_temp_dir();
    if (!temp_dir.has_value())
    {
      std::cerr << "Failed to create temporary run directory\n";
      return 1;
    }
    options.run_dir = *temp_dir;
    delete_run_dir = !options.keep_artifacts;
  }
  else
  {
    std::error_code ec;
    std::filesystem::create_directories(options.run_dir, ec);
    if (ec)
    {
      std::cerr << "Failed to create run directory: " << options.run_dir << "\n";
      return 1;
    }
    delete_run_dir = !options.keep_artifacts;
  }

  std::cout << "Run directory: " << options.run_dir << "\n";

  const int node1_port = options.base_port;
  const int node2_port = options.base_port + 1;
  const int node3_port = options.base_port + 2;

  std::vector<ChildProcess> processes;
  processes.reserve(4);

  auto cleanup = [&]() {
    stop_processes(processes);
    if (delete_run_dir)
    {
      std::error_code ec;
      std::filesystem::remove_all(options.run_dir, ec);
    }
    else
    {
      std::cout << "Artifacts kept in: " << options.run_dir << "\n";
    }
  };

  std::string launch_error;
  {
    ChildProcess node1;
    if (!launch_child(options.node_bin,
            { "node1", std::to_string(node1_port),
                "node2@127.0.0.1:" + std::to_string(node2_port)
                    + ",node3@127.0.0.1:" + std::to_string(node3_port) },
            options.run_dir,
            (std::filesystem::path(options.run_dir) / "node1.log").string(),
            true,
            node1,
            launch_error))
    {
      std::cerr << launch_error << "\n";
      cleanup();
      return 1;
    }
    processes.push_back(node1);

    ChildProcess node2;
    if (!launch_child(options.node_bin,
            { "node2", std::to_string(node2_port),
                "node1@127.0.0.1:" + std::to_string(node1_port)
                    + ",node3@127.0.0.1:" + std::to_string(node3_port) },
            options.run_dir,
            (std::filesystem::path(options.run_dir) / "node2.log").string(),
            true,
            node2,
            launch_error))
    {
      std::cerr << launch_error << "\n";
      cleanup();
      return 1;
    }
    processes.push_back(node2);

    ChildProcess node3;
    if (!launch_child(options.node_bin,
            { "node3", std::to_string(node3_port),
                "node1@127.0.0.1:" + std::to_string(node1_port)
                    + ",node2@127.0.0.1:" + std::to_string(node2_port) },
            options.run_dir,
            (std::filesystem::path(options.run_dir) / "node3.log").string(),
            true,
            node3,
            launch_error))
    {
      std::cerr << launch_error << "\n";
      cleanup();
      return 1;
    }
    processes.push_back(node3);

    ChildProcess grpc;
    if (!launch_child(options.grpc_bin,
            { "127.0.0.1:" + std::to_string(options.grpc_port), "127.0.0.1",
                std::to_string(node1_port), "node1",
                std::to_string(options.rpc_timeout_ms) },
            options.run_dir,
            (std::filesystem::path(options.run_dir) / "grpc.log").string(),
            false,
            grpc,
            launch_error))
    {
      std::cerr << launch_error << "\n";
      cleanup();
      return 1;
    }
    processes.push_back(grpc);
  }

  std::cout << "Launching 3-node cluster on ports " << node1_port << ", "
            << node2_port << ", " << node3_port << " and gRPC "
            << options.grpc_port << "\n";

  const std::string target = "127.0.0.1:" + std::to_string(options.grpc_port);
  auto channel = grpc::CreateChannel(target, grpc::InsecureChannelCredentials());
  GrpcClient client(channel);

  if (!wait_for_cluster_ready(processes, client, options.rpc_timeout_ms,
          options.startup_timeout_ms))
  {
    std::cerr << "Cluster did not become ready. Check logs in: "
              << options.run_dir << "\n";
    cleanup();
    return 1;
  }

  std::cout << "Cluster ready. Running write phase (" << options.write_ops
            << " ops, concurrency " << options.concurrency << ")...\n";
  PhaseMetrics write = run_phase("Write", options.write_ops, options.concurrency,
      options.rpc_timeout_ms, channel, true, options.write_ops);

  std::cout << "Running read phase (" << options.read_ops
            << " ops, concurrency " << options.concurrency << ")...\n";
  PhaseMetrics read = run_phase("Read", options.read_ops, options.concurrency,
      options.rpc_timeout_ms, channel, false, options.write_ops);

  std::vector<std::int64_t> combined_latencies = write.latencies_us;
  combined_latencies.insert(combined_latencies.end(),
      read.latencies_us.begin(), read.latencies_us.end());

  const int write_success = write.total_ops - write.failures;
  const int read_success = read.total_ops - read.failures;

  const double write_tput = throughput_ops_per_sec(write_success, write.elapsed);
  const double read_tput = throughput_ops_per_sec(read_success, read.elapsed);
  const double write_avg_us = average_us(write.latencies_us);
  const double read_avg_us = average_us(read.latencies_us);
  const std::int64_t write_p99_us = percentile_99_us(write.latencies_us);
  const std::int64_t read_p99_us = percentile_99_us(read.latencies_us);
  const std::int64_t overall_p99_us = percentile_99_us(combined_latencies);

  const double write_seconds
      = static_cast<double>(write.elapsed.count()) / 1'000'000'000.0;
  const double read_seconds
      = static_cast<double>(read.elapsed.count()) / 1'000'000'000.0;

  std::cout << "\nBenchmark Summary\n";
  std::cout << std::left << std::setw(8) << "Phase"
            << " | " << std::setw(9) << "Success"
            << " | " << std::setw(9) << "Failures"
            << " | " << std::setw(12) << "Throughput"
            << " | " << std::setw(10) << "Avg Lat"
            << " | " << std::setw(10) << "P99 Lat"
            << "\n";

  std::cout << std::fixed << std::setprecision(2);
  std::cout << std::left << std::setw(8) << "Write"
            << " | " << std::setw(9) << write_success
            << " | " << std::setw(9) << write.failures
            << " | " << std::setw(10) << write_tput << " ops/s"
            << " | " << std::setw(7) << write_avg_us << " us"
            << " | " << std::setw(7) << write_p99_us << " us"
            << "\n";
  std::cout << std::left << std::setw(8) << "Read"
            << " | " << std::setw(9) << read_success
            << " | " << std::setw(9) << read.failures
            << " | " << std::setw(10) << read_tput << " ops/s"
            << " | " << std::setw(7) << read_avg_us << " us"
            << " | " << std::setw(7) << read_p99_us << " us"
            << "\n";
  std::cout << "Overall p99 latency: " << overall_p99_us << " us\n";
  std::cout << "Write phase time: " << std::setprecision(3) << write_seconds
            << "s\n";
  std::cout << "Read phase time:  " << std::setprecision(3) << read_seconds
            << "s\n";
  std::cout << "Logs and state files are in: " << options.run_dir << "\n";

  cleanup();
  google::protobuf::ShutdownProtobufLibrary();
  return 0;
}
