/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#pragma once

#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>

namespace dynolog::k8s {

// Device-to-pod attribution returned by the kubelet pod-resources API.
// Device IDs are opaque; see findGpuPod() for how GPUs are joined to them.
struct PodInfo {
  std::string pod_namespace;
  std::string pod_name;
  std::string container_name;
};

// Returns the pod owning a GPU, or nullptr. Device plugins advertise a GPU
// either by its UUID (DCGM_FI_DEV_UUID) or by its device node name
// nvidia<minor> (DCGM_FI_DEV_MINOR_NUMBER); both forms are tried.
const PodInfo* findGpuPod(
    const std::unordered_map<std::string, PodInfo>& gpuPods,
    const std::string& gpuUuid,
    std::optional<int64_t> minorNumber);

// Owners from one pod-resources List() call.
struct GpuPodAssignments {
  // Device-plugin device ID -> owner.
  std::unordered_map<std::string, PodInfo> byDeviceId;
  // DRA (pool, device) -> owner.
  std::map<std::pair<std::string, std::string>, PodInfo> byDraDevice;
};

// Thin gRPC client for the kubelet pod-resources List RPC over a unix
// domain socket (default /var/lib/kubelet/pod-resources/kubelet.sock).
//
// listGpuAssignments() issues one List() RPC and walks per-pod/per-container
// assignments. Device-plugin devices are kept when their resource_name is in
// the comma-separated resourceNames allowlist (default "nvidia.com/gpu"); DRA
// claim devices are kept when their driver equals draDriverName (one driver
// name, matched verbatim; default empty: none). Empty IDs and incomplete
// pod identities are ignored. A device-plugin device claimed by different
// containers, or a DRA device claimed by different pods, is omitted; a DRA
// claim shared by containers of one pod keeps its first container. Returns
// empty maps on RPC failure (logged).
// listGpuPods() returns only the device-plugin assignments.
//
// Thread-safe: RPCs use a snapshot of the stub under a mutex.
class PodResourcesClient {
 public:
  explicit PodResourcesClient(
      std::string socketPath,
      const std::string& resourceNames = "nvidia.com/gpu",
      const std::string& draDriverName = "",
      std::chrono::milliseconds rpcTimeout = std::chrono::milliseconds(2000));
  ~PodResourcesClient();

  PodResourcesClient(const PodResourcesClient&) = delete;
  PodResourcesClient& operator=(const PodResourcesClient&) = delete;
  PodResourcesClient(PodResourcesClient&&) = delete;
  PodResourcesClient& operator=(PodResourcesClient&&) = delete;

  GpuPodAssignments listGpuAssignments();
  std::unordered_map<std::string, PodInfo> listGpuPods();

 private:
  // PIMPL keeps gRPC headers out of the public interface.
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace dynolog::k8s
