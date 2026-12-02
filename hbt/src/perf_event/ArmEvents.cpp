// Copyright (c) Meta Platforms, Inc. and affiliates.
//
// This source code is licensed under the MIT license found in the
// LICENSE file in the root directory of this source tree.

#include "hbt/src/perf_event/ArmEvents.h"
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>

namespace facebook::hbt::perf_event {

namespace neoverse_v2 {

std::string rootDir_;

void setTestRootDir(const std::string& rootDir) {
  rootDir_ = rootDir;
}

namespace {

std::string getPmuName(const PmuType& pmu_type) {
  auto res = PmuTypeToStr(pmu_type);
  if (pmu_type == PmuType::cs_etm) {
    return res;
  }
  // Vera-Rubin PCIe PMUs are enumerated per root complex as
  // <pmu>_<socket>_rc_<rc> rather than <pmu>_<idx>. Scan socket 0 / root
  // complex 0 for the (uniform) event set; fall back to <pmu>_0 for the
  // Grace-Hopper naming.
  if (pmu_type == PmuType::nvidia_pcie_pmu ||
      pmu_type == PmuType::nvidia_pcie_tgt_pmu) {
    const std::string rc0_events =
        rootDir_ + "/sys/bus/event_source/devices/" + res + "_0_rc_0/events";
    if (std::filesystem::is_directory(rc0_events)) {
      return res + "_0_rc_0";
    }
  }
  return res + "_0";
}

} // namespace

void scanPmu(PmuDeviceManager& pmu_manager, PmuType pmu_type) {
  const std::string pmu_events_path = rootDir_ +
      "/sys/bus/event_source/devices/" + getPmuName(pmu_type) + "/events";

  if (!std::filesystem::is_directory(pmu_events_path)) {
    HBT_LOG_WARNING() << "No events found for "
                      << std::quoted(getPmuName(pmu_type)) << " in sysfs";
    return;
  }

  // TODO: Don't assume event:0-32 is only field
  for (const auto& event :
       std::filesystem::directory_iterator(pmu_events_path)) {
    const std::string& event_name = event.path().filename();
    HBT_LOG_INFO() << "Found event: " << event_name;
    std::ifstream eventConf;
    std::string configEntry;
    eventConf.open(event.path().string());
    if (!eventConf.is_open()) {
      HBT_LOG_WARNING() << "Failed to open event config: " << event_name;
      continue;
    }
    uint64_t code = std::numeric_limits<uint64_t>::max();
    bool isValidConfig = true;
    // Config uses the format: field1=<val>,field2=<val>,field3=<val>,...
    // For Neoverse v2 and Nvidia Grace uncores, all perf_events are:
    // event=<val>
    while (std::getline(eventConf, configEntry, ',')) {
      auto pos = configEntry.find('=');
      if (pos == std::string::npos) {
        HBT_LOG_WARNING() << "Invalid event config: " << event.path().filename()
                          << " -- " << configEntry;
        isValidConfig = false;
        break;
      }
      auto field = configEntry.substr(0, pos);
      if (field != "event" && field != "configid") {
        HBT_LOG_WARNING()
            << "HBT does not support the perf_event config field: " << field;
        isValidConfig = false;
        break;
      }
      // Assume config is only event=<value>
      code = std::stoul(configEntry.substr(pos + 1), nullptr, 16);
    }
    if (isValidConfig && code != std::numeric_limits<uint64_t>::max()) {
      pmu_manager.addEvent(
          std::make_shared<EventDef>(
              pmu_type,
              event_name,
              EventDef::Encoding{.code = code},
              event_name + " (auto-generated)",
              "Event auto-generate from /sys/devices/<pmu>/events/<event>, please see architecure documentation for event details."));
    } else {
      HBT_LOG_WARNING() << "Failed to parse config " << configEntry << " for "
                        << event_name;
    }
  }
}

void addEvents(PmuDeviceManager& pmu_manager) {
  scanPmu(pmu_manager, PmuType::armv8_pmuv3);
  scanPmu(pmu_manager, PmuType::cs_etm);
  scanPmu(pmu_manager, PmuType::nvidia_scf_pmu);
  scanPmu(pmu_manager, PmuType::nvidia_nvlink_c2c0_pmu);
  scanPmu(pmu_manager, PmuType::nvidia_nvlink_c2c1_pmu);
  scanPmu(pmu_manager, PmuType::nvidia_pcie_pmu);

  // Nvidia Vera-Rubin uncores. Absent on Grace-Hopper, where scanPmu
  // simply logs "No events found" and returns.
  scanPmu(pmu_manager, PmuType::nvidia_ucf_pmu);
  scanPmu(pmu_manager, PmuType::nvidia_nvlink_c2c_pmu);
  scanPmu(pmu_manager, PmuType::nvidia_cmem_latency_pmu);
  scanPmu(pmu_manager, PmuType::nvidia_nvclink_pmu);
  scanPmu(pmu_manager, PmuType::nvidia_nvdlink_pmu);
  scanPmu(pmu_manager, PmuType::nvidia_pcie_tgt_pmu);

  // Add Neoverse v2 PMU events not found in sysfs
  pmu_manager.addEvent(
      std::make_shared<EventDef>(
          PmuType::armv8_pmuv3,
          "FP_HP_SPEC",
          EventDef::Encoding{.code = 0x8014},
          "Floating-point operation speculatively executed, half precision",
          "Counts speculatively executed half precision floating point operations."));
  pmu_manager.addEvent(
      std::make_shared<EventDef>(
          PmuType::armv8_pmuv3,
          "FP_SP_SPEC",
          EventDef::Encoding{.code = 0x8018},
          "Floating-point operation speculatively executed, single precision",
          "Counts speculatively executed single precision floating point operations."));
  pmu_manager.addEvent(
      std::make_shared<EventDef>(
          PmuType::armv8_pmuv3,
          "FP_DP_SPEC",
          EventDef::Encoding{.code = 0x801C},
          "Floating-point operation speculatively executed, double precision",
          "Counts speculatively executed double precision floating point operations."));

  pmu_manager.addEvent(
      std::make_shared<EventDef>(
          PmuType::armv8_pmuv3,
          "CODE_SPARSITY",
          EventDef::Encoding{.code = 0x11c},
          "Code sparsity",
          "Counts code sparsity events."));

  pmu_manager.addEvent(
      std::make_shared<EventDef>(
          PmuType::armv8_pmuv3,
          "PC_WRITE_SPEC",
          EventDef::Encoding{.code = 0x76},
          "Operation speculatively executed, software change of the PC",
          "Counts speculatively executed taken branches and other software changes of the PC."));
}

} // namespace neoverse_v2

namespace {

// Linux does not consistently expose implementation-defined Neoverse V3
// events through sysfs. Use V3-specific IDs so the raw encodings never collide
// with aliases discovered by scanPmu().
void addNeoverseV3CoreEvents(PmuDeviceManager& pmu_manager) {
  struct CoreEvent {
    const char* id;
    uint64_t code;
    const char* briefDesc;
    const char* fullDesc;
  };
  constexpr std::array<CoreEvent, 11> kCoreEvents{{
      {"CPU_CYCLES_V3", 0x11, "CPU cycles", "Counts processor clock cycles."},
      {"BR_RETIRED_V3",
       0x21,
       "Branch retired",
       "Counts architecturally executed branch instructions."},
      {"BR_MIS_PRED_RETIRED_V3",
       0x22,
       "Mispredicted branch retired",
       "Counts architecturally executed mispredicted branch instructions."},
      {"OP_RETIRED_V3",
       0x3A,
       "Operations retired",
       "Counts architecturally executed operations."},
      {"OP_SPEC_V3",
       0x3B,
       "Operations speculatively executed",
       "Counts speculatively executed operations."},
      {"STALL_SLOT_BACKEND_V3",
       0x3D,
       "Backend-stalled dispatch slots",
       "Counts dispatch slots unused because the backend could not accept an operation."},
      {"STALL_SLOT_FRONTEND_V3",
       0x3E,
       "Frontend-stalled dispatch slots",
       "Counts dispatch slots unused because the frontend could not deliver an operation."},
      {"STALL_SLOT_V3",
       0x3F,
       "Stalled dispatch slots",
       "Counts dispatch slots that did not retire an operation."},
      {"FP_SCALE_OPS_SPEC_V3",
       0x80C0,
       "Scalable floating-point operations speculatively executed",
       "Counts speculatively executed scalable floating-point operations."},
      {"FP_FIXED_OPS_SPEC_V3",
       0x80C1,
       "Fixed-width floating-point operations speculatively executed",
       "Counts speculatively executed fixed-width floating-point operations."},
      {"STALL_FRONTEND_FLUSH_V3",
       0x8162,
       "Frontend stalls caused by pipeline flushes",
       "Counts frontend stall cycles caused by pipeline flushes."},
  }};

  for (const auto& event : kCoreEvents) {
    pmu_manager.addEvent(
        std::make_shared<EventDef>(
            PmuType::armv8_pmuv3,
            event.id,
            EventDef::Encoding{.code = event.code},
            event.briefDesc,
            event.fullDesc));
  }
}

void addPhoenixUncoreEvents(PmuDeviceManager& pmu_manager) {
  pmu_manager.addEvent(
      std::make_shared<EventDef>(
          PmuType::arm_cspmu_mc,
          "total_data_beats",
          EventDef::Encoding{.code = 0},
          "DDR data beats transferred by the memory controller",
          "Counts DDR data beats transferred by the memory controller. Each count represents 32 bytes.",
          std::nullopt,
          EventDef::ScaleData{
              .scale_factor = 32, .scale_unit = ScaleUnit::Bytes}));
  pmu_manager.addEvent(
      std::make_shared<EventDef>(
          PmuType::arm_cmn,
          "hns_mc_reqs_local_sn",
          EventDef::Encoding{.code = 0x080D0200},
          "Local HN-S requests sent to the memory controller",
          "Counts local HN-S requests sent to the memory controller. Each request estimates 64 bytes of memory traffic.",
          std::nullopt,
          EventDef::ScaleData{
              .scale_factor = 64, .scale_unit = ScaleUnit::Bytes}));
  pmu_manager.addEvent(
      std::make_shared<EventDef>(
          PmuType::arm_cmn,
          "hns_mc_reqs_remote_sn",
          EventDef::Encoding{.code = 0x083B0200},
          "Remote HN-S requests sent to the memory controller",
          "Counts remote HN-S requests sent to the memory controller. Each request estimates 64 bytes of cross-die memory traffic.",
          std::nullopt,
          EventDef::ScaleData{
              .scale_factor = 64, .scale_unit = ScaleUnit::Bytes}));
}

} // namespace

void addArmEvents(const CpuInfo& cpu_info, PmuDeviceManager& pmu_manager) {
  // When multiple families/models are in the fleet, add a switch stmt similar
  // to addEvents in json_events/generated/intel/JsonEvents.h
  switch (cpu_info.cpu_arch) {
    case CpuArch::NEOVERSE_V2:
      neoverse_v2::addEvents(pmu_manager);
      break;
    case CpuArch::NEOVERSE_V3:
      neoverse_v2::addEvents(pmu_manager);
      addNeoverseV3CoreEvents(pmu_manager);
      // Neoverse V3 is shared by multiple SoCs. The Phoenix DMC PMU is the
      // platform discriminator for these uncore encodings.
      if (pmu_manager.getPmuGroupSize(PmuType::arm_cspmu_mc) > 0) {
        addPhoenixUncoreEvents(pmu_manager);
      }
      break;
    default:
      HBT_LOG_ERROR()
          << "Attempting to add ARM events, but model is not supported";
      break;
  }
}

} // namespace facebook::hbt::perf_event
