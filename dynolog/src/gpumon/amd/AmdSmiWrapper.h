/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#pragma once

#include <cstdint>
#include <limits>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "amd_smi/amdsmi.h" // @manual=fbsource//third-party/rocm:amd_smi-lazy

namespace dynolog {
namespace gpumon {

using AmdSmiNodeId = uint32_t;

struct AmdSmiMetrics {
  uint64_t kfd_id = std::numeric_limits<uint64_t>::max();
  uint32_t oam_id = std::numeric_limits<uint32_t>::max();
  uint32_t partition_id = std::numeric_limits<uint32_t>::max();
  uint32_t node_id = std::numeric_limits<uint32_t>::max();
  int gpu_util_percent = -1;
};

// Thread-safe wrapper around the AMD SMI library. All methods throw
// std::runtime_error on failure.
class AmdSmiWrapper {
 public:
  virtual ~AmdSmiWrapper() = default;
  // Idempotent; subsequent calls after a successful init are no-ops.
  void init();
  bool isInitialized() const;
  // Model name of the first GPU found; all GPUs on a host are assumed to be
  // the same model.
  virtual std::string getModelName() const;
  // Metrics for every logical device (partition), keyed by KFD node id.
  std::map<AmdSmiNodeId, AmdSmiMetrics> getMetrics() const;

 protected:
  std::vector<amdsmi_socket_handle> getSocketHandles_() const;
  std::vector<amdsmi_processor_handle> getProcessorHandles_(
      amdsmi_socket_handle socketHandle) const;
  std::map<AmdSmiNodeId, AmdSmiMetrics> getMetricsFromSocket_(
      amdsmi_socket_handle socketHandle) const;
  std::string getModelNameFromSocket_(amdsmi_socket_handle socketHandle) const;

  bool initialized_ = false;
  // amdsmi calls are serialized through this lock
  mutable std::mutex amdsmiMutex_;
};

} // namespace gpumon
} // namespace dynolog
