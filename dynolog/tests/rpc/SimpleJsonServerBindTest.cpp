/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include <arpa/inet.h>
#include <fcntl.h>
#include <gtest/gtest.h>
#include <netinet/in.h>
#include <nlohmann/json.hpp>
#include <sys/socket.h>
#include <unistd.h>
#include <cstring>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include "dynolog/src/LibkinetoTypes.h"
#include "dynolog/src/rpc/SimpleJsonServer.h"
#include "dynolog/src/rpc/SimpleJsonServerInl.h"
#include "dynolog/tests/rpc/SimpleJsonClientTest.h"

namespace dynolog {
namespace {

using json = nlohmann::json;

struct StubServiceHandler {
  int getStatus() {
    return 1;
  }
  std::string getVersion() {
    return "0.0.0";
  }
  GpuProfilerResult setKinetOnDemandRequest(
      int /* job_id */,
      const std::set<int>& /* pids */,
      const std::string& /* config */,
      int /* limit */) {
    return {};
  }
  bool dcgmProfPause(int /* duration_s */) {
    return false;
  }
  bool dcgmProfResume() {
    return false;
  }
};

class BoundServer : public SimpleJsonServer<StubServiceHandler> {
 public:
  explicit BoundServer(const std::string& address, int port = 0)
      : SimpleJsonServer(
            std::make_shared<StubServiceHandler>(),
            port,
            address) {}

  int socketFd() const {
    return sock_fd_;
  }

  struct in6_addr boundAddress() const {
    struct sockaddr_in6 addr{};
    socklen_t len = sizeof(addr);
    EXPECT_EQ(::getsockname(sock_fd_, (struct sockaddr*)&addr, &len), 0);
    return addr.sin6_addr;
  }
};

// RFC 3849 documentation prefix, never assigned to a host.
constexpr const char* kUnassignedAddress = "2001:db8::1";

bool isOpen(int fd) {
  return ::fcntl(fd, F_GETFD) != -1;
}

struct in6_addr toIn6(const char* address) {
  struct in6_addr out{};
  EXPECT_EQ(inet_pton(AF_INET6, address, &out), 1);
  return out;
}

bool sameAddress(const struct in6_addr& a, const struct in6_addr& b) {
  return std::memcmp(&a, &b, sizeof(a)) == 0;
}

void expectParsesTo(const char* address, const struct in6_addr& expected) {
  const auto parsed = parseRpcBindAddress(address);
  ASSERT_TRUE(parsed.has_value()) << address;
  EXPECT_TRUE(sameAddress(*parsed, expected)) << address;
}

// Connects with a socket of the address's own family.
bool canConnect(const char* address, int port) {
  struct sockaddr_storage addr{};
  socklen_t len = 0;
  auto* v4 = reinterpret_cast<struct sockaddr_in*>(&addr);
  auto* v6 = reinterpret_cast<struct sockaddr_in6*>(&addr);
  if (inet_pton(AF_INET, address, &v4->sin_addr) == 1) {
    v4->sin_family = AF_INET;
    v4->sin_port = htons(port);
    len = sizeof(*v4);
  } else if (inet_pton(AF_INET6, address, &v6->sin6_addr) == 1) {
    v6->sin6_family = AF_INET6;
    v6->sin6_port = htons(port);
    len = sizeof(*v6);
  } else {
    ADD_FAILURE() << "not an IP literal: " << address;
    return false;
  }
  const int fd = ::socket(addr.ss_family, SOCK_STREAM, 0);
  const bool connected =
      ::connect(fd, reinterpret_cast<struct sockaddr*>(&addr), len) == 0;
  ::close(fd);
  return connected;
}

} // namespace

TEST(RpcBindAddressTest, ParsesLiterals) {
  expectParsesTo("", in6addr_any);
  expectParsesTo("::1", in6addr_loopback);
  expectParsesTo("127.0.0.1", toIn6("::ffff:127.0.0.1"));
}

TEST(RpcBindAddressTest, RejectsNonLiterals) {
  EXPECT_FALSE(parseRpcBindAddress("localhost").has_value());
  EXPECT_FALSE(parseRpcBindAddress("[::1]").has_value());
  EXPECT_FALSE(parseRpcBindAddress("127.0.0.1:1778").has_value());
  EXPECT_FALSE(parseRpcBindAddress("fe80::1%eth0").has_value());
}

TEST(RpcBindAddressTest, InvalidAddressDoesNotListen) {
  EXPECT_FALSE(BoundServer("localhost").initSuccessful());
}

TEST(RpcBindAddressTest, DefaultListensOnAllAddresses) {
  BoundServer server("");
  ASSERT_TRUE(server.initSuccessful());
  EXPECT_TRUE(sameAddress(server.boundAddress(), in6addr_any));
  EXPECT_TRUE(canConnect("::1", server.getPort()));
}

TEST(RpcBindAddressTest, Ipv6LoopbackServesOnlyIpv6Loopback) {
  BoundServer server("::1");
  ASSERT_TRUE(server.initSuccessful());
  EXPECT_TRUE(sameAddress(server.boundAddress(), in6addr_loopback));

  std::thread serve([&server]() { server.processOne(); });
  SimpleJsonServerClient client("::1", server.getPort());
  ASSERT_TRUE(client.initSuccessful());
  const auto response = client.invoke_rpc(json{{"fn", "getStatus"}}.dump());
  serve.join();
  ASSERT_TRUE(response.has_value());
  EXPECT_EQ(json::parse(*response)["status"], 1);

  EXPECT_FALSE(canConnect("127.0.0.1", server.getPort()));
}

TEST(RpcBindAddressTest, Ipv4LoopbackServesOnlyIpv4Loopback) {
  BoundServer server("127.0.0.1");
  ASSERT_TRUE(server.initSuccessful());
  EXPECT_TRUE(sameAddress(server.boundAddress(), toIn6("::ffff:127.0.0.1")));

  EXPECT_TRUE(canConnect("127.0.0.1", server.getPort()));
  EXPECT_FALSE(canConnect("::1", server.getPort()));
}

TEST(RpcBindAddressTest, BindFailureResetsSocket) {
  BoundServer server(kUnassignedAddress);
  EXPECT_FALSE(server.initSuccessful());
  EXPECT_EQ(server.socketFd(), -1);
}

TEST(RpcBindAddressTest, PortInUseResetsSocket) {
  BoundServer first("::1");
  ASSERT_TRUE(first.initSuccessful());

  BoundServer second("::1", first.getPort());
  EXPECT_FALSE(second.initSuccessful());
  EXPECT_EQ(second.socketFd(), -1);
}

TEST(RpcBindAddressTest, BindFailureDestructorLeavesReusedFdOpen) {
  auto server = std::make_unique<BoundServer>(kUnassignedAddress);
  ASSERT_FALSE(server->initSuccessful());
  // The lowest free descriptor is the one the failed bind closed.
  const int reused = ::socket(AF_INET6, SOCK_STREAM, 0);
  ASSERT_NE(reused, -1);

  server.reset();

  EXPECT_TRUE(isOpen(reused));
  ::close(reused);
}

} // namespace dynolog
