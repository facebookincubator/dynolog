/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include "dynolog/src/gpumon/amd/AmdSmiWrapper.h"

#include <glog/logging.h>
#include <algorithm>
#include <cstring>
#include <stdexcept>

#include "dynolog/src/gpumon/amd/AmdSmiErrorLogging.h"

DEFINE_bool(
    amdsmi_verbose_errors,
    false,
    "Log AMD SMI API failures and invalid metric data, including best-effort reads.");

namespace dynolog {
namespace gpumon {

namespace detail {

bool checkAmdSmiStatus(
    amdsmi_status_t status,
    const char* apiName,
    AmdSmiStatusDecoder decoder) {
  if (status == AMDSMI_STATUS_SUCCESS) {
    return true;
  }
  if (FLAGS_amdsmi_verbose_errors) {
    std::string description;
    try {
      const char* statusString = nullptr;
      const auto decodeStatus = decoder != nullptr
          ? decoder(status, &statusString)
          : amdsmi_status_code_to_string(status, &statusString);
      if (decodeStatus == AMDSMI_STATUS_SUCCESS && statusString != nullptr) {
        description = statusString;
      }
    } catch (const std::exception& e) {
      description = std::string("status description unavailable: ") + e.what();
    }
    LOG(WARNING) << "AMD SMI: " << apiName << "() failed with status "
                 << static_cast<int>(status)
                 << (description.empty() ? "" : ": " + description);
  }
  return false;
}

void logAmdSmiDiagnostic(const char* operation, const std::string& message) {
  if (FLAGS_amdsmi_verbose_errors) {
    LOG(WARNING) << "AMD SMI: " << operation << ": " << message;
  }
}

} // namespace detail

namespace {

void checkStatus(amdsmi_status_t status, const char* apiName) {
  if (!detail::checkAmdSmiStatus(status, apiName)) {
    throw std::runtime_error(
        std::string(apiName) + "() failed with status " +
        std::to_string(static_cast<int>(status)));
  }
}

constexpr int64_t kMissing = -1;
constexpr int64_t kMicroPerUnit = 1000000;

// amd-smi reports an unavailable unsigned field as its type's max.
template <typename T>
int64_t missingIfSentinel(T value) {
  return value == std::numeric_limits<T>::max() ? kMissing
                                                : static_cast<int64_t>(value);
}

// amd-smi documents max_pcie_speed in GT/s, but some versions report MT/s.
int64_t normalizePcieSpeedMts(int64_t speed) {
  return speed > 0 && speed < 1000 ? speed * 1000 : speed;
}

// Average of the valid per-XCC gfx_busy_inst of each XCP, keyed by XCP index.
std::map<size_t, int> getPerXcpGfxBusyInst(
    const amdsmi_gpu_metrics_t& gpuMetrics,
    size_t numPartitions) {
  std::map<size_t, int> res;
  for (size_t xcp = 0; xcp < numPartitions; xcp++) {
    int numXcc = 0, accUtil = 0;
    for (auto xcc = 0; xcc < AMDSMI_MAX_NUM_XCC; xcc++) {
      if (gpuMetrics.xcp_stats[xcp].gfx_busy_inst[xcc] !=
          std::numeric_limits<uint32_t>::max()) {
        numXcc++;
        accUtil += gpuMetrics.xcp_stats[xcp].gfx_busy_inst[xcc];
      }
    }
    if (numXcc > 0) {
      res[xcp] = accUtil / numXcc;
    }
  }
  return res;
}

// The physical-device readers below are best effort: a metric amd-smi cannot
// report stays at -1 instead of failing the whole collection.
void readVram(amdsmi_processor_handle handle, AmdSmiMetrics& metrics) {
  uint64_t total = 0;
  if (detail::checkAmdSmiStatus(
          amdsmi_get_gpu_memory_total(handle, AMDSMI_MEM_TYPE_VRAM, &total),
          "amdsmi_get_gpu_memory_total")) {
    metrics.vram_total_bytes = missingIfSentinel(total);
  }
  uint64_t used = 0;
  if (detail::checkAmdSmiStatus(
          amdsmi_get_gpu_memory_usage(handle, AMDSMI_MEM_TYPE_VRAM, &used),
          "amdsmi_get_gpu_memory_usage")) {
    metrics.vram_used_bytes = missingIfSentinel(used);
  }
}

void readPower(amdsmi_processor_handle handle, AmdSmiMetrics& metrics) {
  amdsmi_power_info_t info{};
  if (!detail::checkAmdSmiStatus(
          amdsmi_get_power_info(handle, &info), "amdsmi_get_power_info")) {
    return;
  }
  metrics.current_socket_power_watt =
      missingIfSentinel(info.current_socket_power);
  // amdsmi.h documents power_limit in W, but amd-smi fills it from the hwmon
  // power cap, which is in uW.
  const int64_t powerLimitMicroWatt = missingIfSentinel(info.power_limit);
  if (powerLimitMicroWatt >= 0) {
    metrics.power_limit_watt = powerLimitMicroWatt / kMicroPerUnit;
  }
}

void readPcieLink(amdsmi_processor_handle handle, AmdSmiMetrics& metrics) {
  amdsmi_pcie_info_t info{};
  if (!detail::checkAmdSmiStatus(
          amdsmi_get_pcie_info(handle, &info), "amdsmi_get_pcie_info")) {
    return;
  }
  metrics.pcie_max_link_speed_mts =
      normalizePcieSpeedMts(missingIfSentinel(info.pcie_static.max_pcie_speed));
  metrics.pcie_max_link_width =
      missingIfSentinel(info.pcie_static.max_pcie_width);
}

void readGpuFrequency(amdsmi_processor_handle handle, AmdSmiMetrics& metrics) {
  amdsmi_frequencies_t freq{};
  if (!detail::checkAmdSmiStatus(
          amdsmi_get_clk_freq(handle, AMDSMI_CLK_TYPE_SYS, &freq),
          "amdsmi_get_clk_freq")) {
    return;
  }
  if (freq.current >= AMDSMI_MAX_NUM_FREQUENCIES) {
    detail::logAmdSmiDiagnostic(
        "amdsmi_get_clk_freq",
        "invalid current frequency index " + std::to_string(freq.current) +
            "; maximum " + std::to_string(AMDSMI_MAX_NUM_FREQUENCIES));
    return;
  }
  // amdsmi_get_clk_freq reports Hz
  metrics.gpu_frequency_mhz =
      static_cast<int64_t>(freq.frequency[freq.current]) / kMicroPerUnit;
}

AmdSmiMetrics readPhysicalMetrics(
    amdsmi_processor_handle handle,
    const amdsmi_gpu_metrics_t& gpuMetrics) {
  AmdSmiMetrics metrics{};
  readVram(handle, metrics);
  readPower(handle, metrics);
  readPcieLink(handle, metrics);
  readGpuFrequency(handle, metrics);
  metrics.temperature_hotspot_c =
      missingIfSentinel(gpuMetrics.temperature_hotspot);
  return metrics;
}

struct PrimaryProcessor {
  amdsmi_processor_handle handle;
  uint32_t oamId;
};

// For partitioned GPUs, only the first partition has a valid OAM_ID, and
// device-level metrics are only readable through it.
PrimaryProcessor findPrimaryProcessor(
    const std::vector<amdsmi_processor_handle>& processorHandles) {
  for (auto processorHandle : processorHandles) {
    amdsmi_asic_info_t asicInfo{};
    checkStatus(
        amdsmi_get_gpu_asic_info(processorHandle, &asicInfo),
        "amdsmi_get_gpu_asic_info");
    if (asicInfo.oam_id != std::numeric_limits<uint32_t>::max()) {
      return {.handle = processorHandle, .oamId = asicInfo.oam_id};
    }
  }
  detail::logAmdSmiDiagnostic("findPrimaryProcessor", "oamId is missing");
  throw std::runtime_error("oamId is missing");
}

} // namespace

// The firmware adds the instantaneous Mb/s to pcie_bandwidth_acc on every
// accumulation_counter tick (1 kHz on MI300X), so the delta ratio is the mean
// Mb/s between samples. pcie_bandwidth_inst is a single firmware sample that
// often reads the idle floor under steady load.
int64_t averagePcieBandwidthMegabitsPerSec(
    const PcieBandwidthAccSample& prev,
    const PcieBandwidthAccSample& cur) {
  constexpr uint64_t kSentinel = std::numeric_limits<uint64_t>::max();
  if (prev.bandwidth_acc == kSentinel || cur.bandwidth_acc == kSentinel ||
      prev.accumulation_counter == kSentinel ||
      cur.accumulation_counter == kSentinel) {
    return kMissing;
  }
  // A counter or accumulator that does not move forward means a firmware or
  // driver reset in between, so the delta is meaningless.
  if (cur.accumulation_counter <= prev.accumulation_counter ||
      cur.bandwidth_acc < prev.bandwidth_acc) {
    return kMissing;
  }
  return static_cast<int64_t>(
      (cur.bandwidth_acc - prev.bandwidth_acc) /
      (cur.accumulation_counter - prev.accumulation_counter));
}

// check the AMD SMI API reference
// https://rocm.docs.amd.com/projects/amdsmi/en/latest/reference/amdsmi-cpp-api.html
// for more information

void AmdSmiWrapper::init() {
  std::lock_guard<std::mutex> lock(amdsmiMutex_);
  if (initialized_) {
    return;
  }
  checkStatus(amdsmi_init(AMDSMI_INIT_AMD_GPUS), "amdsmi_init");
  initialized_ = true;
}

bool AmdSmiWrapper::isInitialized() const {
  std::lock_guard<std::mutex> lock(amdsmiMutex_);
  return initialized_;
}

std::string AmdSmiWrapper::getModelName() const {
  std::lock_guard<std::mutex> lock(amdsmiMutex_);
  const auto socketHandles = getSocketHandles_();
  if (socketHandles.empty()) {
    detail::logAmdSmiDiagnostic("getModelName", "No socket handles returned");
    throw std::runtime_error("No socket handles returned");
  }
  return getModelNameFromSocket_(socketHandles[0]);
}

std::map<AmdSmiNodeId, AmdSmiMetrics> AmdSmiWrapper::getMetrics() const {
  std::lock_guard<std::mutex> lock(amdsmiMutex_);
  if (!initialized_) {
    detail::logAmdSmiDiagnostic(
        "getMetrics", "amdsmi has not been initialized");
    throw std::runtime_error("amdsmi has not been initialized");
  }
  std::map<AmdSmiNodeId, AmdSmiMetrics> res;
  for (auto socketHandle : getSocketHandles_()) {
    res.merge(getMetricsFromSocket_(socketHandle));
  }
  return res;
}

std::vector<amdsmi_socket_handle> AmdSmiWrapper::getSocketHandles_() const {
  uint32_t numDevices = 0;
  checkStatus(
      amdsmi_get_socket_handles(&numDevices, nullptr),
      "amdsmi_get_socket_handles");
  std::vector<amdsmi_socket_handle> socketHandles(numDevices);
  checkStatus(
      amdsmi_get_socket_handles(&numDevices, socketHandles.data()),
      "amdsmi_get_socket_handles");
  return socketHandles;
}

std::vector<amdsmi_processor_handle> AmdSmiWrapper::getProcessorHandles_(
    amdsmi_socket_handle socketHandle) const {
  uint32_t numPartitions = AMDSMI_MAX_NUM_XCP;
  amdsmi_processor_handle processorHandles[AMDSMI_MAX_NUM_XCP];
  checkStatus(
      amdsmi_get_processor_handles(
          socketHandle, &numPartitions, processorHandles),
      "amdsmi_get_processor_handles");
  numPartitions = std::min<uint32_t>(numPartitions, AMDSMI_MAX_NUM_XCP);
  return std::vector<amdsmi_processor_handle>(
      processorHandles, processorHandles + numPartitions);
}

int64_t AmdSmiWrapper::updatePcieBandwidth_(
    uint32_t oamId,
    const amdsmi_gpu_metrics_t& gpuMetrics) const {
  const PcieBandwidthAccSample cur{
      .bandwidth_acc = gpuMetrics.pcie_bandwidth_acc,
      .accumulation_counter = gpuMetrics.accumulation_counter};
  const auto prev = prevPcieAcc_.find(oamId);
  const int64_t bandwidth = prev == prevPcieAcc_.end()
      ? kMissing
      : averagePcieBandwidthMegabitsPerSec(prev->second, cur);
  prevPcieAcc_[oamId] = cur;
  return bandwidth;
}

std::map<AmdSmiNodeId, AmdSmiMetrics> AmdSmiWrapper::getMetricsFromSocket_(
    amdsmi_socket_handle socketHandle) const {
  const auto processorHandles = getProcessorHandles_(socketHandle);
  const size_t numPartitions = processorHandles.size();
  const auto primary = findPrimaryProcessor(processorHandles);

  amdsmi_gpu_metrics_t gpuMetrics{};
  checkStatus(
      amdsmi_get_gpu_metrics_info(primary.handle, &gpuMetrics),
      "amdsmi_get_gpu_metrics_info");
  const auto perXcpGfxBusyInst =
      getPerXcpGfxBusyInst(gpuMetrics, numPartitions);
  if (perXcpGfxBusyInst.size() < numPartitions) {
    detail::logAmdSmiDiagnostic(
        "getMetricsFromSocket",
        "missing GPU utilization: " + std::to_string(perXcpGfxBusyInst.size()) +
            " of " + std::to_string(numPartitions) + " partitions, OAM id " +
            std::to_string(primary.oamId));
    throw std::runtime_error("failed to get gpu util for all partitions");
  }
  AmdSmiMetrics physicalMetrics =
      readPhysicalMetrics(primary.handle, gpuMetrics);
  physicalMetrics.pcie_bandwidth_megabits_per_sec =
      updatePcieBandwidth_(primary.oamId, gpuMetrics);

  // get per partition metadata and assemble per physical device metrics
  std::map<AmdSmiNodeId, AmdSmiMetrics> res;
  for (auto processorHandle : processorHandles) {
    amdsmi_kfd_info_t kfdInfo{};
    checkStatus(
        amdsmi_get_gpu_kfd_info(processorHandle, &kfdInfo),
        "amdsmi_get_gpu_kfd_info");
    if (kfdInfo.current_partition_id >= numPartitions) {
      detail::logAmdSmiDiagnostic(
          "amdsmi_get_gpu_kfd_info",
          "invalid partition id " +
              std::to_string(kfdInfo.current_partition_id) + " for node " +
              std::to_string(kfdInfo.node_id) + "; partition count " +
              std::to_string(numPartitions));
      throw std::runtime_error("current_partition_id is not valid");
    }
    AmdSmiMetrics metrics = physicalMetrics;
    metrics.kfd_id = kfdInfo.kfd_id;
    metrics.oam_id = primary.oamId;
    metrics.partition_id = kfdInfo.current_partition_id;
    metrics.node_id = kfdInfo.node_id;
    metrics.gpu_util_percent =
        perXcpGfxBusyInst.at(kfdInfo.current_partition_id);
    res[kfdInfo.node_id] = metrics;
  }
  return res;
}

std::string AmdSmiWrapper::getModelNameFromSocket_(
    amdsmi_socket_handle socketHandle) const {
  const auto processorHandles = getProcessorHandles_(socketHandle);
  if (processorHandles.empty()) {
    detail::logAmdSmiDiagnostic(
        "getModelNameFromSocket", "No processor handle returned from socket");
    throw std::runtime_error("No processor handle returned from socket");
  }
  amdsmi_board_info_t info{};
  checkStatus(
      amdsmi_get_gpu_board_info(processorHandles[0], &info),
      "amdsmi_get_gpu_board_info");
  return std::string(
      info.product_name, strnlen(info.product_name, AMDSMI_MAX_STRING_LENGTH));
}

} // namespace gpumon
} // namespace dynolog
