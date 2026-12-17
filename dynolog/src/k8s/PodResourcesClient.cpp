/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include "dynolog/src/k8s/PodResourcesClient.h"

#include <glog/logging.h>
#include <grpcpp/channel.h>
#include <grpcpp/client_context.h>
#include <grpcpp/create_channel.h>
#include <grpcpp/security/credentials.h>

#include <atomic>
#include <mutex>
#include <set>
#include <sstream>
#include <utility>

#include "dynolog/src/k8s/kubelet_podresources/api.grpc.pb.h"

namespace dynolog::k8s {
namespace {

std::set<std::string> parseResourceNames(const std::string& resourceNames) {
  std::set<std::string> result;
  std::istringstream input(resourceNames);
  for (std::string name; std::getline(input, name, ',');) {
    const auto first = name.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
      continue;
    }
    const auto last = name.find_last_not_of(" \t\r\n");
    result.insert(name.substr(first, last - first + 1));
  }
  return result;
}

std::string describeDevice(const std::string& deviceId) {
  return deviceId;
}

std::string describeDevice(const std::pair<std::string, std::string>& device) {
  std::string description = device.first;
  description += '/';
  description += device.second;
  return description;
}

// Device-plugin devices belong to one container. A DRA claim belongs to the
// pod, and the kubelet reports it under every container that references it.
enum class OwnerScope { kContainer, kPod };

// Records owner for a device. A device claimed by two different owners is
// ambiguous and dropped for the rest of this List() reply. With
// OwnerScope::kPod, containers of the same pod are one owner, and the first
// reported container is kept.
template <typename Key, typename Map>
void addAssignment(
    const Key& deviceId,
    const PodInfo& owner,
    Map& result,
    std::set<Key>& ambiguousIds,
    OwnerScope scope = OwnerScope::kContainer) {
  if (owner.pod_namespace.empty() || owner.pod_name.empty() ||
      owner.container_name.empty() || ambiguousIds.count(deviceId) != 0) {
    return;
  }
  const auto [it, inserted] = result.emplace(deviceId, owner);
  const bool samePod = it->second.pod_namespace == owner.pod_namespace &&
      it->second.pod_name == owner.pod_name;
  if (inserted ||
      (samePod &&
       (scope == OwnerScope::kPod ||
        it->second.container_name == owner.container_name))) {
    return;
  }
  result.erase(it);
  ambiguousIds.insert(deviceId);
  LOG_EVERY_N(WARNING, 100)
      << "PodResourcesClient: ambiguous owner for device "
      << describeDevice(deviceId) << "; skipping attribution";
}

} // namespace

const PodInfo* findGpuPod(
    const std::unordered_map<std::string, PodInfo>& gpuPods,
    const std::string& gpuUuid,
    std::optional<int64_t> minorNumber) {
  const auto find = [&gpuPods](const std::string& deviceId) -> const PodInfo* {
    const auto it = gpuPods.find(deviceId);
    return it == gpuPods.end() ? nullptr : &it->second;
  };
  if (!gpuUuid.empty()) {
    if (const auto* pod = find(gpuUuid)) {
      return pod;
    }
  }
  if (minorNumber.has_value()) {
    return find("nvidia" + std::to_string(*minorNumber));
  }
  return nullptr;
}

struct PodResourcesClient::Impl {
  // Build a fresh channel + stub. Pure-local work; safe to call without
  // holding mu_, then swap into place under the lock.
  static std::pair<
      std::shared_ptr<grpc::Channel>,
      std::shared_ptr<v1::PodResourcesLister::Stub>>
  buildChannelAndStub(const std::string& socketPath) {
    // pod-resources socket is unauthenticated AF_UNIX — InsecureChannel.
    auto channel = grpc::CreateChannel(
        "unix://" + socketPath, grpc::InsecureChannelCredentials());
    std::shared_ptr<v1::PodResourcesLister::Stub> stub =
        v1::PodResourcesLister::NewStub(channel);
    return {std::move(channel), std::move(stub)};
  }

  // Determine whether an RPC failure status warrants tearing down and
  // rebuilding the gRPC channel. gRPC's own backoff/keepalive normally
  // handles transient deadlines and busy peers; only force a reconnect
  // when the channel itself looks broken (UNAVAILABLE / UNKNOWN), or
  // after several consecutive failures of any kind.
  bool shouldReconnect(grpc::StatusCode code) {
    if (code == grpc::StatusCode::UNAVAILABLE ||
        code == grpc::StatusCode::UNKNOWN) {
      return true;
    }
    return ++consecutive_failures_ >= 3;
  }

  Impl(
      std::string socketPath,
      const std::string& resourceNames,
      const std::string& draDriverName,
      std::chrono::milliseconds rpcTimeout)
      : socketPath_(std::move(socketPath)),
        resourceNames_(parseResourceNames(resourceNames)),
        draDriverName_(draDriverName),
        rpcTimeout_(rpcTimeout) {
    if (resourceNames_.empty() && draDriverName_.empty()) {
      LOG(WARNING) << "PodResourcesClient: empty device resource allowlist "
                      "and DRA driver; pod attribution is disabled";
    }
    auto [ch, st] = buildChannelAndStub(socketPath_);
    channel_ = std::move(ch);
    stub_ = std::move(st);
    LOG(INFO) << "PodResourcesClient: connected to unix://" << socketPath_;
  }

