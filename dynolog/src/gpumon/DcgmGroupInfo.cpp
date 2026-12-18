/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include "dynolog/src/gpumon/DcgmGroupInfo.h"
#include <gflags/gflags.h>
#include <glog/logging.h>
#include <unistd.h>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include "dynolog/src/gpumon/DcgmApiStub.h"
#include "dynolog/src/gpumon/Entity.h"
#include "dynolog/src/gpumon/Utils.h"
#include "dynolog/src/gpumon/dcgm_fields.h"
#include "dynolog/src/k8s/EnvAttribution.h"

#ifdef USE_K8S_PODRESOURCES
#include "dynolog/src/k8s/Flags.h"
#include "dynolog/src/k8s/K8sPodCache.h"
#include "dynolog/src/k8s/PodResourcesClient.h"
#endif

namespace dynolog::gpumon {

DEFINE_string(
    dcgm_fields,
    kDcgmDefaultFieldIds,
    "The field ids to monitor on DCGM (GPUs), comma separated");

DEFINE_string(
    dcgm_standalone_address,
    "",
    "Connect to a standalone DCGM hostengine at this address "
    "(e.g., localhost:5555). When empty, starts an embedded hostengine.");

constexpr double maxKeepAgeSec = 2;
constexpr int maxKeepSamples = 2;

// DCGM field group names must be unique per client on a shared hostengine.
// Include PID to avoid collisions with other DCGM clients (e.g.,
// dcgm-exporter).
const std::string groupName = "DcgmGroupInfo_" + std::to_string(getpid());
const std::string fieldGroupName = "DcgmFieldGroup_" + std::to_string(getpid());

// fieldId -> metricName in metric cache
std::unordered_map<unsigned short, std::string> FieldIdToName{
    {DCGM_FI_PROF_GR_ENGINE_ACTIVE, "graphics_engine_active_ratio"},
    {DCGM_FI_PROF_SM_ACTIVE, "sm_active_ratio"},
    {DCGM_FI_PROF_SM_OCCUPANCY, "sm_occupancy"},
    {DCGM_FI_DEV_SM_CLOCK, "gpu_frequency_mhz"},
    {DCGM_FI_PROF_PIPE_FP16_ACTIVE, "fp16_active"},
    {DCGM_FI_PROF_PIPE_FP32_ACTIVE, "fp32_active"},
    {DCGM_FI_PROF_PIPE_FP64_ACTIVE, "fp64_active"},
    {DCGM_FI_PROF_PIPE_TENSOR_ACTIVE, "tensorcore_active"},
    {DCGM_FI_PROF_DRAM_ACTIVE, "hbm_mem_bw_util"},
    {DCGM_FI_PROF_PCIE_TX_BYTES, "pcie_tx_bytes"},
    {DCGM_FI_PROF_PCIE_RX_BYTES, "pcie_rx_bytes"},
    {DCGM_FI_PROF_NVLINK_TX_BYTES, "nvlink_tx_bytes"},
    {DCGM_FI_PROF_NVLINK_RX_BYTES, "nvlink_rx_bytes"},
    {DCGM_FI_DEV_MINOR_NUMBER, "minor_id"},
    {DCGM_FI_DEV_GPU_UTIL, "gpu_device_utilization"},
    {DCGM_FI_DEV_MEM_COPY_UTIL, "gpu_memory_utilization"},
    {DCGM_FI_DEV_POWER_USAGE, "gpu_power_draw"},
    {DCGM_FI_DEV_NAME, "gpu_name"},
    {DCGM_FI_DEV_UUID, "gpu_uuid"}};

DEFINE_bool(
    enable_env_var_attribution,
    true,
    "Enable environment variable attribution for GPUs."
    "Currently this support SLURM job scheduler environment variables.");

#ifdef USE_K8S_PODRESOURCES

namespace {
::dynolog::k8s::PodResourcesClient* getPodResourcesClient() {
  static auto client = std::make_unique<::dynolog::k8s::PodResourcesClient>(
      FLAGS_pod_resources_socket,
      FLAGS_pod_resources_gpu_resource,
      FLAGS_pod_resources_gpu_dra_driver);
  return client.get();
}

::dynolog::k8s::K8sPodCache* getK8sPodCache() {
  static auto cache = std::make_unique<::dynolog::k8s::K8sPodCache>();
  return cache.get();
}

// Adds DRA-allocated GPUs to gpuPods, keyed by the GPU UUID that the DRA
// driver's ResourceSlice publishes for each claimed (pool, device).
size_t addDraGpuPods(
    const std::map<
        std::pair<std::string, std::string>,
        ::dynolog::k8s::PodInfo>& draPods,
    std::unordered_map<std::string, ::dynolog::k8s::PodInfo>& gpuPods) {
  if (draPods.empty()) {
    return 0;
  }
  const auto uuids = getK8sPodCache()->lookupDraDeviceUuids(
      FLAGS_pod_resources_gpu_dra_driver);
  if (uuids.empty()) {
    // lookupDraDeviceUuids() logs the cause: no node name, a failed request,
    // or slices without GPU UUIDs.
    return 0;
  }
  size_t added = 0;
  for (const auto& [device, pod] : draPods) {
    const auto uuid = uuids.find(device);
    if (uuid == uuids.end()) {
      LOG_EVERY_N(WARNING, 60)
          << "Pod attribution: no ResourceSlice UUID for DRA device "
          << device.first << "/" << device.second;
      continue;
    }
    added += gpuPods.emplace(uuid->second, pod).second ? 1 : 0;
  }
  return added;
}
} // namespace
#endif // USE_K8S_PODRESOURCES

static inline void printValue(dcgmFieldValue_v1 v) {
  VLOG(1) << "====================================";
  VLOG(1) << "\tfieldid:" << FieldIdToName[v.fieldId];
  VLOG(2) << "\tfieldtype:" << (char)v.fieldType;
  VLOG(2) << "\tstatus:" << v.status;
  VLOG(2) << "\tts:" << v.ts;
  switch (v.fieldType) {
    case 'b':
      VLOG(1) << "\tvalue:" << v.value.blob;
      break;
    case 'd':
      VLOG(1) << "\tvalue:" << v.value.dbl;
      break;
    case 'i':
      VLOG(1) << "\tvalue:" << v.value.i64;
      break;
    case 's':
      VLOG(1) << "\tvalue:" << v.value.str;
      break;
    default:
      VLOG(1) << "Unknown field value type";
  }
}

static inline bool isProfField(unsigned short field_id) {
  // see https://github.com/NVIDIA/DCGM/blob/master/dcgmlib/dcgm_fields.h
  return field_id >= DCGM_FI_PROF_GR_ENGINE_ACTIVE;
}

std::shared_ptr<DcgmGroupInfo> DcgmGroupInfo::factory(
    const std::string& fields_str,
    int updateIntervalMs) {
  std::stringstream field_ss(fields_str);
  std::string field;
  std::vector<unsigned short> fields;
  std::vector<unsigned short> prof_fields;

  // parsing the fields_str to a list of field ids
  while (getline(field_ss, field, ',')) {
    unsigned short field_id = 0;
    try {
      field_id = (unsigned short)std::stoi(field);
    } catch (std::invalid_argument&) {
      LOG(ERROR) << "Field id must be number, instead got: " << field;
      continue;
    }
    if (isProfField(field_id)) {
      prof_fields.push_back(field_id);
    }
    fields.push_back(field_id);
  }

  std::stringstream ss;
  ss << "Creating DCGM instance with fields: ";
  for (const auto& field_id : fields) {
    ss << field_id << " ";
  }
  LOG(INFO) << ss.str();

  auto dcgmGroupInfo = std::shared_ptr<DcgmGroupInfo>(
      new DcgmGroupInfo(fields, prof_fields, updateIntervalMs));
  if (dcgmGroupInfo->isFailing()) {
    LOG(ERROR) << "Failed to create DcgmGroupInfo instance";
    return nullptr;
  }
  return dcgmGroupInfo;
}

DcgmGroupInfo::DcgmGroupInfo(
    const std::vector<unsigned short>& fields,
    const std::vector<unsigned short>& prof_fields,
    int updateIntervalMs)
    : cleanupDcgmOnDestruction_(true), updateIntervalMs_(updateIntervalMs) {
  init();
  createGroups();
  createFieldGroups(fields);
  watchFields();
  watchProfFields(prof_fields);
}

void DcgmGroupInfo::init() {
  if (retCode_ = dcgmInit_stub(); retCode_ != DCGM_ST_OK) {
    errorCode_ = retCode_;
    LOG(ERROR) << "Failed to init dcgm, dcgmInit() returned: " << retCode_;
    return;
  }

  if (!FLAGS_dcgm_standalone_address.empty()) {
    // Standalone mode: connect to an existing nv-hostengine
    standaloneMode_ = true;
    LOG(INFO) << "Connecting to standalone DCGM hostengine at "
              << FLAGS_dcgm_standalone_address;
    if (retCode_ = dcgmConnect_stub(
            FLAGS_dcgm_standalone_address.c_str(), &dcgmHandle_);
        retCode_ != DCGM_ST_OK) {
      errorCode_ = retCode_;
      LOG(ERROR) << "Failed dcgmConnect() to " << FLAGS_dcgm_standalone_address
                 << ", return: " << retCode_;
    } else {
      LOG(INFO) << "Connected to standalone DCGM hostengine";
    }
  } else {
    // Embedded mode: start an in-process hostengine
    standaloneMode_ = false;
    if (retCode_ =
            dcgmStartEmbedded_stub(DCGM_OPERATION_MODE_AUTO, &dcgmHandle_);
        retCode_ != DCGM_ST_OK) {
      errorCode_ = retCode_;
      LOG(ERROR) << "Failed dcgmStartEmbedded() return: " << retCode_;
    }
  }
}

// Create a group for all GPU instances
void DcgmGroupInfo::createGroups() {
  if (isFailing()) {
    // initialization failed, no group will be created
    return;
  }
  if (retCode_ = dcgmGroupCreate_stub(
          dcgmHandle_, DCGM_GROUP_EMPTY, (char*)groupName.c_str(), &groupId_);
      retCode_ != DCGM_ST_OK) {
    errorCode_ = retCode_;
    LOG(ERROR) << "Failed dcgmGroupCreate() return: " << retCode_;
  } else {
    LOG(INFO) << "Added group id " << groupId_;
  }

  unsigned int gpuIdList[DCGM_MAX_NUM_DEVICES];
  if (retCode_ = dcgmGetAllSupportedDevices_stub(
          dcgmHandle_, gpuIdList, &deviceCount_);
      retCode_ != DCGM_ST_OK) {
    errorCode_ = retCode_;
    LOG(ERROR) << "Failed dcgmGetAllSupportedDevices() return: " << retCode_;
  } else if (deviceCount_ > 0) {
    LOG(INFO) << "Found " << deviceCount_ << " supported devices, with id: ";
    for (int i = 0; i < deviceCount_; i++) {
      if (retCode_ = dcgmGroupAddEntity_stub(
              dcgmHandle_, groupId_, DCGM_FE_GPU, gpuIdList[i]);
          retCode_ == DCGM_ST_OK) {
        LOG(INFO) << "Successfully add device: " << gpuIdList[i];
      } else {
        errorCode_ = retCode_;
        LOG(ERROR) << "Failed dcgmGroupAddEntity() for device " << gpuIdList[i]
                   << ", return: " << retCode_;
      }
    }
    gpuIdList_.insert(
        gpuIdList_.end(), &gpuIdList[0], &gpuIdList[deviceCount_]);
  }
}

// Init field groups to watch
// TODO: make field ids configurable from configerator
// TODO: make more than one field group configuration available
void DcgmGroupInfo::createFieldGroups(
    const std::vector<unsigned short>& fields) {
  if (isFailing() || fields.empty()) {
    // initialization failed, no group will be created
    return;
  }
  dcgmFieldGrp_t fieldGroupId = 0;
  if (retCode_ = dcgmFieldGroupCreate_stub(
          dcgmHandle_, fields, (char*)fieldGroupName.c_str(), &fieldGroupId);
      retCode_ != DCGM_ST_OK) {
    errorCode_ = retCode_;
    LOG(ERROR) << "Failed dcgmFieldGroupCreate() return: " << retCode_
               << " with group " << groupId_ << ", field group "
               << fieldGroupId;
  } else {
    fieldGroupIds_.push_back(fieldGroupId);
    LOG(INFO) << "Added field group " << fieldGroupId << " to group "
              << groupId_;
  }
}

void DcgmGroupInfo::watchFields() {
  if (isFailing()) {
    // initialization failed, no group will be created
    return;
  }
  LOG(INFO) << "Watching DCGM fields at interval (ms) = " << updateIntervalMs_;
  for (const auto& fieldGroupId : fieldGroupIds_) {
    if (retCode_ = dcgmWatchFields_stub(
            dcgmHandle_,
            groupId_,
            fieldGroupId,
            updateIntervalMs_ * 1000, // update interval in us
            maxKeepAgeSec,
            maxKeepSamples);
        retCode_ != DCGM_ST_OK) {
      errorCode_ = retCode_;
      LOG(ERROR) << "Failed dcgmWatchFields() return: " << retCode_
                 << " with group " << groupId_ << ", field group "
                 << fieldGroupId;
    }
  }
}

// TODO: make more than one profiling group configuration available
void DcgmGroupInfo::watchProfFields(
    const std::vector<unsigned short>& prof_fields) {
  if (isFailing() || prof_fields.empty()) {
    // setup failed
    return;
  }
  dcgmProfWatchFields_t watchFields;
  memset(&watchFields, 0, sizeof(watchFields));
  watchFields.version = dcgmProfWatchFields_version;
  watchFields.groupId = groupId_;
  watchFields.numFieldIds = prof_fields.size();
  for (size_t i = 0; i < watchFields.numFieldIds; i++) {
    watchFields.fieldIds[i] = prof_fields[i];
  }
  watchFields.updateFreq = updateIntervalMs_ * 1000;
  watchFields.maxKeepAge = maxKeepAgeSec;
  watchFields.maxKeepSamples = maxKeepSamples;
  if (retCode_ = dcgmProfWatchFields_stub(dcgmHandle_, &watchFields);
      retCode_ != DCGM_ST_OK) {
    errorCode_ = retCode_;
    LOG(ERROR) << "Failed dcgmProfWatchFields() return: " << retCode_;
    profEnabled_ = false;
  } else {
    profEnabled_ = true;
  }
}

void DcgmGroupInfo::clearMetricCachesForSuccessfulRefresh() {
  metricsMapDouble_.clear();
  metricsMapInt_.clear();
  metricsMapString_.clear();
  envMetadataMapString_.clear();
}

// A sample can be invalid because of a DCGM bug: a field that failed at query
// stage holds DCGM_*_BLANK. Values in the blank range (BLANK, NOT_FOUND,
// NOT_SUPPORTED, ...) are status codes, not readings, so they are not stored.
DcgmGroupInfo::EntityMetrics DcgmGroupInfo::collectEntityMetrics(
    const std::vector<dcgmFieldValue_v1>& readValues) const {
  EntityMetrics metrics;
  for (const auto& v : readValues) {
    printValue(v);
    const auto nameIt = FieldIdToName.find(v.fieldId);
    if (v.status != DCGM_ST_OK) {
      LOG(ERROR) << "Value invalid status, got: " << v.status;
      continue;
    }
    if (nameIt == FieldIdToName.end()) {
      LOG(ERROR) << "Field id not supported, got: " << v.fieldId;
      continue;
    }
    // skip prof field reporting if profiling is disabled
    if (!profEnabled_ && isProfField(v.fieldId)) {
      continue;
    }
    const auto& name = nameIt->second;
    if (v.fieldType == 'd') {
      if (v.value.dbl == DCGM_FP64_BLANK) {
        metrics.hasBlankValue = true;
      }
      if (!DCGM_FP64_IS_BLANK(v.value.dbl)) {
        metrics.doubles[name] = v.value.dbl;
      }
    } else if (v.fieldType == 'i') {
      if (v.value.i64 == DCGM_INT64_BLANK) {
        metrics.hasBlankValue = true;
      }
      if (!DCGM_INT64_IS_BLANK(v.value.i64)) {
        metrics.ints[name] = v.value.i64;
      }
    } else if (v.fieldType == 's') {
      if (!DCGM_STR_IS_BLANK(v.value.str)) {
        metrics.strings[name] = v.value.str;
      }
    }
  }
  return metrics;
}

// Metrics are updated automatically by operation mode
// This function reads latest metrics from DCGM and update to metric cache
void DcgmGroupInfo::update() {
  std::map<Entity, std::vector<dcgmFieldValue_v1>> dcgmValues;
  cbData data(dcgmValues);
  LOG(INFO) << "fieldGroupIds_ size: " << fieldGroupIds_.size();

  for (const auto& fieldGroupId : fieldGroupIds_) {
    if (retCode_ = dcgmGetLatestValues_v2_stub(
            dcgmHandle_, groupId_, fieldGroupId, getLatestDcgmValueCB, &data);
        retCode_ != DCGM_ST_OK) {
      errorCode_ = retCode_;
      LOG(ERROR) << "Failed dcgmGetLatestValues_v2() return: " << retCode_;
    } else {
      // iterate over each GPU
      LOG(INFO) << "Got " << dcgmValues.size() << " GPU records";
      clearMetricCachesForSuccessfulRefresh();
      for (auto& [entity, readValues] : dcgmValues) {
        LOG(INFO) << "Got " << readValues.size()
                  << " values for entity: " << entity;
        auto metrics = collectEntityMetrics(readValues);
        metrics.ints["dcgm_error"] = metrics.hasBlankValue ? 1 : 0;
        rpcStatus_ = metrics.hasBlankValue ? 0 : 1;
        metricsMapDouble_[entity.m_entityId] = std::move(metrics.doubles);
        metricsMapInt_[entity.m_entityId] = std::move(metrics.ints);
        metricsMapString_[entity.m_entityId] = std::move(metrics.strings);
      }

      if (FLAGS_enable_env_var_attribution) {
        std::vector<pid_t> pids = getPidsOnGpu();
        const auto& env_mappings = getEnvAttributionMappings();
        for (size_t device_id = 0; device_id < pids.size(); device_id++) {
          envMetadataMapString_[device_id] =
              getMetadataForPid(pids[device_id], env_mappings);
        }
      }

#ifdef USE_K8S_PODRESOURCES
      if (FLAGS_enable_node_taint_attribution) {
        addNodeTaintAttribution();
      }
      if (FLAGS_enable_pod_resources_attribution) {
        addPodAttribution();
      }
#endif // USE_K8S_PODRESOURCES
    }
  }

  // if profiling disabled, check countdown timer to see if we should
  // re-enable dcgm profiling
  if (!profEnabled_) {
    if (profPauseTimer_.count() <= 0) {
      resumeProfiling();
    } else {
      std::lock_guard<std::mutex> wguard(profLock_);
      profPauseTimer_ -= std::chrono::seconds(updateIntervalMs_ / 1000);
    }
  }
}

void DcgmGroupInfo::addNodeTaintAttributes(
    const std::vector<NodeTaint>& nodeTaints,
    const std::unordered_map<std::string, std::string>& taintMappings,
    std::unordered_map<std::string, std::string>& env) {
  for (const auto& [selectorStr, column] : taintMappings) {
    const auto selector = parseNodeTaintSelector(selectorStr);
    if (selector.key.empty()) {
      continue;
    }
    bool matched = false;
    for (const auto& taint : nodeTaints) {
      if (nodeTaintMatches(taint, selector)) {
        matched = true;
        break;
      }
    }
    env[column] = matched ? "true" : "false";
  }
}

#ifdef USE_K8S_PODRESOURCES
void DcgmGroupInfo::addNodeTaintAttribution() {
  const auto& taintMappings = getNodeTaintAttributionMappings();
  if (taintMappings.empty()) {
    return;
  }
  const auto nodeTaints = getK8sPodCache()->lookupNodeTaints();
  if (!nodeTaints.has_value()) {
    return;
  }
  for (const auto& [device_id, _] : metricsMapInt_) {
    addNodeTaintAttributes(
        *nodeTaints, taintMappings, envMetadataMapString_[device_id]);
  }
}

std::string DcgmGroupInfo::gpuUuid(int deviceId) const {
  const auto metrics = metricsMapString_.find(deviceId);
  if (metrics == metricsMapString_.end()) {
    return {};
  }
  const auto uuid = metrics->second.find("gpu_uuid");
  return uuid == metrics->second.end() ? std::string{} : uuid->second;
}

std::optional<int64_t> DcgmGroupInfo::gpuMinorNumber(int deviceId) const {
  const auto metrics = metricsMapInt_.find(deviceId);
  if (metrics == metricsMapInt_.end()) {
    return std::nullopt;
  }
  const auto minor = metrics->second.find("minor_id");
  if (minor == metrics->second.end()) {
    return std::nullopt;
  }
  return minor->second;
}

void DcgmGroupInfo::addPodAttribution() {
  auto assignments = getPodResourcesClient()->listGpuAssignments();
  auto gpuPods = std::move(assignments.byDeviceId);
  const size_t draGpus = addDraGpuPods(assignments.byDraDevice, gpuPods);
  const auto& env_mappings = getEnvAttributionMappings();
  const auto& label_mappings = ::dynolog::k8s::getDefaultLabelAttributionMap();
  size_t matched = 0;
  // update() sets ints["dcgm_error"] for every GPU, so metricsMapInt_ lists
  // all of them, including GPUs whose string fields were blank.
  for (const auto& [device_id, _] : metricsMapInt_) {
    const auto* pod = ::dynolog::k8s::findGpuPod(
        gpuPods, gpuUuid(device_id), gpuMinorNumber(device_id));
    if (pod == nullptr) {
      continue;
    }
    ++matched;
    auto& env = envMetadataMapString_[device_id];
    env["pod_namespace"] = pod->pod_namespace;
    env["pod_name"] = pod->pod_name;
    env["container_name"] = pod->container_name;

    // Enrich with env vars, labels and ownerRefs from the pod spec.
    auto attrs = getK8sPodCache()->lookupAttribution(
        pod->pod_namespace,
        pod->pod_name,
        pod->container_name,
        env_mappings,
        label_mappings);
    for (auto& [k, v] : attrs) {
      env[k] = std::move(v);
    }
  }

  LOG(INFO) << "Pod attribution: matched " << matched << " of "
            << metricsMapInt_.size() << " GPUs to " << gpuPods.size()
            << " pod-resources device assignments (" << draGpus
            << " from DRA claims)";
  if (matched == 0 && !gpuPods.empty()) {
    LOG_EVERY_N(WARNING, 60)
        << "Pod attribution: no pod-resources device ID matches a GPU UUID "
        << "or nvidia<minor> device name (DCGM fields 54 and 55), and no DRA "
        << "device resolved to one; "
        << "example device ID: " << gpuPods.begin()->first;
  }
}
#endif // USE_K8S_PODRESOURCES

void DcgmGroupInfo::log(Logger& logger) {
  const auto t = std::chrono::system_clock::now();
  logger.setTimestamp(t);
  for (const auto& [index, metric_map] : metricsMapDouble_) {
    for (const auto& [key, val] : metric_map) {
      logger.logFloat(key, val);
    }
    if (metricsMapInt_.find(index) != metricsMapInt_.end()) {
      for (const auto& [key, val] : metricsMapInt_[index]) {
        logger.logInt(key, val);
      }
    }
    if (envMetadataMapString_.find(index) != envMetadataMapString_.end()) {
      for (const auto& [key, val] : envMetadataMapString_[index]) {
        logger.logStr(key, val);
      }
    }
    if (metricsMapString_.find(index) != metricsMapString_.end()) {
      for (const auto& [key, val] : metricsMapString_[index]) {
        logger.logStr(key, val);
      }
    }
    logger.logInt("device", index);
    logger.finalize();
  }
}

bool DcgmGroupInfo::pauseProfiling(int duration) {
  std::lock_guard<std::mutex> wguard(profLock_);
  LOG(INFO) << "Pausing dcgm profiling";
  profPauseTimer_ = std::chrono::seconds(duration);
  profEnabled_ = false;

  if (retCode_ = dcgmProfPause_stub(dcgmHandle_); retCode_ != DCGM_ST_OK) {
    errorCode_ = retCode_;
    LOG(ERROR) << "Failed dcgmProfPause() return: " << retCode_;
    return false;
  }

  return true;
}

bool DcgmGroupInfo::resumeProfiling() {
  std::lock_guard<std::mutex> wguard(profLock_);
  LOG(INFO) << "Resuming dcgm profiling";
  profEnabled_ = true;
  if (retCode_ = dcgmProfResume_stub(dcgmHandle_); retCode_ != DCGM_ST_OK) {
    errorCode_ = retCode_;
    LOG(ERROR) << "Failed dcgmProfResume() return: " << retCode_;
    return false;
  }

  return true;
}

DcgmGroupInfo::~DcgmGroupInfo() {
  dcgmProfUnwatchFields_t unwatchFields;
  memset(&unwatchFields, 0, sizeof(unwatchFields));
  if (!cleanupDcgmOnDestruction_) {
    return;
  }

  unwatchFields.version = dcgmProfUnwatchFields_version;
  unwatchFields.groupId = groupId_;
  if (retCode_ = dcgmProfUnwatchFields_stub(dcgmHandle_, &unwatchFields);
      retCode_ != DCGM_ST_OK) {
    errorCode_ = retCode_;
    LOG(ERROR) << "Failed dcgmProfUnwatchFields(), return: " << retCode_;
  } else {
    LOG(INFO) << "Unwatched profiling fields for group id " << groupId_;
  }
  for (const auto& fieldGroupId : fieldGroupIds_) {
    if (retCode_ = dcgmUnwatchFields_stub(dcgmHandle_, groupId_, fieldGroupId);
        retCode_ != DCGM_ST_OK) {
      errorCode_ = retCode_;
      LOG(ERROR) << "Failed dcgmUnwatchFields() for field group "
                 << fieldGroupId << ", return: " << retCode_;
    } else {
      LOG(INFO) << "Unwatched fields for field group " << fieldGroupId;
    }
    if (retCode_ = dcgmFieldGroupDestroy_stub(dcgmHandle_, fieldGroupId);
        retCode_ != DCGM_ST_OK) {
      errorCode_ = retCode_;
      LOG(ERROR) << "Failed dcgmFieldGroupDestroy() for field group "
                 << fieldGroupId << ", return: " << retCode_;
    } else {
      LOG(INFO) << "Destroyed field group " << fieldGroupId;
    }
  }
  if (retCode_ = dcgmGroupDestroy_stub(dcgmHandle_, groupId_);
      retCode_ != DCGM_ST_OK) {
    errorCode_ = retCode_;
    LOG(ERROR) << "Failed dcgmGroupDestroy() return: " << retCode_;
  } else {
    LOG(INFO) << "Destroyed group " << groupId_;
  }
  if (standaloneMode_) {
    if (retCode_ = dcgmDisconnect_stub(dcgmHandle_); retCode_ != DCGM_ST_OK) {
      errorCode_ = retCode_;
      LOG(ERROR) << "Failed dcgmDisconnect() return: " << retCode_;
    } else {
      LOG(INFO) << "Disconnected from standalone hostengine";
    }
  } else {
    if (retCode_ = dcgmStopEmbedded_stub(dcgmHandle_); retCode_ != DCGM_ST_OK) {
      errorCode_ = retCode_;
      LOG(ERROR) << "Failed dcgmStopEmbedded() return: " << retCode_;
    } else {
      LOG(INFO) << "Stopped embedded mode";
    }
  }
  if (retCode_ = dcgmShutdown_stub(); retCode_ != DCGM_ST_OK) {
    errorCode_ = retCode_;
    LOG(ERROR) << "Failed dcgmShutdown() return: " << retCode_;
  } else {
    LOG(INFO) << "Shutdown DCGM";
  }
}

} // namespace dynolog::gpumon
