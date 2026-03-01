class Zest < Formula
  desc "Small, fast C++20, in-memory data store for distributed systems with Raft consensus."
  homepage "https://github.com/prithivskr/zest"
  license "MIT"
  head "https://github.com/prithivskr/zest.git", branch: "main"

  depends_on "cmake" => :build
  depends_on "grpc"
  depends_on "protobuf"

  def install
    system "cmake", "-S", ".", "-B", "build",
      *std_cmake_args,
      "-DBUILD_TESTING=OFF"
    system "cmake", "--build", "build"
    system "cmake", "--install", "build"
  end

  test do
    assert_match "Usage:", shell_output("#{bin}/zest_node 2>&1", 1)
    assert_match "Usage:", shell_output("#{bin}/zest_grpc 2>&1", 1)
  end
end
