/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#pragma once

#include <netinet/in.h>
#include <atomic>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include "dynolog/src/ServiceHandler.h"

namespace dynolog {

// Parses an IPv6 or IPv4 literal (no hostname or IPv6 zone id); an IPv4
// address maps to ::ffff:a.b.c.d. Empty means all addresses (in6addr_any).
std::optional<struct in6_addr> parseRpcBindAddress(const std::string& address);

// This is a simple service built using UNIX Sockets
// with remote procedure calls implemented via JSON string.

class SimpleJsonServerBase {
 public:
  // bindAddress is an IPv6 or IPv4 literal; empty listens on all addresses.
  explicit SimpleJsonServerBase(int port, std::string bindAddress = "");

  virtual ~SimpleJsonServerBase();

  int getPort() const {
    return port_;
  }

  bool initSuccessful() const {
    return initSuccess_;
  }
  // spin up a new thread to process requets
  void run();

  void stop() {
    run_ = false;
    thread_->join();
  }

  // synchronously processes a request
  void processOne() noexcept;

 protected:
  void initSocket();

  // process requests in a loop
  void loop() noexcept;

  // implement processing of request using the handler
  virtual std::string processOneImpl(const std::string& /* request_str */) {
    return "";
  }

  int port_;
  std::string bindAddress_;
  int sock_fd_{-1};
  bool initSuccess_{false};

  std::atomic<bool> run_{true};
  std::unique_ptr<std::thread> thread_;
};

} // namespace dynolog
