/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#pragma once
#include <string.h>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>
#include "dynolog/src/Logger.h"
#include "dynolog/src/gpumon/dcgm_structs.h"

namespace dynolog {
struct NodeTaint;
} // namespace dynolog

namespace dynolog::gpumon {

class DcgmGroupInfoTestPeer;

DECLARE_string(dcgm_fields);

constexpr char kDcgmDefaultFieldIds[] =
    "50,100,155,204,1001,1002,1003,1004,1005,1006,1007,1008,1009,1010,1011,1012";
class DcgmGroupInfo {
 public:
  ~DcgmGroupInfo();
  DcgmGroupInfo(const DcgmGroupInfo&) = delete;
  DcgmGroupInfo& operator=(const DcgmGroupInfo&) = delete;
  DcgmGroupInfo(DcgmGroupInfo&&) = delete;
  DcgmGroupInfo& operator=(DcgmGroupInfo&&) = delete;
  static std::shared_ptr<DcgmGroupInfo> factory(
      const std::string& fields_str,
      int updateIntervalMs);
  void update();
  dcgmStatus_t getDcgmStatus() const {
    return errorCode_;
  }
  bool isFailing() const {
    return errorCode_ != DCGM_ST_OK;
  }
  void log(Logger& logger);
  bool pauseProfiling(int duration_s);
  bool resumeProfiling();
  int getRpcStatus() const {
    return rpcStatus_;
  }

 private:
  friend class DcgmGroupInfoTestPeer;

  DcgmGroupInfo() = default;
  DcgmGroupInfo(
      const std::vector<unsigned short>& fields,
      const std::vector<unsigned short>& prof_fields,
      int updateIntervalMs);
  void init();
  void createGroups();
  void createFieldGroups(const std::vector<unsigned short>& fields);
  void watchFields();
  void watchProfFields(const std::vector<unsigned short>& prof_fields);
  void clearMetricCachesForSuccessfulRefresh();
  static void addNodeTaintAttributes(
      const std::vector<NodeTaint>& nodeTaints,
      const std::unordered_map<std::string, std::string>& taintMappings,
      std::unordered_map<std::string, std::string>& env);
  void addNodeTaintAttribution();
  // Joins kubelet pod-resources device assignments onto GPU records.
  void addPodAttribution();
  std::string gpuUuid(int deviceId) const;
  std::optional<int64_t> gpuMinorNumber(int deviceId) const;

  struct EntityMetrics {
    std::unordered_map<std::string, double> doubles;
    std::unordered_map<std::string, int64_t> ints;
    std::unordered_map<std::string, std::string> strings;
    bool hasBlankValue = false;
  };
  EntityMetrics collectEntityMetrics(
      const std::vector<dcgmFieldValue_v1>& readValues) const;

  std::vector<unsigned int> gpuIdList_;
  int rpcStatus_ =
      1; // Default to 1, will be set to 0 when DCGM_INT64_BLANK is detected
  int deviceCount_ = 0;
  bool profEnabled_ = false;
  bool standaloneMode_ = false;
  bool cleanupDcgmOnDestruction_ = false;
  int updateIntervalMs_ = 0;
  dcgmReturn_t errorCode_{DCGM_ST_OK};
  dcgmReturn_t retCode_{DCGM_ST_OK};
  dcgmHandle_t dcgmHandle_{};
  dcgmGpuGrp_t groupId_{};
  std::unordered_map<int, std::unordered_map<std::string, double>>
      metricsMapDouble_;
  std::unordered_map<int, std::unordered_map<std::string, int64_t>>
      metricsMapInt_;
  // We currently assume at most one pid running on each GPU entity
  // This maps from gpu device_id to a map containing environment variables
  // and their values for the pid running on that gpu (if it exists).
  std::unordered_map<int, std::unordered_map<std::string, std::string>>
      envMetadataMapString_;
  std::unordered_map<int, std::unordered_map<std::string, std::string>>
      metricsMapString_;
  std::vector<dcgmFieldGrp_t> fieldGroupIds_;
  std::mutex profLock_;
  std::chrono::seconds profPauseTimer_{};
};

} // namespace dynolog::gpumon