  GpuPodAssignments listGpuAssignments() {
    GpuPodAssignments result;

    // Snapshot the stub under the lock; do the RPC unlocked. Avoids
    // serializing concurrent callers behind one in-flight List(). Using
    // a shared_ptr keeps the snapshotted stub alive until the in-flight
    // RPC completes, even if a concurrent caller swaps stub_ in a
    // reconnect.
    std::shared_ptr<v1::PodResourcesLister::Stub> stub;
    {
      std::lock_guard<std::mutex> lock(mu_);
      stub = stub_;
    }
    if (stub == nullptr) {
      LOG(ERROR) << "PodResourcesClient: stub is null";
      return result;
    }

    grpc::ClientContext ctx;
    ctx.set_deadline(std::chrono::system_clock::now() + rpcTimeout_);

    v1::ListPodResourcesRequest req;
    v1::ListPodResourcesResponse resp;

    auto status = stub->List(&ctx, req, &resp);
    if (!status.ok()) {
      LOG(WARNING) << "PodResourcesClient: List() RPC failed: "
                   << status.error_code() << " " << status.error_message();
      if (shouldReconnect(status.error_code())) {
        // Build the new channel + stub WITHOUT holding mu_ (DNS / channel
        // creation can be slow); then swap atomically.
        auto [ch, st] = buildChannelAndStub(socketPath_);
        std::lock_guard<std::mutex> lock(mu_);
        channel_ = std::move(ch);
        stub_ = std::move(st);
        consecutive_failures_ = 0;
        LOG(INFO) << "PodResourcesClient: reconnected to unix://"
                  << socketPath_;
      }
      return result;
    }
    consecutive_failures_ = 0;

    std::set<std::string> ambiguousIds;
    std::set<std::pair<std::string, std::string>> ambiguousDraDevices;
    for (const auto& pod : resp.pod_resources()) {
      for (const auto& container : pod.containers()) {
        const PodInfo owner{
            .pod_namespace = pod.namespace_(),
            .pod_name = pod.name(),
            .container_name = container.name(),
        };
        addDeviceAssignments(container, owner, result, ambiguousIds);
        addDraAssignments(container, owner, result, ambiguousDraDevices);
      }
    }
    VLOG(1) << "PodResourcesClient: List() returned "
            << resp.pod_resources_size() << " pods, "
            << result.byDeviceId.size() << " device and "
            << result.byDraDevice.size()
            << " DRA unambiguous device assignments";
    return result;
  }

  void addDeviceAssignments(
      const v1::ContainerResources& container,
      const PodInfo& owner,
      GpuPodAssignments& result,
      std::set<std::string>& ambiguousIds) const {
    for (const auto& dev : container.devices()) {
      if (resourceNames_.count(dev.resource_name()) == 0) {
        continue;
      }
      for (const auto& deviceId : dev.device_ids()) {
        if (!deviceId.empty()) {
          addAssignment(deviceId, owner, result.byDeviceId, ambiguousIds);
        }
      }
    }
  }

  void addDraAssignments(
      const v1::ContainerResources& container,
      const PodInfo& owner,
      GpuPodAssignments& result,
      std::set<std::pair<std::string, std::string>>& ambiguousDevices) const {
    for (const auto& dynamic : container.dynamic_resources()) {
      for (const auto& claim : dynamic.claim_resources()) {
        if (draDriverName_.empty() || claim.driver_name() != draDriverName_ ||
            claim.pool_name().empty() || claim.device_name().empty()) {
          continue;
        }
        addAssignment(
            std::make_pair(claim.pool_name(), claim.device_name()),
            owner,
            result.byDraDevice,
            ambiguousDevices,
            OwnerScope::kPod);
      }
    }
  }

  const std::string socketPath_;
  const std::set<std::string> resourceNames_;
  const std::string draDriverName_;
  const std::chrono::milliseconds rpcTimeout_;
  std::mutex mu_;
  // Reconnect bookkeeping — atomic so it's safe to read/increment outside
  // the channel-swap critical section.
  std::atomic<int> consecutive_failures_{0};
  std::shared_ptr<grpc::Channel> channel_;
  std::shared_ptr<v1::PodResourcesLister::Stub> stub_;
};

PodResourcesClient::PodResourcesClient(
    std::string socketPath,
    const std::string& resourceNames,
    const std::string& draDriverName,
    std::chrono::milliseconds rpcTimeout)
    : impl_(
          std::make_unique<Impl>(
              std::move(socketPath),
              resourceNames,
              draDriverName,
              rpcTimeout)) {}

PodResourcesClient::~PodResourcesClient() = default;

GpuPodAssignments PodResourcesClient::listGpuAssignments() {
  return impl_->listGpuAssignments();
}

std::unordered_map<std::string, PodInfo> PodResourcesClient::listGpuPods() {
  return impl_->listGpuAssignments().byDeviceId;
}

} // namespace dynolog::k8s
