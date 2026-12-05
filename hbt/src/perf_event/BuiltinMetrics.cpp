// Copyright (c) Meta Platforms, Inc. and affiliates.
//
// This source code is licensed under the MIT license found in the
// LICENSE file in the root directory of this source tree.

#include "hbt/src/perf_event/BuiltinMetrics.h"
#include "hbt/src/common/System.h"
#include "hbt/src/intel_pt/IptEventBuilder.h"
#include "hbt/src/perf_event/AmdEvents.h"
#include "hbt/src/perf_event/ArmEvents.h"
#include "hbt/src/perf_event/CpuArch.h"
#include "hbt/src/perf_event/Metrics.h"
#include "hbt/src/perf_event/PmuDevices.h"
#include "hbt/src/perf_event/PmuEvent.h"
#ifdef USE_JSON_GENERATED_PERF_EVENTS
#include "hbt/src/perf_event/json_events/generated/intel/JsonEvents.h"
#endif // USE_JSON_GENERATED_PERF_EVENTS

#include <map>
#include <memory>

namespace facebook::hbt::perf_event {

using HwCacheEventInfoMap = std::pair<std::string, HwCacheEventInfo>;

const static std::vector<HwCacheEventInfoMap> kHWCacheTypes = {
    {"l1_dcache",
     HwCacheEventInfo(PERF_COUNT_HW_CACHE_L1D, "Level 1 data cache ")},
    {"l1_icache",
     HwCacheEventInfo(PERF_COUNT_HW_CACHE_L1I, "Level 1 instruction cache ")},
    {"llc", HwCacheEventInfo(PERF_COUNT_HW_CACHE_LL, "Last level cache ")},
    {"dtlb",
     HwCacheEventInfo(
         PERF_COUNT_HW_CACHE_DTLB,
         "Data translation-lookaside-buffer ")},
    {"itlb",
     HwCacheEventInfo(
         PERF_COUNT_HW_CACHE_ITLB,
         "Instruction translation-look-aside-buffer ")},
    {"branch",
     HwCacheEventInfo(PERF_COUNT_HW_CACHE_BPU, "Branch prediction unit ")},
    {"node",
     HwCacheEventInfo(PERF_COUNT_HW_CACHE_NODE, "Local memory accesses ")}};

const static std::vector<HwCacheEventInfoMap> kHWCacheOpTypes = {
    {"load", HwCacheEventInfo(PERF_COUNT_HW_CACHE_OP_READ, "load operation ")},
    {"store",
     HwCacheEventInfo(PERF_COUNT_HW_CACHE_OP_WRITE, "write operation ")},
    {"prefetch",
     HwCacheEventInfo(PERF_COUNT_HW_CACHE_OP_PREFETCH, "prefetch operation ")}};

const static std::vector<HwCacheEventInfoMap> kHWCacheResultTypes = {
    {"hits", HwCacheEventInfo(PERF_COUNT_HW_CACHE_RESULT_ACCESS, "hits")},
    {"misses", HwCacheEventInfo(PERF_COUNT_HW_CACHE_RESULT_MISS, "misses")}};

static inline std::string constructName(
    const HwCacheEventInfoMap& type,
    const HwCacheEventInfoMap& operation,
    const HwCacheEventInfoMap& result) {
  std::stringstream ss;
  ss << type.first << "_" << operation.first << "_" << result.first;
  return ss.str();
}

static inline uint64_t constructEncoding(
    const HwCacheEventInfoMap& type,
    const HwCacheEventInfoMap& operation,
    const HwCacheEventInfoMap& result) {
  // Constructing encoding based on perf_event_open(2)
  // (perf_hw_cache_id) | (perf_hw_cache_op_id << 8) |
  //                  (perf_hw_cache_op_result_id << 16)
  // See http://man7.org/linux/man-pages/man2/perf_event_open.2.html
  return (type.second.id) | (operation.second.id << 8) |
      (result.second.id << 16);
}

static inline std::string constructDescription(
    const HwCacheEventInfoMap& type,
    const HwCacheEventInfoMap& operation,
    const HwCacheEventInfoMap& result) {
  std::stringstream ss;
  ss << type.second.description << operation.second.description
     << result.second.description;
  return ss.str();
}

// A simple reducer that adds all metrics up
const ReducerFunc& getAddReducer() {
  static ReducerFunc add_reducer =
      [](const std::vector<uint64_t>& metrics) -> std::optional<double> {
    if (metrics.empty()) {
      return std::nullopt;
    }
    return std::accumulate(metrics.begin(), metrics.end(), 0);
  };
  return add_reducer;
}

// Reducer that computes rate of two metrics
// Note: this assumes event[0] is the numerator and event[1] is the denominator
//  please be aware and setup event definitions accordingly.
const ReducerFunc& getRateReducer() {
  static ReducerFunc rate_reducer =
      [](const std::vector<uint64_t>& metrics) -> std::optional<double> {
    if (metrics.size() != 2) {
      HBT_DLOG_INFO() << "Ratio Metrics are too few/many " << metrics.size();
      return std::nullopt;
    }
    const auto& num = metrics[0];
    const auto& denom = metrics[1];
    if (denom == 0) {
      HBT_DLOG_INFO() << "Ratio denom = 0";
      return std::nullopt;
    }
    return static_cast<double>(num) / static_cast<double>(denom);
  };
  return rate_reducer;
}

/// Kernel abstracted HW events.
/// The ones exposed in kernel headers
/// (linux/include/uapi/perf_event.h) as PERF_TYPE_HARDWARE.
/// PERF_TYPE_HARDWARE mapped to PmuType::generic_hardware
void populateGenericEventsHardware(
    std::shared_ptr<PmuDeviceManager> pmu_manager) {
  pmu_manager->addEvent(
      std::make_shared<EventDef>(
          PmuType::generic_hardware,
          "cpu_cycles",
          EventDef::Encoding{.code = PERF_COUNT_HW_CPU_CYCLES},
          "CPU cycles.",
          "Actual CPU cycles. Depends on frequency scaling, turbo mode and other effects."),
      std::vector<EventId>({"cpu-cycles", "cycles"}));

  pmu_manager->addEvent(
      std::make_shared<EventDef>(
          PmuType::generic_hardware,
          "instructions",
          EventDef::Encoding{.code = PERF_COUNT_HW_INSTRUCTIONS},
          "Instructions retired.",
          "Instructions executed. Does not count speculative execution."),
      std::vector<EventId>({"retired_instructions", "retired-instructions"}));

  pmu_manager->addEvent(
      std::make_shared<EventDef>(
          PmuType::generic_hardware,
          "cache_references",
          EventDef::Encoding{.code = PERF_COUNT_HW_CACHE_REFERENCES},
          "Cache references.",
          "Cache references."));

  pmu_manager->addEvent(
      std::make_shared<EventDef>(
          PmuType::generic_hardware,
          "cache_misses",
          EventDef::Encoding{.code = PERF_COUNT_HW_CACHE_MISSES},
          "Cache misses.",
          "Cache misses."));

  pmu_manager->addEvent(
      std::make_shared<EventDef>(
          PmuType::generic_hardware,
          "branch_instructions",
          EventDef::Encoding{.code = PERF_COUNT_HW_BRANCH_INSTRUCTIONS},
          "Branch instructions executed.",
          "Branch instructions executed."),
      std::vector<EventId>({"branch-instructions", "branches"}));

  pmu_manager->addEvent(
      std::make_shared<EventDef>(
          PmuType::generic_hardware,
          "branch_misses",
          EventDef::Encoding{.code = PERF_COUNT_HW_BRANCH_MISSES},
          "Retired branch instructions incorrectly predicted.",
          "Retired branch instructions incorrectly predicted."));

  pmu_manager->addEvent(
      std::make_shared<EventDef>(
          PmuType::generic_hardware,
          "bus_cycles",
          EventDef::Encoding{.code = PERF_COUNT_HW_BUS_CYCLES},
          "Bus cycles.",
          "Bus cycles."));

  pmu_manager->addEvent(
      std::make_shared<EventDef>(
          PmuType::generic_hardware,
          "ref_cycles",
          EventDef::Encoding{.code = PERF_COUNT_HW_REF_CPU_CYCLES},
          "Reference CPU cycles.",
          "CPU cycles unchanged by frequency scaling, turbo mode and other effects. "
          "In Intel this means TSC cycles."),
      std::vector<EventId>({"ref_cpu_cycles"}));

  // XXX: blacklist or do something like that to avoid showing this events
  // when unsupported.
  pmu_manager->addEvent(
      std::make_shared<EventDef>(
          PmuType::generic_hardware,
          "stalled_cycles_frontend",
          EventDef::Encoding{.code = PERF_COUNT_HW_STALLED_CYCLES_FRONTEND},
          "Stalled cycles frontend",
          "Number of Cycles that Front End was stalled (could not perform forward "
          "progress). Usually due to I-Cache misses. Unsupported in most CPUs Haswell and newer"));

  pmu_manager->addEvent(
      std::make_shared<EventDef>(
          PmuType::generic_hardware,
          "stalled_cycles_backend",
          EventDef::Encoding{.code = PERF_COUNT_HW_STALLED_CYCLES_BACKEND},
          "Stalled cycles backend",
          "Number of Cycles that Back End was stalled (could not perform forward "
          "progress). Usually due to memory bandwidth contention. Unsupported in most CPUs Haswell and newer."));
}

/// Kernel abstracted SW events.
/// The ones exposed in kernel headers
/// (linux/include/uapi/perf_event.h) as PERF_TYPE_SOFTWARE.
/// PERF_TYPE_SOFTWARE mapped to PmuType::software
void populateGenericEventsSoftware(
    std::shared_ptr<PmuDeviceManager> pmu_manager) {
  pmu_manager->addEvent(
      std::make_shared<EventDef>(
          PmuType::software,
          "cpu_clock",
          EventDef::Encoding{.code = PERF_COUNT_SW_CPU_CLOCK},
          "High-resolution per CPU timer",
          "High-resolution per CPU timer"));

  pmu_manager->addEvent(
      std::make_shared<EventDef>(
          PmuType::software,
          "task_clock",
          EventDef::Encoding{.code = PERF_COUNT_SW_TASK_CLOCK},
          "Software task clock",
          "Software task clock"));

  pmu_manager->addEvent(
      std::make_shared<EventDef>(
          PmuType::software,
          "page_faults",
          EventDef::Encoding{.code = PERF_COUNT_SW_PAGE_FAULTS},
          "Software page faults",
          "Software page faults. Both minor and major faults."));

  pmu_manager->addEvent(
      std::make_shared<EventDef>(
          PmuType::software,
          "context_switches",
          EventDef::Encoding{.code = PERF_COUNT_SW_CONTEXT_SWITCHES},
          "Software context switches.",
          "Software context switches."),
      std::vector<EventId>({"context-switches", "cs"}));

  pmu_manager->addEvent(
      std::make_shared<EventDef>(
          PmuType::software,
          "cpu_migrations",
          EventDef::Encoding{.code = PERF_COUNT_SW_CPU_MIGRATIONS},
          "Count of process/thread CPU migrations.",
          "Count of process/thread CPU migrations. "
          "These are usually triggered by imbalances in per-CPU process scheduler queues."),
      std::vector<EventId>({"cpu-migrations", "migrations"}));

  pmu_manager->addEvent(
      std::make_shared<EventDef>(
          PmuType::software,
          "page_faults_minor",
          EventDef::Encoding{.code = PERF_COUNT_SW_PAGE_FAULTS_MIN},
          "Minor software page faults",
          "Minor software page faults (those that did not require disk I/O)"),
      std::vector<EventId>(
          {"minor-faults", "minor_faults", "page-faults-minor"}));

  pmu_manager->addEvent(
      std::make_shared<EventDef>(
          PmuType::software,
          "page_faults_major",
          EventDef::Encoding{.code = PERF_COUNT_SW_PAGE_FAULTS_MAJ},
          "Major software page faults.",
          "Major software page faults (those that did require disk I/O)."),
      std::vector<EventId>(
          {"major-faults", "major_faults", "page-faults-major"}));

  pmu_manager->addEvent(
      std::make_shared<EventDef>(
          PmuType::software,
          "alignment_faults",
          EventDef::Encoding{.code = PERF_COUNT_SW_ALIGNMENT_FAULTS},
          "Alignment faults handled by kernel",
          "Alignment faults handled by kernel. "
          "These are instances where accesses are not aligned with pages. "
          "It usually has has a significant slowdown (100x or worse)."));

  pmu_manager->addEvent(
      std::make_shared<EventDef>(
          PmuType::software,
          "emulation_faults",
          EventDef::Encoding{.code = PERF_COUNT_SW_EMULATION_FAULTS},
          "Instruction emulation faults handled by kernel",
          "Instruction emulation faults handled by kernel. "
          "These are instances where software emulates an unsupported instruction. "
          "It usually has has a significant slowdown (100x or worse)."));

  pmu_manager->addEvent(
      std::make_shared<EventDef>(
          PmuType::software,
          "dummy",
          EventDef::Encoding{.code = PERF_COUNT_SW_DUMMY},
          "Dummy Event.",
          "Dummy software event that does nothing. Useful for side-band events."));

  pmu_manager->addEvent(
      std::make_shared<EventDef>(
          PmuType::software,
          "bpf_output",
          EventDef::Encoding{.code = PERF_COUNT_SW_BPF_OUTPUT},
          "eBPF Output.",
          "Event to receive output from eBPF probes."));
}

/// Kernel abstracted Tracepoint events.
/// (linux/include/uapi/perf_event.h) as PERF_TYPE_TRACEPOINT.
/// PERF_TYPE_TRACEPOINT mapped to PmuType::tracepoint
void populateGenericEventsTracepoint(
    std::shared_ptr<PmuDeviceManager> pmu_manager) {
  auto categories = pmu_manager->listTracepointCategories();
  for (const auto& category : categories) {
    auto category_events = pmu_manager->listTracepointEvents(category);
    for (const auto& [ev_name, ev_id] : category_events) {
      pmu_manager->addEvent(
          std::make_shared<EventDef>(
              PmuType::tracepoint,
              category + ":" + ev_name,
              EventDef::Encoding{.code = static_cast<uint64_t>(ev_id)},
              "Tracepoint",
              "[Tracepoint Event]"));
    }
  }
}

/// Kernel abstracted HW Cache events.
/// The ones exposed in kernel headers
/// (linux/include/uapi/perf_event.h) as PERF_TYPE_HW_CACHE.
/// PERF_TYPE_HW_CACHE mapped to PmuType::generic_hw_cache
void populateGenericEventsHardwareCache(
    std::shared_ptr<PmuDeviceManager> pmu_manager) {
  for (const auto& cache_type : kHWCacheTypes) {
    for (const auto& cache_op : kHWCacheOpTypes) {
      for (const auto& cache_result : kHWCacheResultTypes) {
        pmu_manager->addEvent(
            std::make_shared<EventDef>(
                PmuType::generic_hw_cache,
                constructName(cache_type, cache_op, cache_result),
                EventDef::Encoding{
                    .code =
                        constructEncoding(cache_type, cache_op, cache_result)},
                constructDescription(cache_type, cache_op, cache_result),
                constructDescription(cache_type, cache_op, cache_result)));
        static_assert(
            std::is_same_v<decltype(EventDef::Encoding::code), uint64_t>);
      }
    }
  }
}

void populateDefaultIptEvents(std::shared_ptr<PmuDeviceManager> pmu_manager) {
  // add a default event that should be supported by all Broadwell and later
  // Intel CPU
  auto iptEventBuilder =
      intel_pt::IptEventBuilder::createIptEventBuilder(*pmu_manager);
  if (iptEventBuilder) {
    try {
      iptEventBuilder->setPt(true).setBranch(true).setCyc(true, 0);
      pmu_manager->addEvent(iptEventBuilder->createHbtEventDef(
          "ipt-default",
          "Default Intel PT tracing event.",
          "Default Intel PT tracing event with branch and cycle count packets enabled. "
          "Cycle count threshold set to 0 (generate cyc for all eligible packet)"));
    } catch (const std::exception& e) {
      HBT_LOG_WARNING() << e.what();
    }
  }
}

void populatePredefinedEventsOffcore(
    std::shared_ptr<PmuDeviceManager> pmu_manager,
    const CpuInfo& cpu_info) {
  auto offcoreEventDef = pmu_manager->findEventDef("OFFCORE_RESPONSE");
  if (!offcoreEventDef) {
    // CLX doesn't have a general OFFCORE_RESPONSE event defined.
    // So we use OCR.ALL_PF_RFO.L3_MISS.ANY_SNOOP event instead, which has the
    // same code and umask but different msr.
    // This doesn't make any difference as we only use code and umask from the
    // generated event.
    offcoreEventDef =
        pmu_manager->findEventDef("OCR.ALL_PF_RFO.L3_MISS.ANY_SNOOP");
  }
  if (cpu_info.cpu_family == CpuFamily::INTEL && !offcoreEventDef) {
    HBT_LOG_ERROR()
        << "cannot find code and umask for offcore response event on architecture "
        << cpu_info.cpu_arch;
    return;
  }
  // define equivalent event to replace DynoPerfCounter::DRAM_ACCESS_READS
  // TODO support AMD
  if (cpu_info.cpu_family != CpuFamily::INTEL) {
    return;
  }
  switch (cpu_info.cpu_arch) {
    case CpuArch::BDW:
    case CpuArch::BDW_DE:
    case CpuArch::BDX:
      pmu_manager->addEvent(
          std::make_shared<EventDef>(
              offcoreEventDef->pmu_type,
              "DynoPerfCounter::DRAM_ACCESS_READS",
              EventDef::Encoding{
                  .code = offcoreEventDef->encoding.code,
                  .umask = offcoreEventDef->encoding.umask,
                  .msr_values = {0x3fbfc001b3}},
              "DynoPerfCounter::DRAM_ACCESS_READS on BDW/BDW_DE/BDX host",
              "This event is copy from DynoPerfCounter DRAM_ACCESS_READS event. This event is meant to be used by BDW/BDW_DE CPU only"));
      break;
    case CpuArch::SKL:
    case CpuArch::SKX:
    case CpuArch::CLX:
      pmu_manager->addEvent(
          std::make_shared<EventDef>(
              offcoreEventDef->pmu_type,
              "DynoPerfCounter::DRAM_ACCESS_READS",
              EventDef::Encoding{
                  .code = offcoreEventDef->encoding.code,
                  .umask = offcoreEventDef->encoding.umask,
                  .msr_values = {0x3fbfc005b3}},
              "DynoPerfCounter::DRAM_ACCESS_READS on SKL/SKX host",
              "This event is copy from DynoPerfCounter DRAM_ACCESS_READS event. This event is meant to be used by SKL/SKX CPU only"));
      break;
    default:
      break;
  }
}

/// Populate all events.
std::shared_ptr<PmuDeviceManager> makePmuDeviceManager() {
  // Load CPU Info
  auto cpu_info = CpuInfo::load();
  auto pmu_manager = std::make_shared<PmuDeviceManager>(cpu_info);
  populatePmuDeviceManager(pmu_manager);
  return pmu_manager;
}

void populatePmuDeviceManager(std::shared_ptr<PmuDeviceManager>& pmu_manager) {
  CpuInfo cpu_info = pmu_manager->cpuInfo;
  pmu_manager->loadSysFsPmus();

  // Add manually made Intel PT event
  if (pmu_manager->getPmuGroupSize(PmuType::intel_pt) >= 1) {
    populateDefaultIptEvents(pmu_manager);
  }

  // Add generic PMUs that are not advertised dynamically.
  if (pmu_manager->getPmuGroupSize(PmuType::cpu) ||
      pmu_manager->getPmuGroupSize(PmuType::armv8_pmuv3)) {
    // Some systems will not have CPU PMU (like VMs).
    // Those ones neither support hw and hw_cache generic events.
    // NOTE: Currently we need to manually add 'generic' AMD events (see
    // AmdEvents.cpp) as Intel definitions for generic perf events are pulled
    // in during build.
    pmu_manager->addPmu(
        std::make_shared<PmuDevice>(
            PmuTypeToStr(PmuType::generic_hardware),
            PmuType::generic_hardware,
            std::nullopt,
            PERF_TYPE_HARDWARE,
            "PMU of Generic Hardware Events",
            false));
    populateGenericEventsHardware(pmu_manager);

    pmu_manager->addPmu(
        std::make_shared<PmuDevice>(
            PmuTypeToStr(PmuType::generic_hw_cache),
            PmuType::generic_hw_cache,
            std::nullopt,
            PERF_TYPE_HW_CACHE,
            "PMU of Generic Hardware Cache Events",
            false));
    populateGenericEventsHardwareCache(pmu_manager);
  }

  if (pmu_manager->getPmuGroupSize(PmuType::software)) {
    populateGenericEventsSoftware(pmu_manager);
  } else {
    HBT_LOG_WARNING() << "PMU for software events no found.";
  }

  if (pmu_manager->getPmuGroupSize(PmuType::tracepoint)) {
    populateGenericEventsTracepoint(pmu_manager);
  }

  if (cpu_info.cpu_family == CpuFamily::AMDZEN3 ||
      cpu_info.cpu_family == CpuFamily::AMDZEN5 ||
      cpu_info.cpu_family == CpuFamily::AMDZEN6) {
    addAmdEvents(cpu_info, *pmu_manager);
  } else if (cpu_info.cpu_family == CpuFamily::INTEL) {
    //
    // Add Intel generated events
    //
#ifdef USE_JSON_GENERATED_PERF_EVENTS
    try {
      generated::addEvents(
          cpu_info.cpu_model_num, cpu_info.cpu_step_num, *pmu_manager);
    } catch (const std::invalid_argument& e) {
      HBT_LOG_ERROR() << "Could not load auto-generated events due to: \""
                      << e.what() << "\"";
    }
#endif // USE_JSON_GENERATED_PERF_EVENTS
    if (cpu_info.cpu_arch == CpuArch::SRF) {
      pmu_manager->addEvent(
          std::make_shared<EventDef>(
              PmuType::cpu,
              "L1D.REPLACEMENT",
              EventDef::Encoding{.code = 0x51, .umask = 0x01},
              "L1 data cache line replacements.",
              "Counts cache lines replaced in the L1 data cache on Sierra Forest."));
      pmu_manager->addEvent(
          std::make_shared<EventDef>(
              PmuType::cpu,
              "L2_LINES_IN.ALL",
              EventDef::Encoding{.code = 0x25, .umask = 0x1e},
              "L2 cache lines entering the E, F, M, or S state.",
              "Counts L2 cache lines entering the E, F, M, or S state on Sierra Forest."));
    }
  } else if (cpu_info.cpu_family == CpuFamily::ARM) {
    addArmEvents(cpu_info, *pmu_manager);
  } else {
    HBT_LOG_ERROR() << "Unknown CPU family\n";
  }

  // Add predefined offcore events
  if (pmu_manager->getPmuGroupSize(PmuType::cpu) >= 1) {
    populatePredefinedEventsOffcore(pmu_manager, cpu_info);
  }

  // All these will return -EINVAL if fail to add alias.
  pmu_manager->addAliases(
      "BR_MISP_RETIRED.ALL_BRANCHES",
      std::vector<EventId>({"MISPREDICTED_BRANCH_RETIRED"}));

  pmu_manager->addAliases(
      "CPU_CLK_UNHALTED.THREAD_P_ANY",
      std::vector<EventId>({"CPU_CLK_THREAD_UNHALTED.THREAD_P"}));

  pmu_manager->addAliases(
      "dtlb_load_misses", std::vector<EventId>({"dTLB-load-misses"}));

  if (cpu_info.cpu_family == CpuFamily::AMDZEN3 ||
      cpu_info.cpu_family == CpuFamily::AMDZEN5 ||
      cpu_info.cpu_family == CpuFamily::AMDZEN6) {
    if (cpu_info.cpu_arch != CpuArch::MILAN) {
      pmu_manager->addAliases(
          "l2_fill_l3_resp", std::vector<EventId>({"llc-cache-misses-oncore"}));
    }
    pmu_manager->addAliases(
        "llc_load_misses", std::vector<EventId>({"LLC-load-misses"}));
  } else {
    pmu_manager->addAliases(
        "llc_load_misses",
        std::vector<EventId>({"LLC-load-misses", "llc-cache-misses-oncore"}));
  }

  // Alias for Intel
  if (cpu_info.cpu_family == CpuFamily::INTEL) {
    pmu_manager->addAliases(
        "BR_INST_RETIRED.NEAR_TAKEN",
        std::vector<EventId>({"branch-instructions-ret-tkn"}));
    pmu_manager->addAliases(
        "L2_RQSTS.MISS", std::vector<EventId>({"l2_cache_misses"}));
  }

  // Alias for AMD
  if (cpu_info.cpu_family == CpuFamily::AMDZEN3 ||
      cpu_info.cpu_family == CpuFamily::AMDZEN5 ||
      cpu_info.cpu_family == CpuFamily::AMDZEN6) {
    pmu_manager->addAliases(
        "ex_ret_brn_tkn",
        std::vector<EventId>({"branch-instructions-ret-tkn"}));
  }

  // Alias for ARM Neoverse V2 (no retired taken-branch event)
  if (cpu_info.cpu_arch == CpuArch::NEOVERSE_V2) {
    pmu_manager->addAliases(
        "PC_WRITE_SPEC", std::vector<EventId>({"branch-instructions-ret-tkn"}));
  }
}

static void addAmdL1CacheMissMetrics(std::shared_ptr<Metrics>& metrics) {
  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_L1_ICACHE_FILL_MISSES",
          "L1 instruction cache fill misses",
          "Counts any instruction fill misses in the cache.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "l1_icache_fill_misses",
                   PmuType::cpu,
                   "l1_icache_fill_misses",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_L1_DCACHE_MISSES",
          "L1 data cache misses",
          "L1 data cache misses.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "l1_dcache_misses",
                   PmuType::cpu,
                   "l1_dcache_misses",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::VENICE,
               EventRefs{EventRef{
                   "l1_dcache_misses",
                   PmuType::cpu,
                   "zen6::l1_dcache_misses",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));
}

/// Add Builtin-Metrics, other metrics can be added dynamically.
std::shared_ptr<Metrics> makeAvailableMetrics() {
  return makeAvailableMetricsForCpu(CpuInfo::load());
}

std::shared_ptr<Metrics> makeAvailableMetricsForCpu(const CpuInfo& cpu_info) {
  auto metrics = std::make_shared<Metrics>();

  // instructions replaces DynoPerfCounterType::INSTRUCTIONS
  metrics->add(
      std::make_shared<MetricDesc>(
          "instructions",
          "Number of CPU instructions retired since the counter is enabled.",
          "Number of CPU instructions retired since the counter is enabled.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "instructions",
                   PmuType::generic_hardware,
                   "retired_instructions",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  // cycles replaces DynoPerfCounterType::CPU_CYCLES
  metrics->add(
      std::make_shared<MetricDesc>(
          "cycles",
          "Number of CPU clock cycles since the counter is enabled.",
          "Number of CPU clock cycles since the counter is enabled.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "cycles",
                   PmuType::generic_hardware,
                   "cpu_cycles",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "instructions_cycles",
          "An events group containing instructions and cycles.",
          "An events group containing instructions and cycles. "
          "Instructions and cycles are often enabled all the time and measured together. "
          "Putting them in the same group for convenience.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{
                   EventRef{
                       "instructions",
                       PmuType::generic_hardware,
                       "retired_instructions",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "cycles",
                       PmuType::generic_hardware,
                       "cpu_cycles",
                       EventExtraAttr{},
                       {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{},
          getRateReducer()));

  metrics->add(
      std::make_shared<MetricDesc>(
          "instructions_per_cycle",
          "Average number of instructions executed each clock cycle.",
          "Average number of instructions executed each clock cycle.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{
                   EventRef{
                       "instructions",
                       PmuType::generic_hardware,
                       "retired_instructions",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "cycles",
                       PmuType::generic_hardware,
                       "cpu_cycles",
                       EventExtraAttr{},
                       {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{},
          getRateReducer()));

  if (cpu_info.cpu_family == CpuFamily::INTEL) {
    metrics->add(
        std::make_shared<MetricDesc>(
            "store_forward_blocks",
            "Loads blocked by failed store-to-load forwarding.",
            "Number of loads that could not receive their data via "
            "store-to-load forwarding and had to wait for the older store to "
            "retire.",
            std::map<TOptCpuArch, EventRefs>{
                {std::nullopt,
                 EventRefs{EventRef{
                     "store_forward_blocks",
                     PmuType::cpu,
                     "LD_BLOCKS.STORE_FORWARD",
                     EventExtraAttr{},
                     {}}}}},
            1'000'000,
            System::Permissions{},
            std::vector<std::string>{}));
  } else if (
      cpu_info.cpu_family == CpuFamily::AMDZEN3 ||
      cpu_info.cpu_family == CpuFamily::AMDZEN5 ||
      cpu_info.cpu_family == CpuFamily::AMDZEN6) {
    metrics->add(
        std::make_shared<MetricDesc>(
            "store_forward_blocks",
            "Loads blocked by failed store-to-load forwarding.",
            "Number of loads that could not complete due to a non-forwardable "
            "conflict with an older store.",
            std::map<TOptCpuArch, EventRefs>{
                {std::nullopt,
                 EventRefs{EventRef{
                     "store_forward_blocks",
                     PmuType::cpu,
                     "ls_bad_status2.stli_other",
                     EventExtraAttr{},
                     {}}}}},
            1'000'000,
            System::Permissions{},
            std::vector<std::string>{}));
  }

  metrics->add(
      std::make_shared<MetricDesc>(
          "l1d_cache_misses",
          "L1 data cache misses.",
          "Counts L1 data cache replacements on Intel, L1 data cache misses "
          "on AMD, and L1 data cache refills on ARM.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "l1d_cache_misses",
                   PmuType::cpu,
                   "L1D.REPLACEMENT",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::MILAN,
               EventRefs{EventRef{
                   "l1d_cache_misses",
                   PmuType::cpu,
                   "l1_dcache_misses",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::GENOA,
               EventRefs{EventRef{
                   "l1d_cache_misses",
                   PmuType::cpu,
                   "l1_dcache_misses",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::BERGAMO,
               EventRefs{EventRef{
                   "l1d_cache_misses",
                   PmuType::cpu,
                   "l1_dcache_misses",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::TURIN,
               EventRefs{EventRef{
                   "l1d_cache_misses",
                   PmuType::cpu,
                   "l1_dcache_misses",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::VENICE,
               EventRefs{EventRef{
                   "l1d_cache_misses",
                   PmuType::cpu,
                   "zen6::l1_dcache_misses",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "l1d_cache_misses",
                   PmuType::armv8_pmuv3,
                   "l1d_cache_refill",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::NEOVERSE_V3,
               EventRefs{EventRef{
                   "l1d_cache_misses",
                   PmuType::armv8_pmuv3,
                   "l1d_cache_refill",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "l1i_cache_misses",
          "L1 instruction cache misses.",
          "Counts L2 code requests on Intel, L1 instruction cache fill "
          "misses on AMD, and L1 instruction cache refills on ARM.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "l1i_cache_misses",
                   PmuType::cpu,
                   "L2_RQSTS.ALL_CODE_RD",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::SRF,
               EventRefs{EventRef{
                   "l1i_cache_misses",
                   PmuType::cpu,
                   "ICACHE.MISSES",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::MILAN,
               EventRefs{EventRef{
                   "l1i_cache_misses",
                   PmuType::cpu,
                   "l1_icache_fill_misses",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::GENOA,
               EventRefs{EventRef{
                   "l1i_cache_misses",
                   PmuType::cpu,
                   "l1_icache_fill_misses",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::BERGAMO,
               EventRefs{EventRef{
                   "l1i_cache_misses",
                   PmuType::cpu,
                   "l1_icache_fill_misses",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::TURIN,
               EventRefs{EventRef{
                   "l1i_cache_misses",
                   PmuType::cpu,
                   "l1_icache_fill_misses",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::VENICE,
               EventRefs{EventRef{
                   "l1i_cache_misses",
                   PmuType::cpu,
                   "l1_icache_fill_misses",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "l1i_cache_misses",
                   PmuType::armv8_pmuv3,
                   "l1i_cache_refill",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::NEOVERSE_V3,
               EventRefs{EventRef{
                   "l1i_cache_misses",
                   PmuType::armv8_pmuv3,
                   "l1i_cache_refill",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  // l2_cache_misses replaces DynoPerfCounterType::L2CACHE_MISS
  if (cpu_info.cpu_family == CpuFamily::INTEL) {
    metrics->add(
        std::make_shared<MetricDesc>(
            "l2_cache_misses",
            "Core-originated cacheable demand requests missed L2",
            "Counts core-originated cacheable requests that miss the L2 cache. "
            "Requests include data and code reads, Reads-for-Ownership (RFOs), speculative accesses and hardware prefetches from L1 and L2. ",
            std::map<TOptCpuArch, EventRefs>{
                {std::nullopt,
                 EventRefs{EventRef{
                     "l2_cache_misses",
                     PmuType::cpu,
                     "l2_cache_misses",
                     EventExtraAttr{},
                     {}}}},
                {CpuArch::SRF,
                 EventRefs{EventRef{
                     "l2_cache_misses",
                     PmuType::cpu,
                     "L2_LINES_IN.ALL",
                     EventExtraAttr{},
                     {}}}}},
            100'000'000,
            System::Permissions{},
            std::vector<std::string>{}));
  } else if (
      cpu_info.cpu_family == CpuFamily::AMDZEN3 ||
      cpu_info.cpu_family == CpuFamily::AMDZEN5 ||
      cpu_info.cpu_family == CpuFamily::AMDZEN6) {
    addAmdL1CacheMissMetrics(metrics);
    metrics->add(
        std::make_shared<MetricDesc>(
            "l2_cache_misses",
            "Core-originated cacheable demand requests missed L2",
            "Counts core-originated cacheable requests that miss the L2 cache. "
            "Requests include data and code reads, Reads-for-Ownership (RFOs), speculative accesses and hardware prefetches from L2. ",
            std::map<TOptCpuArch, EventRefs>{
                {std::nullopt,
                 EventRefs{
                     EventRef{
                         "l2_cache_misses_no_prefetcher",
                         PmuType::cpu,
                         "l2_cache_misses_no_prefetcher",
                         EventExtraAttr{},
                         {}},
                     EventRef{
                         "l1_l2_pf_hit_in_l3",
                         PmuType::cpu,
                         "l1_l2_pf_hit_in_l3",
                         EventExtraAttr{},
                         {}},
                     EventRef{
                         "l1_l2_pf_miss_in_l3",
                         PmuType::cpu,
                         "l1_l2_pf_miss_in_l3",
                         EventExtraAttr{},
                         {}}}}},
            100'000'000,
            System::Permissions{},
            std::vector<std::string>{},
            getAddReducer()));
    metrics->add(
        std::make_shared<MetricDesc>(
            "l2_cache_fills_l3_reponses",
            "L2 cache fill from L3 responses",
            "Count all L3 responses to fill requests."
            "This event is specific to AMD Zen4 and Zen5 CPUs.",
            std::map<TOptCpuArch, EventRefs>{
                {std::nullopt,
                 EventRefs{EventRef{
                     "l2_fill_l3_resp",
                     PmuType::cpu,
                     "l2_fill_l3_resp",
                     EventExtraAttr{},
                     {}}}}},
            100'000'000,
            System::Permissions{},
            std::vector<std::string>{}));
    metrics->add(
        std::make_shared<MetricDesc>(
            "l2_cache_fills_l3_misses_responses",
            "L2 Fill responses except from L3 or different L2 in the same CCX.",
            "L2 Fill responses except from L3 or different L2 in the same CCX."
            "This event is specific to AMD Zen4 and Zen5 CPUs.",
            std::map<TOptCpuArch, EventRefs>{
                {std::nullopt,
                 EventRefs{EventRef{
                     "l2_fill_l3_miss_resp",
                     PmuType::cpu,
                     "l2_fill_l3_miss_resp",
                     EventExtraAttr{},
                     {}}}}},
            100'000'000,
            System::Permissions{},
            std::vector<std::string>{}));
    metrics->add(
        std::make_shared<MetricDesc>(
            "l2_cache_fills_dram_responses",
            "L2 cache fill from all DRAM or MMIO responses.",
            "L2 cache fill responses returned from either DRAM or MMIO from the same or different NUMA node.",
            std::map<TOptCpuArch, EventRefs>{
                {std::nullopt,
                 EventRefs{EventRef{
                     "l2_fill_dram_resp",
                     PmuType::cpu,
                     "l2_fill_dram_resp",
                     EventExtraAttr{},
                     {}}}}},
            100'000'000,
            System::Permissions{},
            std::vector<std::string>{}));
  }
  // l3_cache_misses replaces DynoPerfCounterType::L3CACHE_MISS
  metrics->add(
      std::make_shared<MetricDesc>(
          "l3_cache_misses",
          "Core-originated cacheable demand requests missed L3.",
          "Counts core-originated cacheable requests that miss the L3 cache (Longest Latency cache). "
          "Requests include data and code reads, Reads-for-Ownership (RFOs), speculative accesses and hardware prefetches from L1 and L2. "
          "It does not include all misses to the L3.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "l3_cache_misses",
                   PmuType::cpu,
                   "LONGEST_LAT_CACHE.MISS",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{},
          getRateReducer()));
  metrics->add(
      std::make_shared<MetricDesc>(
          "l3_cache_misses_per_instruction",
          "Core-originated cacheable demand requests missed L3 normalized by number of instructions.",
          "Counts core-originated cacheable requests that miss the L3 cache (Longest Latency cache). "
          "Requests include data and code reads, Reads-for-Ownership (RFOs), speculative accesses and hardware prefetches from L1 and L2. "
          "It does not include all misses to the L3."
          "Also count number of instructions in the same period to calculate l3 misses per instruction.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{
                   EventRef{
                       "l3_cache_misses",
                       PmuType::cpu,
                       "LONGEST_LAT_CACHE.MISS",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "instructions",
                       PmuType::generic_hardware,
                       "retired_instructions",
                       EventExtraAttr{},
                       {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{},
          getRateReducer()));

  // dram_access_reads replaces DynoPerfCounter::DRAM_ACCESS_READS
  metrics->add(
      std::make_shared<MetricDesc>(
          "dram_access_reads",
          "Memory bandwidth used for read events.",
          "Memory bandwidth used for read events. The value is inferred from Intel offcore counters.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::BDW,
               EventRefs{EventRef{
                   "dram_access_reads",
                   PmuType::cpu,
                   "DynoPerfCounter::DRAM_ACCESS_READS",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::BDW_DE,
               EventRefs{EventRef{
                   "dram_access_reads",
                   PmuType::cpu,
                   "DynoPerfCounter::DRAM_ACCESS_READS",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::BDX,
               EventRefs{EventRef{
                   "dram_access_reads",
                   PmuType::cpu,
                   "DynoPerfCounter::DRAM_ACCESS_READS",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::SKL,
               EventRefs{EventRef{
                   "dram_access_reads",
                   PmuType::cpu,
                   "DynoPerfCounter::DRAM_ACCESS_READS",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::SKX,
               EventRefs{EventRef{
                   "dram_access_reads",
                   PmuType::cpu,
                   "DynoPerfCounter::DRAM_ACCESS_READS",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::CLX,
               EventRefs{EventRef{
                   "dram_access_reads",
                   PmuType::cpu,
                   "DynoPerfCounter::DRAM_ACCESS_READS",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  // fp_instrs_single_precision replaces DynoPerfCounterType::FLOPS_SP
  metrics->add(
      std::make_shared<MetricDesc>(
          "fp_instrs_single_precision",
          "Single Precision AVX Vector floating point operation count",
          "Counts number of floating points instructions of single precision type"
          " executed by AVX vector instruction set."
          "Each instruction can be converted to operations by multipying the count"
          " with 1, 4, 8, 16 respectively.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{
                   EventRef{
                       "instr_sp_scalar",
                       PmuType::cpu,
                       "FP_ARITH_INST_RETIRED.SCALAR_SINGLE",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "instr_sp_128b_packed",
                       PmuType::cpu,
                       "FP_ARITH_INST_RETIRED.128B_PACKED_SINGLE",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "instr_sp_256b_packed",
                       PmuType::cpu,
                       "FP_ARITH_INST_RETIRED.256B_PACKED_SINGLE",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "instr_sp_512b_packed",
                       PmuType::cpu,
                       "FP_ARITH_INST_RETIRED.512B_PACKED_SINGLE",
                       EventExtraAttr{},
                       {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "fp_instrs_double_precision",
          "Double Precision AVX Vector floating point operation count",
          "Counts number of floating points instructions of double precision type"
          " executed by AVX vector instruction set."
          "Each instruction can be converted to operations by multipying the count"
          " with 1, 2, 4, 8 respectively.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{
                   EventRef{
                       "instr_dp_scalar",
                       PmuType::cpu,
                       "FP_ARITH_INST_RETIRED.SCALAR_DOUBLE",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "instr_dp_128b_packed",
                       PmuType::cpu,
                       "FP_ARITH_INST_RETIRED.128B_PACKED_DOUBLE",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "instr_dp_256b_packed",
                       PmuType::cpu,
                       "FP_ARITH_INST_RETIRED.256B_PACKED_DOUBLE",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "instr_dp_512b_packed",
                       PmuType::cpu,
                       "FP_ARITH_INST_RETIRED.512B_PACKED_DOUBLE",
                       EventExtraAttr{},
                       {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "fp_ops_all",
          "Total floating points operations",
          "Counts number of floating points operations of single precision type, double precision type, and bfloat types "
          "executed by the processor. "
          "For AMD, each event counts the # retired floating point operations. "
          "For Intel, each event counts the # retired instructions "
          "Multiply # of instructions by # of operations packed inside an instruction to calculate # operations.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::MILAN,
               EventRefs{
                   EventRef{
                       "flops_scalar",
                       PmuType::cpu,
                       "zen3/4::fp_ret_x87_fp_ops.all",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "flops_vector",
                       PmuType::cpu,
                       "zen3::fp_ret_sse_avx_ops.all",
                       EventExtraAttr{},
                       {}}}},
              {CpuArch::BERGAMO,
               EventRefs{
                   EventRef{
                       "flops_scalar",
                       PmuType::cpu,
                       "zen3/4::fp_ret_x87_fp_ops.all",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "flops_vector",
                       PmuType::cpu,
                       "zen4::fp_ret_sse_avx_ops.all",
                       EventExtraAttr{},
                       {}}}},
              {CpuArch::GENOA,
               EventRefs{
                   EventRef{
                       "flops_scalar",
                       PmuType::cpu,
                       "zen3/4::fp_ret_x87_fp_ops.all",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "flops_vector",
                       PmuType::cpu,
                       "zen4::fp_ret_sse_avx_ops.all",
                       EventExtraAttr{},
                       {}}}},
              {CpuArch::TURIN,
               EventRefs{
                   EventRef{
                       "flops_scalar",
                       PmuType::cpu,
                       "zen3/4::fp_ret_x87_fp_ops.all",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "flops_vector",
                       PmuType::cpu,
                       "zen4::fp_ret_sse_avx_ops.all",
                       EventExtraAttr{},
                       {}}}},
              // Intel by default
              {std::nullopt,
               EventRefs{
                   EventRef{
                       "instr_dp_scalar",
                       PmuType::cpu,
                       "FP_ARITH_INST_RETIRED.SCALAR_DOUBLE",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "instr_dp_128b_packed",
                       PmuType::cpu,
                       "FP_ARITH_INST_RETIRED.128B_PACKED_DOUBLE",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "instr_dp_256b_packed",
                       PmuType::cpu,
                       "FP_ARITH_INST_RETIRED.256B_PACKED_DOUBLE",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "instr_dp_512b_packed",
                       PmuType::cpu,
                       "FP_ARITH_INST_RETIRED.512B_PACKED_DOUBLE",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "instr_sp_scalar",
                       PmuType::cpu,
                       "FP_ARITH_INST_RETIRED.SCALAR_SINGLE",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "instr_sp_128b_packed",
                       PmuType::cpu,
                       "FP_ARITH_INST_RETIRED.128B_PACKED_SINGLE",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "instr_sp_256b_packed",
                       PmuType::cpu,
                       "FP_ARITH_INST_RETIRED.256B_PACKED_SINGLE",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "instr_sp_512b_packed",
                       PmuType::cpu,
                       "FP_ARITH_INST_RETIRED.512B_PACKED_SINGLE",
                       EventExtraAttr{},
                       {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "cpu_clock",
          "High-resolution sys and user CPU clock",
          "High-resolution sys and user CPU clock",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{
                   EventRef{
                       "sys_cpu_clock",
                       PmuType::software,
                       "cpu_clock",
                       EventExtraAttr::makeCountAll(),
                       {}},
                   EventRef{
                       "user_cpu_clock",
                       PmuType::software,
                       "cpu_clock",
                       EventExtraAttr::makeUserOnly(),
                       {}}}}},
          50 *
              (2.7 *
               1'000'000), // About 1000 / 50 = 20 per sec in a 2.7 Ghz CPU.
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "generic_sw",
          "All generic software events every context switch",
          "All generic software events. They are never multiplexed.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{
                   EventRef{
                       "context_switches",
                       PmuType::software,
                       "context_switches",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "cpu_migrations",
                       PmuType::software,
                       "cpu_migrations",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "page_faults",
                       PmuType::software,
                       "page_faults",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "alignment_faults",
                       PmuType::software,
                       "alignment_faults",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "emulation_faults",
                       PmuType::software,
                       "emulation_faults",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "page_faults_minor",
                       PmuType::software,
                       "page_faults_minor",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "page_faults_major",
                       PmuType::software,
                       "page_faults_major",
                       EventExtraAttr{},
                       {}}}}},
          10'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "page_faults",
          "Software Page faults",
          "Major and minor page faults",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{
                   EventRef{
                       "page_faults",
                       PmuType::software,
                       "page_faults",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "page_faults_minor",
                       PmuType::software,
                       "page_faults_minor",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "page_faults_major",
                       PmuType::software,
                       "page_faults_major",
                       EventExtraAttr{},
                       {}},
               }}},
          10'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "system_calls",
          "System calls Tracepoint",
          "System calls Tracepoint Event",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{
                   EventRef{
                       "sys_enter_clone",
                       PmuType::tracepoint,
                       "syscalls:sys_enter_clone",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "sys_enter_clone",
                       PmuType::tracepoint,
                       "syscalls:sys_enter_mmap",
                       EventExtraAttr{},
                       {}},
               }}},
          10'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "dqos",
          "System-derived estimation of Dyno QoS",
          "IPC and Scheduler stats. Requires root. Make sure /proc/sys/kernel/sched_schedstats is set.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{
                   EventRef{
                       "cpu_clock",
                       PmuType::software,
                       "cpu_clock",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "instructions",
                       PmuType::generic_hardware,
                       "retired_instructions",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "cycles",
                       PmuType::generic_hardware,
                       "cpu_cycles",
                       EventExtraAttr{},
                       {}},

                   EventRef{
                       "context_switches",
                       PmuType::software,
                       "context_switches",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "page_faults_minor",
                       PmuType::software,
                       "page_faults_minor",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "page_faults_major",
                       PmuType::software,
                       "page_faults_major",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "alignment_faults",
                       PmuType::software,
                       "alignment_faults",
                       EventExtraAttr{},
                       {}},

                   EventRef{
                       "blocked_ns",
                       PmuType::tracepoint,
                       "sched:sched_stat_blocked",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "iowait_ns",
                       PmuType::tracepoint,
                       "sched:sched_stat_iowait",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "runtime_ns",
                       PmuType::tracepoint,
                       "sched:sched_stat_runtime",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "sleep_ns",
                       PmuType::tracepoint,
                       "sched:sched_stat_sleep",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "wait_ns",
                       PmuType::tracepoint,
                       "sched:sched_stat_wait",
                       EventExtraAttr{},
                       {}}}}},
          100'000'000, // Approx. 10 times per second
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "ipc",
          "IPC including user, kernel, and hypervisor.",
          "Intructions-per-Cycle (IPC) including user, kernel, and hypervisor. ",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{
                   EventRef{
                       "cycles",
                       PmuType::generic_hardware,
                       "cpu_cycles",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "instructions",
                       PmuType::generic_hardware,
                       "retired_instructions",
                       EventExtraAttr{},
                       {}}}}},
          50 *
              (2.7 *
               1'000'000), // About 1000 / 50 = 20 per sec in a 2.7 Ghz CPU.
          System::Permissions{},
          std::vector<std::string>{"ipc"}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "cs_ipc",
          "Context switch-based IPC including user, kernel, and hypervisor.",
          "Context switch-based Intructions-per-Cycle (IPC) including user, kernel, and hypervisor. ",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{
                   EventRef{
                       "context_switches",
                       PmuType::software,
                       "context_switches",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "cycles",
                       PmuType::generic_hardware,
                       "cpu_cycles",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "instructions",
                       PmuType::generic_hardware,
                       "retired_instructions",
                       EventExtraAttr{},
                       {}}}}},
          1, // Every 1 context switches.
          System::Permissions{},
          std::vector<std::string>{"ipc"}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "cycles_breakdown",
          "Cycles in user, kernel and idle.",
          "Time (ref-cycles) and cycles spent in user (ring 3) or kernel (ring 0)",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{
                   EventRef{
                       "ref_cycles",
                       PmuType::generic_hardware,
                       "ref_cpu_cycles",
                       EventExtraAttr::makeUserOnly(),
                       {}},
                   EventRef{
                       "ucycles",
                       PmuType::generic_hardware,
                       "cpu_cycles",
                       EventExtraAttr::makeUserOnly(),
                       {}},
                   EventRef{
                       "kcycles",
                       PmuType::generic_hardware,
                       "cpu_cycles",
                       EventExtraAttr::makeKernelOnly(),
                       {}},
               }}},
          50 *
              (2.7 *
               1'000'000), // About 1000 / 50 = 20 per sec in a 2.7 Ghz CPU.
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "topdown_l4_mem",
          "External memory (DRAM) bandwidth and latency",
          "External memory (DRAM) bandwidth and latency.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::BDX,
               EventRefs{
                   EventRef{
                       "unhalted",
                       PmuType::cpu,
                       "CPU_CLK_UNHALTED.THREAD_P_ANY",
                       EventExtraAttr::makeCountAll(),
                       {}},
                   // BW requires require special countermasks which is
                   // currently not supported.
                   // OFFCORE_REQUESTS_OUTSTANDING.ALL_DATA_RD:c4
                   EventRef{
                       "outstanding_bw",
                       PmuType::cpu,
                       "OFFCORE_REQUESTS_OUTSTANDING.ALL_DATA_RD",
                       EventExtraAttr::makeCountAll(),
                       {}},
                   EventRef{
                       "outstanding_lat",
                       PmuType::cpu,
                       "OFFCORE_REQUESTS_OUTSTANDING.CYCLES_WITH_DATA_RD",
                       EventExtraAttr::makeCountAll(),
                       {}},
                   EventRef{
                       "cycles",
                       PmuType::generic_hardware,
                       "cpu_cycles",
                       EventExtraAttr{},
                       {}},
               }}},
          50 *
              (2.7 *
               1'000'000), // About 1000 / 50 = 20 per sec in a 2.7 Ghz CPU.
          System::Permissions{},
          std::vector<std::string>{"topdown_l4_mem"}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "topdown_l3_icache",
          "Fraction of cycles the CPU was stalled due to instruction cache misses",
          "Fraction of cycles the CPU was stalled due to instruction cache misses.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::BDX,
               EventRefs{
                   EventRef{
                       "ifdata",
                       PmuType::cpu,
                       "ICACHE.IFDATA_STALL",
                       EventExtraAttr::makeCountAll(),
                       {}},
                   EventRef{
                       "cycles",
                       PmuType::generic_hardware,
                       "cpu_cycles",
                       EventExtraAttr{},
                       {}},
               }}},
          50 *
              (2.7 *
               1'000'000), // About 1000 / 50 = 20 per sec in a 2.7 Ghz CPU.
          System::Permissions{},
          std::vector<std::string>{"topdown_l3_icache"}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "topdown_l3_L1_bound",
          "Fraction of cycles the CPU was stalled due to L1 data cache misses",
          "Fraction of cycles the CPU was stalled due to L1 data cache misses.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::BDX,
               EventRefs{
                   EventRef{
                       "mem_stalls",
                       PmuType::cpu,
                       "CYCLE_ACTIVITY.STALLS_MEM_ANY",
                       EventExtraAttr::makeCountAll(),
                       {}},
                   EventRef{
                       "l1_miss",
                       PmuType::cpu,
                       "CYCLE_ACTIVITY.STALLS_L1D_MISS",
                       EventExtraAttr::makeCountAll(),
                       {}},
                   EventRef{
                       "cycles",
                       PmuType::generic_hardware,
                       "cpu_cycles",
                       EventExtraAttr{},
                       {}},
               }}},
          50 *
              (2.7 *
               1'000'000), // About 1000 / 50 = 20 per sec in a 2.7 Ghz CPU.
          System::Permissions{},
          std::vector<std::string>{"topdown_l3_L1_bound"}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "topdown_l3_L2_bound",
          "Estimates how often the CPU was stalled due to L2 cache accesses by loads.",
          "Estimates how often the CPU was stalled due to L2 cache accesses by loads.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::BDX,
               EventRefs{
                   EventRef{
                       "cycles",
                       PmuType::generic_hardware,
                       "cpu_cycles",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "l1_miss",
                       PmuType::cpu,
                       "CYCLE_ACTIVITY.STALLS_L1D_MISS",
                       EventExtraAttr::makeCountAll(),
                       {}},
                   EventRef{
                       "l2_miss",
                       PmuType::cpu,
                       "CYCLE_ACTIVITY.STALLS_L2_MISS",
                       EventExtraAttr::makeCountAll(),
                       {}}}}},
          50 *
              (2.7 *
               1'000'000), // About 1000 / 50 = 20 per sec in a 2.7 Ghz CPU.
          System::Permissions{},
          std::vector<std::string>{"topdown_l3_L2_bound"}));

  ///
  /// Modified from original Intel's TopDown
  /// First three events go to fixed counters for all events to run
  /// without multiplexing.
  ///
  /// Add CPU_CLK_UNHALTED.REF_TSC without user space filter to
  /// estimate time spent outside of userspace.
  ///
  metrics->add(
      std::make_shared<MetricDesc>(
          "topdown_l1",
          "Improved version of Intel's Top-Down top level.",
          "Improved version of Intel's Top-Down top level.\n"
          "Identifies where and why CPU compute power is wasted."
          "Also have tsc_unhalted tracking userspace time. "
          "The ratio of tsc_unhalted/duration indicates the time spent in "
          "user space.\n"
          "Provides how many CPU is halted, how much is spent in kernel and user space "
          " and a breakdown of how many pipeline slots are wasted due "
          "to each hardware bottleneck.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::SKX,
               EventRefs{
                   // Note: There are two events for CPU_CLK_UNHALTED:
                   // CPU_CLK_UNHALTED.THREAD_ANY and
                   // CPU_CLK_UNHALTED.THREAD_P_ANY
                   // but only the latter is scheduled in the fixed counter
                   // (despite Intel's JSON description stating the opposite).
                   EventRef{
                       "unhalted",
                       PmuType::cpu,
                       "CPU_CLK_UNHALTED.THREAD_P_ANY",
                       EventExtraAttr::makeCountAll(),
                       {}},

                   EventRef{
                       "retired",
                       PmuType::cpu,
                       "UOPS_RETIRED.RETIRE_SLOTS",
                       EventExtraAttr::makeCountAll(),
                       {}},

                   // Rescale to nanoseconds since boot (kernel time).
                   // Useful to know what fraction of time was spent in kernel.
                   // Use TSC counter because cycles counter is used time.
                   EventRef{
                       "unhalted_time",
                       PmuType::cpu,
                       "CPU_CLK_UNHALTED.REF_TSC",
                       EventExtraAttr::makeUserOnly(),
                       {.flags = EventValueTransforms::TscToKernelTime}},

                   EventRef{
                       "issued",
                       PmuType::cpu,
                       "UOPS_ISSUED.ANY",
                       EventExtraAttr::makeCountAll(),
                       {}},

                   EventRef{
                       "recovery",
                       PmuType::cpu,
                       "INT_MISC.RECOVERY_CYCLES_ANY",
                       EventExtraAttr::makeCountAll(),
                       {}},

                   EventRef{
                       "not_delivered",
                       PmuType::cpu,
                       "IDQ_UOPS_NOT_DELIVERED.CORE",
                       EventExtraAttr::makeCountAll(),
                       {}}}},
              {CpuArch::BDW,
               EventRefs{
                   // Note: There are two events for CPU_CLK_UNHALTED:
                   // CPU_CLK_UNHALTED.THREAD_ANY and
                   // CPU_CLK_UNHALTED.THREAD_P_ANY
                   // but only the latter is scheduled in the fixed counter
                   // (despite Intel's JSON description stating the opposite).
                   EventRef{
                       "unhalted",
                       PmuType::cpu,
                       "CPU_CLK_UNHALTED.THREAD_P_ANY",
                       EventExtraAttr::makeCountAll(),
                       {}},

                   EventRef{
                       "retired",
                       PmuType::cpu,
                       "UOPS_RETIRED.RETIRE_SLOTS",
                       EventExtraAttr::makeCountAll(),
                       {}},

                   // Rescale to nanoseconds since boot (kernel time).
                   // Useful to know what fraction of time was spent in kernel.
                   // Use TSC counter because cycles counter is used time.
                   EventRef{
                       "unhalted_time",
                       PmuType::cpu,
                       "CPU_CLK_UNHALTED.REF_TSC",
                       EventExtraAttr::makeUserOnly(),
                       {.flags = EventValueTransforms::TscToKernelTime}},

                   EventRef{
                       "issued",
                       PmuType::cpu,
                       "UOPS_ISSUED.ANY",
                       EventExtraAttr::makeCountAll(),
                       {}},

                   EventRef{
                       "recovery",
                       PmuType::cpu,
                       "INT_MISC.RECOVERY_CYCLES_ANY",
                       EventExtraAttr::makeCountAll(),
                       {}},

                   EventRef{
                       "not_delivered",
                       PmuType::cpu,
                       "IDQ_UOPS_NOT_DELIVERED.CORE",
                       EventExtraAttr::makeCountAll(),
                       {}}}}},
          50 *
              (2.7 *
               1'000'000), // About 1000 / 50 = 20 per sec in a 2.7 Ghz CPU.
          System::Permissions{},
          std::vector<std::string>{"topdown"}));

  if (cpu_info.cpu_family == CpuFamily::ARM) {
    addArmCoreMetrics(metrics);
  } else if (cpu_info.cpu_family == CpuFamily::INTEL) {
    // The config-events catalog exposes Intel L1 cache metrics under these
    // existing host IDs. Include the same definitions in the compiled task
    // snapshot so task-key resolution is identical with or without config
    // events. SPR and SRF also reuse the host IDs for L2 and L3.
    addIntelCoreMetrics(metrics);
  }

  return metrics;
}

void addAmdCoreMetrics(std::shared_ptr<Metrics>& metrics) {
  addAmdL1CacheMissMetrics(metrics);

  // L1 Instruction Cache Metrics
  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_L1_ICACHE_INSTR_FETCHES",
          "L1 instruction cache instruction fetches",
          "L1 instruction cache instruction fetches.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "l1_icache_instr_fetches",
                   PmuType::cpu,
                   "l1_icache_instr_fetches",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_L1_ICACHE_INSTR_FETCHES_MISSES",
          "L1 instruction cache instruction fetch misses",
          "L1 instruction cache instruction fetch misses.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "l1_icache_instr_fetches_misses",
                   PmuType::cpu,
                   "l1_icache_instr_fetches_misses",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  // L1 Data Cache Metrics
  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_L1_DCACHE_ACCESSES",
          "L1 data cache accesses",
          "L1 data cache accesses.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "l1_dcache_accesses",
                   PmuType::cpu,
                   "l1_dcache_accesses",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  // L2 Cache Metrics
  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_L2_ICACHE_FILL_MISSES",
          "L2 instruction cache fill misses",
          "L2 instruction cache fill misses.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "l2_icache_fill_misses",
                   PmuType::cpu,
                   "l2_icache_fill_misses",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_L2_DCACHE_ACCESSES",
          "L2 data cache accesses",
          "L2 data cache accesses excluding L2 prefetcher.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "l2_dcache_accesses",
                   PmuType::cpu,
                   "l2_dcache_accesses",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::VENICE,
               EventRefs{EventRef{
                   "l2_dcache_accesses",
                   PmuType::cpu,
                   "zen6::l2_dcache_accesses",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_L2_DCACHE_MISSES",
          "L2 data cache misses",
          "L2 data cache misses excluding L2 prefetcher.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "l2_dcache_misses",
                   PmuType::cpu,
                   "l2_dcache_misses",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  // L2 with Prefetcher Metrics
  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_L2_ACCESSES",
          "L2 cache accesses",
          "L2 cache accesses including L2 prefetcher.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "l2_accesses",
                   PmuType::cpu,
                   "l2_accesses",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::VENICE,
               EventRefs{EventRef{
                   "l2_accesses",
                   PmuType::cpu,
                   "zen6::l2_accesses",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_L2_MISSES",
          "L2 cache misses",
          "L2 cache misses including L2 prefetcher.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "l2_misses",
                   PmuType::cpu,
                   "l2_misses",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_L2_PREFETCHER_HITS_IN_L2",
          "L2 prefetcher hits in L2",
          "L2 prefetcher requests that hit in L2 cache.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "l2_prefetcher_hits_in_l2",
                   PmuType::cpu,
                   "l2_prefetcher_hits_in_l2",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_L2_PREFETCHER_HITS_IN_L3",
          "L2 prefetcher hits in L3",
          "L2 prefetcher requests that hit in L3 cache.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "l2_prefetcher_hits_in_l3",
                   PmuType::cpu,
                   "l2_prefetcher_hits_in_l3",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_L2_PREFETCHER_MISSES_IN_L3",
          "L2 prefetcher misses in L3",
          "L2 prefetcher requests that miss in L3 cache.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "l2_prefetcher_misses_in_l3",
                   PmuType::cpu,
                   "l2_prefetcher_misses_in_l3",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  // FLOPS Metrics
  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_RETIRED_X87_FLOPS",
          "Retired x87 floating-point operations",
          "Retired x87 floating-point operations.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "retired_x87_flops",
                   PmuType::cpu,
                   "retired_x87_flops",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  // Branch Metrics
  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_RETIRED_BRANCH_INSTRUCTIONS",
          "Retired branch instructions",
          "Retired branch instructions.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "retired_branch_instructions",
                   PmuType::cpu,
                   "retired_branch_instructions",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_RETIRED_BRANCH_MISPRED",
          "Retired branch instructions mispredicted",
          "Retired branch instructions mispredicted.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "retired_branch_mispred",
                   PmuType::cpu,
                   "retired_branch_mispred",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_RETIRED_FAR_CONTROL_TRANSFER",
          "Retired far control transfers",
          "Retired far control transfers.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "retired_far_control_transfer",
                   PmuType::cpu,
                   "retired_far_control_transfer",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  // TLB Metrics
  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_DTLB_MISSES",
          "Data TLB misses",
          "Data TLB misses.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "dtlb_misses",
                   PmuType::cpu,
                   "dtlb_misses",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_DTLB_ACCESSES",
          "Data TLB accesses",
          "Data TLB accesses.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "dtlb_accesses",
                   PmuType::cpu,
                   "dtlb_accesses",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_ITLB_MISSES",
          "Instruction TLB misses",
          "Instruction TLB misses.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "itlb_misses",
                   PmuType::cpu,
                   "itlb_misses",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_ITLB_ACCESSES",
          "Instruction TLB accesses",
          "Instruction TLB accesses.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "itlb_accesses",
                   PmuType::cpu,
                   "itlb_accesses",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_LOAD_PLUS_STORE_DTLB_MISSES",
          "Load and store data TLB misses",
          "Load and store data TLB misses.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "load_plus_store_dtlb_misses",
                   PmuType::cpu,
                   "load_plus_store_dtlb_misses",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  // Stall Cycles Metrics
  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_STALLED_CYCLES_BACK_PRESSURE",
          "Stalled cycles due to back pressure",
          "Stalled cycles due to back pressure.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "stalled_cycles_back_pressure",
                   PmuType::cpu,
                   "stalled_cycles_back_pressure",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::VENICE,
               EventRefs{EventRef{
                   "stalled_cycles_back_pressure",
                   PmuType::cpu,
                   "zen6::stalled_cycles_back_pressure",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_STALLED_CYCLES_IDQ_EMPTY",
          "Stalled cycles due to IDQ empty",
          "Stalled cycles due to instruction decode queue empty.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "stalled_cycles_idq_empty",
                   PmuType::cpu,
                   "stalled_cycles_idq_empty",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::VENICE,
               EventRefs{EventRef{
                   "stalled_cycles_idq_empty",
                   PmuType::cpu,
                   "zen6::stalled_cycles_idq_empty",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_STALLED_CYCLES_ANY",
          "Stalled cycles due to any reason",
          "Stalled cycles due to any reason.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "stalled_cycles_any",
                   PmuType::cpu,
                   "stalled_cycles_any",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::VENICE,
               EventRefs{EventRef{
                   "stalled_cycles_any",
                   PmuType::cpu,
                   "zen6::stalled_cycles_any",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  // IC Cache Fill Metrics
  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_IC_CACHE_FILL_L2",
          "Instruction cache fills from L2",
          "Instruction cache fills from L2 cache.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "ic_cache_fill_l2",
                   PmuType::cpu,
                   "ic_cache_fill_l2",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_IC_CACHE_FILL_SYS",
          "Instruction cache fills from system",
          "Instruction cache fills from system memory.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "ic_cache_fill_sys",
                   PmuType::cpu,
                   "ic_cache_fill_sys",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  // MAB Metrics
  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_LS_ALLOC_MAB_COUNT",
          "Load-store MAB allocations",
          "Load-store miss address buffer allocations.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "ls_alloc_mab_count",
                   PmuType::cpu,
                   "ls_alloc_mab_count",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_LS_MAB_ALLOC_PIPES",
          "Load-store MAB allocated to pipes",
          "Load-store miss address buffer allocated to pipes.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "ls_mab_alloc_pipes",
                   PmuType::cpu,
                   "ls_mab_alloc_pipes",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::VENICE,
               EventRefs{EventRef{
                   "ls_mab_alloc_pipes",
                   PmuType::cpu,
                   "zen6::ls_mab_alloc_pipes",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_IC_MAB_REQUEST",
          "Instruction cache MAB requests",
          "Instruction cache miss address buffer requests.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "ic_mab_request",
                   PmuType::cpu,
                   "ic_mab_request",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::VENICE,
               EventRefs{EventRef{
                   "ic_mab_request",
                   PmuType::cpu,
                   "zen6::ic_mab_request",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_IC_MAB_REQUESTS_PREFETCH",
          "Instruction cache MAB prefetch requests",
          "Instruction cache miss address buffer prefetch requests.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "ic_mab_requests_prefetch",
                   PmuType::cpu,
                   "ic_mab_requests_prefetch",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_IC_MAB_REQUESTS_DEMAND",
          "Instruction cache MAB demand requests",
          "Instruction cache miss address buffer demand requests.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "ic_mab_requests_demand",
                   PmuType::cpu,
                   "ic_mab_requests_demand",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  // Uops Metrics
  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_RETIRED_UOPS",
          "Retired micro-ops",
          "Retired micro-operations.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "retired_uops",
                   PmuType::cpu,
                   "retired_uops",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_DE_UOPS_DISPATCHED_OP_CACHE",
          "Micro-ops dispatched from op cache",
          "Micro-operations dispatched from op cache.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "de_uops_dispatched_op_cache",
                   PmuType::cpu,
                   "de_uops_dispatched_op_cache",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_DE_UOPS_DISPATCHED_DECODER",
          "Micro-ops dispatched from decoder",
          "Micro-operations dispatched from decoder.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "de_uops_dispatched_decoder",
                   PmuType::cpu,
                   "de_uops_dispatched_decoder",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  // Dispatch Slots Metrics (Zen4 stall events)
  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_DISPATCH_SLOTS",
          "Dispatch slots",
          "Dispatch slots available (same as unhalted cycles).",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "dispatch_slots",
                   PmuType::cpu,
                   "dispatch_slots",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_FRONTEND_BOUND_STALLS",
          "Frontend bound stalls",
          "Stall cycles due to frontend bound conditions (Zen4).",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "frontend_bound_stalls",
                   PmuType::cpu,
                   "frontend_bound_stalls",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_BACKEND_BOUND_STALLS",
          "Backend bound stalls",
          "Stall cycles due to backend bound conditions (Zen4).",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "backend_bound_stalls",
                   PmuType::cpu,
                   "backend_bound_stalls",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_SMT_CONTENTION_STALLS",
          "SMT contention stalls",
          "Stall cycles due to SMT contention (Zen4).",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "smt_contention_stalls",
                   PmuType::cpu,
                   "smt_contention_stalls",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  // Venice-only core metrics.
  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_RETIRED_SSE_AVX_FLOPS",
          "Retired SSE/AVX floating-point operations",
          "Retired SSE/AVX floating-point operations.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::VENICE,
               EventRefs{EventRef{
                   "retired_sse_avx_flops",
                   PmuType::cpu,
                   "zen6::retired_sse_avx_flops",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_BAD_SPECULATION",
          "Bad speculation",
          "Ops dispatched that did not retire.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::VENICE,
               EventRefs{EventRef{
                   "bad_speculation",
                   PmuType::cpu,
                   "zen6::bad_speculation",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_SW_PREFETCH_TOTAL",
          "Software prefetch total",
          "All software prefetch data cache fills.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::VENICE,
               EventRefs{EventRef{
                   "sw_prefetch_total",
                   PmuType::cpu,
                   "zen6::sw_prefetch_total",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "CORE_INEFFICIENT_SW_PREFETCH",
          "Inefficient software prefetches",
          "Inefficient software prefetches.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::VENICE,
               EventRefs{EventRef{
                   "inefficient_sw_prefetch",
                   PmuType::cpu,
                   "zen6::inefficient_sw_prefetch",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));
}

void addArmCoreMetrics(std::shared_ptr<Metrics>& metrics) {
  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_L1_ICACHE_REFILL",
          "L1 instruction cache refill",
          "Counts any instruction fetch which misses in the cache.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "l1i_cache_refill",
                   PmuType::armv8_pmuv3,
                   "l1i_cache_refill",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::NEOVERSE_V3,
               EventRefs{EventRef{
                   "l1i_cache_refill",
                   PmuType::armv8_pmuv3,
                   "l1i_cache_refill",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_L1_DCACHE_REFILL",
          "L1 data cache refill",
          "Counts any load or store operation or page table walk access which causes data to be read from outside the L1, including accesses which do not allocate into L1.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "l1d_cache_refill",
                   PmuType::armv8_pmuv3,
                   "l1d_cache_refill",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::NEOVERSE_V3,
               EventRefs{EventRef{
                   "l1d_cache_refill",
                   PmuType::armv8_pmuv3,
                   "l1d_cache_refill",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_L1I_CACHE",
          "L1 instruction cache access",
          "Counts instruction fetches that access the L1 instruction cache. Denominator for the L1 instruction-cache miss ratio.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "l1i_cache",
                   PmuType::armv8_pmuv3,
                   "l1i_cache",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::NEOVERSE_V3,
               EventRefs{EventRef{
                   "l1i_cache",
                   PmuType::armv8_pmuv3,
                   "l1i_cache",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_L1D_CACHE",
          "L1 data cache access",
          "Counts level 1 data cache accesses from any load or store operation. Denominator for the L1 data-cache miss ratio.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "l1d_cache",
                   PmuType::armv8_pmuv3,
                   "l1d_cache",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::NEOVERSE_V3,
               EventRefs{EventRef{
                   "l1d_cache",
                   PmuType::armv8_pmuv3,
                   "l1d_cache",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_L2_CACHE_REFILL",
          "L2 cache refill",
          "Counts any cacheable transaction from L1 which causes data to be read from outside the core. L2 refills caused by stashes into L2 should not be counted.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "l2d_cache_refill",
                   PmuType::armv8_pmuv3,
                   "l2d_cache_refill",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::NEOVERSE_V3,
               EventRefs{EventRef{
                   "l2d_cache_refill",
                   PmuType::armv8_pmuv3,
                   "l2d_cache_refill",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_L3_CACHE_REFILL",
          "L3 cache refill",
          "Counts for any cacheable read transaction returning data from the SCU for which the data source was outside the cluster. Transactions such as ReadUnique are counted here as 'read' transactions, even though they can be generated by store instructions.",
          // Not all ARM platforms expose L3 cache events via armv8_pmuv3.
          // Hypervisor PMU event filtering (e.g. on AWS Graviton 5) may
          // hide these even when the hardware supports them. The caller
          // must handle perf_event_open failure gracefully.
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "l3d_cache_refill",
                   PmuType::armv8_pmuv3,
                   "l3d_cache_refill",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::NEOVERSE_V3,
               EventRefs{EventRef{
                   "l3d_cache_refill",
                   PmuType::armv8_pmuv3,
                   "l3d_cache_refill",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_FP_HP_SPEC",
          "Floating-point operation speculatively executed, half precision",
          "Counts speculatively executed half precision floating point operations.",
          // FP_*_SPEC are implementation-defined events that may be
          // filtered by hypervisors. The caller must handle
          // perf_event_open failure gracefully.
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "FP_HP_SPEC",
                   PmuType::armv8_pmuv3,
                   "FP_HP_SPEC",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::NEOVERSE_V3,
               EventRefs{EventRef{
                   "FP_HP_SPEC",
                   PmuType::armv8_pmuv3,
                   "FP_HP_SPEC",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_FP_SP_SPEC",
          "Floating-point operation speculatively executed, single precision",
          "Counts speculatively executed single precision floating point operations.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "FP_SP_SPEC",
                   PmuType::armv8_pmuv3,
                   "FP_SP_SPEC",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::NEOVERSE_V3,
               EventRefs{EventRef{
                   "FP_SP_SPEC",
                   PmuType::armv8_pmuv3,
                   "FP_SP_SPEC",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_FP_DP_SPEC",
          "Floating-point operation speculatively executed, double precision",
          "Counts speculatively executed double precision floating point operations.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "FP_DP_SPEC",
                   PmuType::armv8_pmuv3,
                   "FP_DP_SPEC",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::NEOVERSE_V3,
               EventRefs{EventRef{
                   "FP_DP_SPEC",
                   PmuType::armv8_pmuv3,
                   "FP_DP_SPEC",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_FP_SCALE_OPS_SPEC",
          "Scalable floating-point operations speculatively executed",
          "Counts speculatively executed scalable floating-point operations on Neoverse V3.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V3,
               EventRefs{EventRef{
                   "FP_SCALE_OPS_SPEC_V3",
                   PmuType::armv8_pmuv3,
                   "FP_SCALE_OPS_SPEC_V3",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_FP_FIXED_OPS_SPEC",
          "Fixed-width floating-point operations speculatively executed",
          "Counts speculatively executed fixed-width floating-point operations on Neoverse V3.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V3,
               EventRefs{EventRef{
                   "FP_FIXED_OPS_SPEC_V3",
                   PmuType::armv8_pmuv3,
                   "FP_FIXED_OPS_SPEC_V3",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_LL_CACHE_MISS_RD",
          "Last level cache miss read",
          "Counts the number of read transactions that a processor core requests from memory but are not found in the Last-Level cache (L3 cache).",
          // Not all ARM platforms expose last-level cache miss events via
          // armv8_pmuv3. Hypervisor PMU event filtering (e.g. on AWS
          // Graviton 5) may hide these even when the hardware supports
          // them. The caller must handle perf_event_open failure gracefully.
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "ll_cache_miss_rd",
                   PmuType::armv8_pmuv3,
                   "ll_cache_miss_rd",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::NEOVERSE_V3,
               EventRefs{EventRef{
                   "ll_cache_miss_rd",
                   PmuType::armv8_pmuv3,
                   "ll_cache_miss_rd",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_DTLB_WALK",
          "Data TLB walk",
          "Counts data TLB walks caused by misses in the data TLB.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "dtlb_walk",
                   PmuType::armv8_pmuv3,
                   "dtlb_walk",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::NEOVERSE_V3,
               EventRefs{EventRef{
                   "dtlb_walk",
                   PmuType::armv8_pmuv3,
                   "dtlb_walk",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_ITLB_WALK",
          "Instruction TLB walk",
          "Counts instruction TLB walks caused by misses in the instruction TLB.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "itlb_walk",
                   PmuType::armv8_pmuv3,
                   "itlb_walk",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::NEOVERSE_V3,
               EventRefs{EventRef{
                   "itlb_walk",
                   PmuType::armv8_pmuv3,
                   "itlb_walk",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_CODE_SPARSITY",
          "Code sparsity",
          "Counts code sparsity events.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "code_sparsity",
                   PmuType::armv8_pmuv3,
                   "CODE_SPARSITY",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::NEOVERSE_V3,
               EventRefs{EventRef{
                   "code_sparsity",
                   PmuType::armv8_pmuv3,
                   "CODE_SPARSITY",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  // L1 Data TLB events
  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_L1D_TLB",
          "L1 data TLB access",
          "Counts the number of L1 data TLB accesses. This is event 0x25.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "l1d_tlb",
                   PmuType::armv8_pmuv3,
                   "l1d_tlb",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::NEOVERSE_V3,
               EventRefs{EventRef{
                   "l1d_tlb",
                   PmuType::armv8_pmuv3,
                   "l1d_tlb",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_L1D_TLB_REFILL",
          "L1 data TLB refill",
          "Counts the number of L1 data TLB refills (misses). This is event 0x05.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "l1d_tlb_refill",
                   PmuType::armv8_pmuv3,
                   "l1d_tlb_refill",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::NEOVERSE_V3,
               EventRefs{EventRef{
                   "l1d_tlb_refill",
                   PmuType::armv8_pmuv3,
                   "l1d_tlb_refill",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  // L1 Instruction TLB events
  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_L1I_TLB",
          "L1 instruction TLB access",
          "Counts the number of L1 instruction TLB accesses. This is event 0x26.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "l1i_tlb",
                   PmuType::armv8_pmuv3,
                   "l1i_tlb",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::NEOVERSE_V3,
               EventRefs{EventRef{
                   "l1i_tlb",
                   PmuType::armv8_pmuv3,
                   "l1i_tlb",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_L1I_TLB_REFILL",
          "L1 instruction TLB refill",
          "Counts the number of L1 instruction TLB refills (misses). This is event 0x02.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "l1i_tlb_refill",
                   PmuType::armv8_pmuv3,
                   "l1i_tlb_refill",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::NEOVERSE_V3,
               EventRefs{EventRef{
                   "l1i_tlb_refill",
                   PmuType::armv8_pmuv3,
                   "l1i_tlb_refill",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  // L2 unified TLB events
  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_L2D_TLB",
          "L2 data TLB access",
          "Counts the number of L2 unified TLB accesses. This is event 0x2F.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "l2d_tlb",
                   PmuType::armv8_pmuv3,
                   "l2d_tlb",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::NEOVERSE_V3,
               EventRefs{EventRef{
                   "l2d_tlb",
                   PmuType::armv8_pmuv3,
                   "l2d_tlb",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_L2D_TLB_REFILL",
          "L2 data TLB refill",
          "Counts the number of L2 unified TLB refills (misses). This is event 0x2D.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "l2d_tlb_refill",
                   PmuType::armv8_pmuv3,
                   "l2d_tlb_refill",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::NEOVERSE_V3,
               EventRefs{EventRef{
                   "l2d_tlb_refill",
                   PmuType::armv8_pmuv3,
                   "l2d_tlb_refill",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_BR_MIS_PRED",
          "Branch mispredicted",
          "Counts mispredicted or not predicted branch speculatively executed.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "br_mis_pred",
                   PmuType::armv8_pmuv3,
                   "br_mis_pred",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::NEOVERSE_V3,
               EventRefs{EventRef{
                   "br_mis_pred",
                   PmuType::armv8_pmuv3,
                   "br_mis_pred",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_BR_MIS_PRED_RETIRED",
          "Mispredicted branch retired",
          "Counts architecturally executed mispredicted branch instructions on Neoverse V3. This is event 0x22.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V3,
               EventRefs{EventRef{
                   "BR_MIS_PRED_RETIRED_V3",
                   PmuType::armv8_pmuv3,
                   "BR_MIS_PRED_RETIRED_V3",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_BR_RETIRED",
          "Branch retired",
          "Counts architecturally executed branch instructions. This is event 0x21.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "br_retired",
                   PmuType::armv8_pmuv3,
                   "br_retired",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::NEOVERSE_V3,
               EventRefs{EventRef{
                   "BR_RETIRED_V3",
                   PmuType::armv8_pmuv3,
                   "BR_RETIRED_V3",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_STALL_BACKEND_MEM",
          "Backend memory stalls",
          "Counts cycles where no operation is issued due to the backend "
          "stalling on memory operations. This is the AMUv1 STALL_BACKEND_MEM "
          "event (0x4005) that tracks memory-related backend stalls, useful "
          "for calculating LLC miss latency.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "stall_backend_mem",
                   PmuType::armv8_pmuv3,
                   "stall_backend_mem",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::NEOVERSE_V3,
               EventRefs{EventRef{
                   "stall_backend_mem",
                   PmuType::armv8_pmuv3,
                   "stall_backend_mem",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_STALL_FRONTEND",
          "Frontend stalled cycles",
          "Counts cycles where no operation is dispatched because the "
          "frontend could not deliver an instruction. ARMv8 architectural "
          "event STALL_FRONTEND (0x0023).",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "stall_frontend",
                   PmuType::armv8_pmuv3,
                   "stall_frontend",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::NEOVERSE_V3,
               EventRefs{EventRef{
                   "stall_frontend",
                   PmuType::armv8_pmuv3,
                   "stall_frontend",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_STALL_BACKEND",
          "Backend stalled cycles",
          "Counts cycles where no operation is dispatched because the "
          "backend is unable to accept operations. ARMv8 architectural "
          "event STALL_BACKEND (0x0024).",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "stall_backend",
                   PmuType::armv8_pmuv3,
                   "stall_backend",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::NEOVERSE_V3,
               EventRefs{EventRef{
                   "stall_backend",
                   PmuType::armv8_pmuv3,
                   "stall_backend",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  // ARM TopDown Level 1 slot-based events
  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_STALL_SLOT",
          "Stalled dispatch slots",
          "Counts dispatch slots that did not retire an operation on Neoverse V3. This is event 0x3F.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V3,
               EventRefs{EventRef{
                   "STALL_SLOT_V3",
                   PmuType::armv8_pmuv3,
                   "STALL_SLOT_V3",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_STALL_FRONTEND_FLUSH",
          "Frontend stalls caused by pipeline flushes",
          "Counts frontend stall cycles caused by pipeline flushes on Neoverse V3. This is event 0x8162.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V3,
               EventRefs{EventRef{
                   "STALL_FRONTEND_FLUSH_V3",
                   PmuType::armv8_pmuv3,
                   "STALL_FRONTEND_FLUSH_V3",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_OP_RETIRED",
          "Operations architecturally executed",
          "Counts micro-operations that are architecturally executed. "
          "ARMv8 PMU event OP_RETIRED (0x003A).",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "op_retired",
                   PmuType::armv8_pmuv3,
                   "op_retired",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::NEOVERSE_V3,
               EventRefs{EventRef{
                   "OP_RETIRED_V3",
                   PmuType::armv8_pmuv3,
                   "OP_RETIRED_V3",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_OP_SPEC",
          "Operations speculatively executed",
          "Counts micro-operations that are speculatively executed. "
          "ARMv8 PMU event OP_SPEC (0x003B).",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "op_spec",
                   PmuType::armv8_pmuv3,
                   "op_spec",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::NEOVERSE_V3,
               EventRefs{EventRef{
                   "OP_SPEC_V3",
                   PmuType::armv8_pmuv3,
                   "OP_SPEC_V3",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_STALL_SLOT_FRONTEND",
          "Slot stalled due to frontend",
          "Counts pipeline slots not used because the frontend could not "
          "deliver an operation. ARMv8 PMU event STALL_SLOT_FRONTEND (0x003E).",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "stall_slot_frontend",
                   PmuType::armv8_pmuv3,
                   "stall_slot_frontend",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::NEOVERSE_V3,
               EventRefs{EventRef{
                   "STALL_SLOT_FRONTEND_V3",
                   PmuType::armv8_pmuv3,
                   "STALL_SLOT_FRONTEND_V3",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_STALL_SLOT_BACKEND",
          "Slot stalled due to backend",
          "Counts pipeline slots not used because the backend could not "
          "accept an operation. ARMv8 PMU event STALL_SLOT_BACKEND (0x003D).",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "stall_slot_backend",
                   PmuType::armv8_pmuv3,
                   "stall_slot_backend",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::NEOVERSE_V3,
               EventRefs{EventRef{
                   "STALL_SLOT_BACKEND_V3",
                   PmuType::armv8_pmuv3,
                   "STALL_SLOT_BACKEND_V3",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  // TMA slot/stall events grouped with CPU_CYCLES so numerator and denominator
  // are co-scheduled and counted over the same window. Event order:
  // {cpu_cycles, <stall event>}.
  const auto cyclesPair = [](const std::string& cyclesEvent,
                             const std::string& stallEvent) {
    return EventRefs{
        EventRef{
            cyclesEvent,
            PmuType::armv8_pmuv3,
            cyclesEvent,
            EventExtraAttr{},
            {}},
        EventRef{
            stallEvent,
            PmuType::armv8_pmuv3,
            stallEvent,
            EventExtraAttr{},
            {}}};
  };
  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_TMA_FRONTEND_PAIR",
          "Frontend-stalled slots with CPU cycles",
          "STALL_SLOT_FRONTEND grouped with CPU_CYCLES.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               cyclesPair("cpu_cycles", "stall_slot_frontend")},
              {CpuArch::NEOVERSE_V3,
               cyclesPair("CPU_CYCLES_V3", "STALL_SLOT_FRONTEND_V3")}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));
  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_TMA_BACKEND_PAIR",
          "Backend-stalled slots with CPU cycles",
          "STALL_SLOT_BACKEND grouped with CPU_CYCLES.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               cyclesPair("cpu_cycles", "stall_slot_backend")},
              {CpuArch::NEOVERSE_V3,
               cyclesPair("CPU_CYCLES_V3", "STALL_SLOT_BACKEND_V3")}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));
  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_TMA_FRONTEND_FLUSH_PAIR",
          "Frontend flush stall cycles with CPU cycles",
          "STALL_FRONTEND_FLUSH grouped with CPU_CYCLES on Neoverse V3.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V3,
               cyclesPair("CPU_CYCLES_V3", "STALL_FRONTEND_FLUSH_V3")}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  // ARM software prefetch events (Neoverse V3 only)
  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_PRF_SPEC",
          "Software prefetch instructions speculatively executed",
          "Counts software prefetch instructions (PRFM) that are "
          "speculatively executed. ARMv8 PMU event PRF_SPEC (0x1020).",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V3,
               EventRefs{EventRef{
                   "prf_spec",
                   PmuType::armv8_pmuv3,
                   "prf_spec",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_L1D_CACHE_REFILL_PRFM",
          "L1D cache refills caused by software prefetch",
          "Counts L1D cache refills caused by software prefetch instructions. "
          "ARMv8 PMU event L1D_CACHE_REFILL_PRFM.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V3,
               EventRefs{EventRef{
                   "l1d_cache_refill_prfm",
                   PmuType::armv8_pmuv3,
                   "l1d_cache_refill_prfm",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));
}

void addIntelCoreMetrics(std::shared_ptr<Metrics>& metrics) {
  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_ICACHE_MISSES",
          "L2 code requests",
          "Counts the total number of L2 code requests.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "icache_misses",
                   PmuType::cpu,
                   "L2_RQSTS.ALL_CODE_RD",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::SRF,
               EventRefs{EventRef{
                   "icache_misses",
                   PmuType::cpu,
                   "ICACHE.MISSES",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  // Generic cache events defined in populateGenericEventsHardwareCache()
  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_ICACHE_MISSES_PERF",
          "Level 1 instruction cache load operation misses",
          "Level 1 instruction cache load operation misses",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "icache_misses_perf",
                   PmuType::generic_hw_cache,
                   "l1_icache_load_misses",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_DCACHE_MISSES",
          "Counts the number of cache lines replaced in L1 data cache.",
          "Counts L1D data line replacements including opportunistic replacements, and replacements that require stall-for-replace or block-for-replace.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "dcache_misses",
                   PmuType::cpu,
                   "L1D.REPLACEMENT",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_ITLB_MISSES",
          "Code miss in all TLB levels causes a page walk that completes. (All page sizes)",
          "Counts completed page walks (all page sizes) caused by a code fetch. This implies it missed in the ITLB (Instruction TLB) and further levels of TLB. The page walk can end with or without a fault.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "itlb_misses",
                   PmuType::cpu,
                   "ITLB_MISSES.WALK_COMPLETED",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_L2_MISSES",
          "L2 cache lines filling L2",
          "Counts the number of L2 cache lines filling the L2. Counting does not cover rejects.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "core_l2_misses",
                   PmuType::cpu,
                   "L2_LINES_IN.ALL",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_LLC_MISSES",
          "Core-originated cacheable requests that missed L3  (Except hardware prefetches to the L3)",
          "Counts core-originated cacheable requests that miss the L3 cache (Longest Latency cache). Requests include data and code reads, Reads-for-Ownership (RFOs), speculative accesses and hardware prefetches to the L1 and L2.  It does not include hardware prefetches to the L3, and may not count other types of requests to the L3.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "llc_misses",
                   PmuType::cpu,
                   "LONGEST_LAT_CACHE.MISS",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_BRANCH_MISSES",
          "All mispredicted branch instructions retired.",
          "Counts all the retired branch instructions that were mispredicted by the processor. A branch misprediction occurs when the processor incorrectly predicts the destination of the branch.  When the misprediction is discovered at execution, all the instructions executed in the wrong (speculative) path must be discarded, and the processor must start fetching from the correct path.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "branch_misses",
                   PmuType::cpu,
                   "BR_MISP_RETIRED.ALL_BRANCHES",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_BRANCH_INSTRUCTIONS",
          "All branch instructions retired.",
          "Counts all branch instructions retired.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "branch_instructions",
                   PmuType::cpu,
                   "BR_INST_RETIRED.ALL_BRANCHES",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_L2_PREFETCH_HITS",
          "SW prefetch requests that hit L2 cache.",
          "Counts Software prefetch requests that hit the L2 cache. Accounts for PREFETCHNTA and PREFETCHT0/1/2 instructions when FB is not full.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "prefetch_hits",
                   PmuType::cpu,
                   "L2_RQSTS.SWPF_HIT",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_L2_PREFETCH_MISSES",
          "SW prefetch requests that miss L2 cache.",
          "Counts Software prefetch requests that miss the L2 cache. Accounts for PREFETCHNTA and PREFETCHT0/1/2 instructions when FB is not full.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "prefetch_misses",
                   PmuType::cpu,
                   "L2_RQSTS.SWPF_MISS",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_DTLB_LOAD_MISSES",
          "Load miss in all TLB levels causes a page walk that completes. (All page sizes).",
          "Counts completed page walks  (all page sizes) caused by demand data loads. This implies it missed in the DTLB and further levels of TLB. The page walk can end with or without a fault.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "dtlb_load_misses",
                   PmuType::cpu,
                   "DTLB_LOAD_MISSES.WALK_COMPLETED",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_DTLB_STORE_MISSES",
          "Store misses in all TLB levels causes a page walk that completes. (All page sizes).",
          "Counts completed page walks  (all page sizes) caused by demand data stores. This implies it missed in the DTLB and further levels of TLB. The page walk can end with or without a fault.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "dtlb_load_misses",
                   PmuType::cpu,
                   "DTLB_STORE_MISSES.WALK_COMPLETED",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_FLOPS_DP_SCALAR",
          "Counts number of SSE/AVX computational scalar double precision floating-point instructions retired; some instructions will count twice as noted below.  Each count represents 1 computational operation. Applies to SSE* and AVX* scalar double precision floating-point instructions: ADD SUB MUL DIV MIN MAX SQRT FM(N)ADD/SUB.  FM(N)ADD/SUB instructions count twice as they perform 2 calculations per element.",
          "Number of SSE/AVX computational scalar double precision floating-point instructions retired; some instructions will count twice as noted below.  Each count represents 1 computational operation. Applies to SSE* and AVX* scalar double precision floating-point instructions: ADD SUB MUL DIV MIN MAX SQRT FM(N)ADD/SUB.  FM(N)ADD/SUB instructions count twice as they perform 2 calculations per element. The DAZ and FTZ flags in the MXCSR register need to be set when using these events.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "flops_dp_scalar",
                   PmuType::cpu,
                   "FP_ARITH_INST_RETIRED.SCALAR_DOUBLE",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::SRF,
               EventRefs{EventRef{
                   "flops_dp_scalar",
                   PmuType::cpu,
                   "FP_FLOPS_RETIRED.FP64",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_FLOPS_SP_SCALAR",
          "Counts number of SSE/AVX computational scalar single precision floating-point instructions retired; some instructions will count twice as noted below.  Each count represents 1 computational operation. Applies to SSE* and AVX* scalar single precision floating-point instructions: ADD SUB MUL DIV MIN MAX SQRT RSQRT RCP FM(N)ADD/SUB.  FM(N)ADD/SUB instructions count twice as they perform 2 calculations per element.",
          "Number of SSE/AVX computational scalar single precision floating-point instructions retired; some instructions will count twice as noted below.  Each count represents 1 computational operation. Applies to SSE* and AVX* scalar single precision floating-point instructions: ADD SUB MUL DIV MIN MAX SQRT RSQRT RCP FM(N)ADD/SUB.  FM(N)ADD/SUB instructions count twice as they perform 2 calculations per element. The DAZ and FTZ flags in the MXCSR register need to be set when using these events.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "flops_sp_scalar",
                   PmuType::cpu,
                   "FP_ARITH_INST_RETIRED.SCALAR_SINGLE",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::SRF,
               EventRefs{EventRef{
                   "flops_sp_scalar",
                   PmuType::cpu,
                   "FP_FLOPS_RETIRED.FP32",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_FLOPS_DP_SSE",
          "Counts number of SSE/AVX computational 128-bit packed double precision floating-point instructions retired; some instructions will count twice as noted below.  Each count represents 2 computation operations, one for each element.  Applies to SSE* and AVX* packed double precision floating-point instructions: ADD SUB HADD HSUB SUBADD MUL DIV MIN MAX SQRT DPP FM(N)ADD/SUB.  DPP and FM(N)ADD/SUB instructions count twice as they perform 2 calculations per element.",
          "Number of SSE/AVX computational 128-bit packed double precision floating-point instructions retired; some instructions will count twice as noted below.  Each count represents 2 computation operations, one for each element.  Applies to SSE* and AVX* packed double precision floating-point instructions: ADD SUB HADD HSUB SUBADD MUL DIV MIN MAX SQRT DPP FM(N)ADD/SUB.  DPP and FM(N)ADD/SUB instructions count twice as they perform 2 calculations per element. The DAZ and FTZ flags in the MXCSR register need to be set when using these events.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "flops_dp_sse",
                   PmuType::cpu,
                   "FP_ARITH_INST_RETIRED.128B_PACKED_DOUBLE",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_FLOPS_SP_SSE",
          "Number of SSE/AVX computational 128-bit packed single precision floating-point instructions retired; some instructions will count twice as noted below.  Each count represents 4 computation operations, one for each element.  Applies to SSE* and AVX* packed single precision floating-point instructions: ADD SUB MUL DIV MIN MAX RCP14 RSQRT14 SQRT DPP FM(N)ADD/SUB.  DPP and FM(N)ADD/SUB instructions count twice as they perform 2 calculations per element.",
          "Number of SSE/AVX computational 128-bit packed single precision floating-point instructions retired; some instructions will count twice as noted below.  Each count represents 4 computation operations, one for each element.  Applies to SSE* and AVX* packed single precision floating-point instructions: ADD SUB HADD HSUB SUBADD MUL DIV MIN MAX SQRT RSQRT RCP DPP FM(N)ADD/SUB.  DPP and FM(N)ADD/SUB instructions count twice as they perform 2 calculations per element. The DAZ and FTZ flags in the MXCSR register need to be set when using these events.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "flops_sp_sse",
                   PmuType::cpu,
                   "FP_ARITH_INST_RETIRED.128B_PACKED_SINGLE",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_FLOPS_DP_AVX",
          "Counts number of SSE/AVX computational 256-bit packed double precision floating-point instructions retired; some instructions will count twice as noted below.  Each count represents 4 computation operations, one for each element.  Applies to SSE* and AVX* packed double precision floating-point instructions: ADD SUB HADD HSUB SUBADD MUL DIV MIN MAX SQRT FM(N)ADD/SUB.  FM(N)ADD/SUB instructions count twice as they perform 2 calculations per element.",
          "Number of SSE/AVX computational 256-bit packed double precision floating-point instructions retired; some instructions will count twice as noted below.  Each count represents 4 computation operations, one for each element.  Applies to SSE* and AVX* packed double precision floating-point instructions: ADD SUB HADD HSUB SUBADD MUL DIV MIN MAX SQRT FM(N)ADD/SUB.  FM(N)ADD/SUB instructions count twice as they perform 2 calculations per element. The DAZ and FTZ flags in the MXCSR register need to be set when using these events.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "flops_dp_avx",
                   PmuType::cpu,
                   "FP_ARITH_INST_RETIRED.256B_PACKED_DOUBLE",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_FLOPS_SP_AVX",
          "Counts number of SSE/AVX computational 256-bit packed single precision floating-point instructions retired; some instructions will count twice as noted below.  Each count represents 8 computation operations, one for each element.  Applies to SSE* and AVX* packed single precision floating-point instructions: ADD SUB HADD HSUB SUBADD MUL DIV MIN MAX SQRT RSQRT RCP DPP FM(N)ADD/SUB.  DPP and FM(N)ADD/SUB instructions count twice as they perform 2 calculations per element.",
          "Number of SSE/AVX computational 256-bit packed single precision floating-point instructions retired; some instructions will count twice as noted below.  Each count represents 8 computation operations, one for each element.  Applies to SSE* and AVX* packed single precision floating-point instructions: ADD SUB HADD HSUB SUBADD MUL DIV MIN MAX SQRT RSQRT RCP DPP FM(N)ADD/SUB.  DPP and FM(N)ADD/SUB instructions count twice as they perform 2 calculations per element. The DAZ and FTZ flags in the MXCSR register need to be set when using these events.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "flops_sp_avx",
                   PmuType::cpu,
                   "FP_ARITH_INST_RETIRED.256B_PACKED_SINGLE",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_FLOPS_DP_AVX2",
          "Counts number of SSE/AVX computational 512-bit packed double precision floating-point instructions retired; some instructions will count twice as noted below.  Each count represents 8 computation operations, one for each element.  Applies to SSE* and AVX* packed double precision floating-point instructions: ADD SUB MUL DIV MIN MAX SQRT RSQRT14 RCP14 FM(N)ADD/SUB. FM(N)ADD/SUB instructions count twice as they perform 2 calculations per element.",
          "Number of SSE/AVX computational 512-bit packed double precision floating-point instructions retired; some instructions will count twice as noted below.  Each count represents 8 computation operations, one for each element.  Applies to SSE* and AVX* packed double precision floating-point instructions: ADD SUB MUL DIV MIN MAX SQRT RSQRT14 RCP14 FM(N)ADD/SUB. FM(N)ADD/SUB instructions count twice as they perform 2 calculations per element. The DAZ and FTZ flags in the MXCSR register need to be set when using these events.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "flops_dp_avx2",
                   PmuType::cpu,
                   "FP_ARITH_INST_RETIRED.512B_PACKED_DOUBLE",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_FLOPS_SP_AVX2",
          "Counts number of SSE/AVX computational 512-bit packed single precision floating-point instructions retired; some instructions will count twice as noted below.  Each count represents 16 computation operations, one for each element.  Applies to SSE* and AVX* packed single precision floating-point instructions: ADD SUB MUL DIV MIN MAX SQRT RSQRT14 RCP14 FM(N)ADD/SUB. FM(N)ADD/SUB instructions count twice as they perform 2 calculations per element.",
          "Number of SSE/AVX computational 512-bit packed single precision floating-point instructions retired; some instructions will count twice as noted below.  Each count represents 16 computation operations, one for each element.  Applies to SSE* and AVX* packed single precision floating-point instructions: ADD SUB MUL DIV MIN MAX SQRT RSQRT14 RCP14 FM(N)ADD/SUB. FM(N)ADD/SUB instructions count twice as they perform 2 calculations per element. The DAZ and FTZ flags in the MXCSR register need to be set when using these events.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "flops_sp_avx2",
                   PmuType::cpu,
                   "FP_ARITH_INST_RETIRED.512B_PACKED_SINGLE",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_STALLS_NO_EXECUTE",
          "Total execution stalls.",
          "Total execution stalls.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "cpu_stalls_cycles",
                   PmuType::cpu,
                   "CYCLE_ACTIVITY.STALLS_TOTAL",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_UOPS_UNDELIVERED",
          "Uops not delivered by IDQ when backend of the machine is not stalled.",
          "Counts the number of uops not delivered to by the Instruction Decode Queue (IDQ) to the back-end of the pipeline when there was no back-end stalls. This event counts for one SMT thread in a given cycle.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "uops_undelivered",
                   PmuType::cpu,
                   "IDQ_UOPS_NOT_DELIVERED.CORE",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_UOPS_RETIRED_SLOTS",
          "Number of micro-operations retirement slots used each cycle.",
          "Counts the retirement slots used each cycle. Modern Intel cores are superscalar, meaning they can retire multiple uops simultaneously in a single clock cycle.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "uops_retired",
                   PmuType::cpu,
                   "UOPS_RETIRED.SLOTS",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_UOPS_ISSUED",
          "Number of micro-operations issued.",
          "Counts the number of micro-operations (uops) that the Resource Allocation Table (RAT) issues to the Reservation Station (RS).",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "uops_issued",
                   PmuType::cpu,
                   "UOPS_ISSUED.ANY",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_RECOVERY_CYCLES",
          "Core recovery cycles.",
          "Counts core cycles when the Resource allocator was stalled due to recovery from an earlier branch misprediction or machine clear event.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "recovery_cycles",
                   PmuType::cpu,
                   "INT_MISC.RECOVERY_CYCLES",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  // CPU_CLK_UNHALTED.THREAD_P_ANY no longer available on ICL+
  // CPU_CLK_UNHALTED.THREAD's encoding does not work for some reason, see
  // https://pxl.cl/6406M
  // Use CPU_CLK_UNHALTED.THREAD_P, which works and is the most similar event
  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_UNHALTED_CYCLES",
          "Thread cycles when thread is not in halt state.",
          "This is an architectural event that counts the number of thread cycles while the thread is not in a halt state. The thread enters the halt state when it is running the HLT instruction. The core frequency may change from time to time due to power or thermal throttling. For this reason, this event may have a changing ratio with regards to wall clock time.",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "unhalted_cycles",
                   PmuType::cpu,
                   "CPU_CLK_UNHALTED.THREAD_P",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  // Intel TOPDOWN fixed counters (SPR/EMR/GNR only)
  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_TOPDOWN_SLOTS",
          "Total pipeline slots available",
          "Counts total pipeline slots available per cycle. "
          "Uses the TOPDOWN.SLOTS fixed counter on SPR/EMR.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::SPR,
               EventRefs{EventRef{
                   "topdown_slots",
                   PmuType::cpu,
                   "TOPDOWN.SLOTS",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::EMR,
               EventRefs{EventRef{
                   "topdown_slots",
                   PmuType::cpu,
                   "TOPDOWN.SLOTS",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::GNR,
               EventRefs{EventRef{
                   "topdown_slots",
                   PmuType::cpu,
                   "TOPDOWN.SLOTS",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_TOPDOWN_BACKEND_BOUND_SLOTS",
          "Pipeline slots stalled due to backend",
          "Counts pipeline slots wasted because the backend could not "
          "accept micro-ops.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::SPR,
               EventRefs{EventRef{
                   "topdown_backend_bound_slots",
                   PmuType::cpu,
                   "TOPDOWN.BACKEND_BOUND_SLOTS",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::EMR,
               EventRefs{EventRef{
                   "topdown_backend_bound_slots",
                   PmuType::cpu,
                   "TOPDOWN.BACKEND_BOUND_SLOTS",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::GNR,
               EventRefs{EventRef{
                   "topdown_backend_bound_slots",
                   PmuType::cpu,
                   "TOPDOWN.BACKEND_BOUND_SLOTS",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::SRF,
               EventRefs{EventRef{
                   "topdown_be_bound_all_p",
                   PmuType::cpu,
                   "TOPDOWN_BE_BOUND.ALL_P",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_TOPDOWN_BAD_SPEC_SLOTS",
          "Pipeline slots wasted due to bad speculation",
          "Counts pipeline slots wasted due to incorrect speculation "
          "(branch mispredictions, machine clears).",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::SPR,
               EventRefs{EventRef{
                   "topdown_bad_spec_slots",
                   PmuType::cpu,
                   "TOPDOWN.BAD_SPEC_SLOTS",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::EMR,
               EventRefs{EventRef{
                   "topdown_bad_spec_slots",
                   PmuType::cpu,
                   "TOPDOWN.BAD_SPEC_SLOTS",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::GNR,
               EventRefs{EventRef{
                   "topdown_bad_spec_slots",
                   PmuType::cpu,
                   "TOPDOWN.BAD_SPEC_SLOTS",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::SRF,
               EventRefs{EventRef{
                   "topdown_bad_speculation_all_p",
                   PmuType::cpu,
                   "TOPDOWN_BAD_SPECULATION.ALL_P",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  // Intel TOPDOWN frontend bound (SRF only)
  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_TOPDOWN_FE_BOUND_SLOTS",
          "Pipeline slots stalled due to frontend",
          "Counts retirement slots not consumed due to front end stalls.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::SRF,
               EventRefs{EventRef{
                   "topdown_fe_bound_all_p",
                   PmuType::cpu,
                   "TOPDOWN_FE_BOUND.ALL_P",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  // Intel TOPDOWN retiring (SRF only)
  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_TOPDOWN_RETIRING_SLOTS",
          "Consumed retirement slots",
          "Counts the number of consumed retirement slots.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::SRF,
               EventRefs{EventRef{
                   "topdown_retiring_all_p",
                   PmuType::cpu,
                   "TOPDOWN_RETIRING.ALL_P",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  // Intel software prefetch counter (SPR/EMR/GNR)
  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_CORE_SW_PREFETCH_ACCESS_ANY",
          "Software prefetch instructions executed",
          "Counts PREFETCHNTA, PREFETCHW, PREFETCHT0, PREFETCHT1 or "
          "PREFETCHT2 instructions executed. Event SW_PREFETCH_ACCESS.ANY.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::SPR,
               EventRefs{EventRef{
                   "sw_prefetch_access_any",
                   PmuType::cpu,
                   "SW_PREFETCH_ACCESS.ANY",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::EMR,
               EventRefs{EventRef{
                   "sw_prefetch_access_any",
                   PmuType::cpu,
                   "SW_PREFETCH_ACCESS.ANY",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::GNR,
               EventRefs{EventRef{
                   "sw_prefetch_access_any",
                   PmuType::cpu,
                   "SW_PREFETCH_ACCESS.ANY",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));
}

void addUncoreMetrics([[maybe_unused]] std::shared_ptr<Metrics>& metrics) {
#ifdef __aarch64__
  addArmUncoreMetrics(metrics);
#endif
  // TODO: Add x86_64 path in future
}

void addAmdUncoreMetrics(std::shared_ptr<Metrics>& metrics) {
  // NOTE: the ORDER of event ids below defines the event index within the
  // event group (hbt preserves EventRefs order as the read-values index).
  auto addUncoreGroup = [&](const char* id,
                            const char* desc,
                            PmuType pmu_type,
                            std::initializer_list<const char*> event_ids) {
    EventRefs refs;
    for (const auto* eid : event_ids) {
      refs.push_back(EventRef{eid, pmu_type, eid, EventExtraAttr{}, {}});
    }
    std::map<TOptCpuArch, EventRefs> event_refs_by_arch;
    event_refs_by_arch[CpuArch::VENICE] = refs;
    event_refs_by_arch[CpuArch::TURIN] = refs;
    metrics->add(
        std::make_shared<MetricDesc>(
            id,
            desc,
            desc,
            std::move(event_refs_by_arch),
            100'000'000,
            System::Permissions{},
            std::vector<std::string>{}));
  };

  // L3 cache accesses (idx 0) + misses (idx 1).
  addUncoreGroup(
      "L3Cache",
      "L3 cache accesses (idx 0) and misses (idx 1)",
      PmuType::amd_l3,
      {"l3_cache_access", "l3_cache_misses"});

  // L3 sampled DRAM latency: near-lat(0)/near-req(1)/far-lat(2)/far-req(3).
  addUncoreGroup(
      "L3DramLat",
      "L3 sampled DRAM latency near-lat(0)/near-req(1)/far-lat(2)/far-req(3)",
      PmuType::amd_l3,
      {"zen4::l3_xi_sampled_dram_latency.near",
       "zen4::l3_xi_sampled_dram_latency_requests.near",
       "zen4::l3_xi_sampled_dram_latency.far",
       "zen4::l3_xi_sampled_dram_latency_requests.far"});

  // L3 sampled CXL extension-memory latency:
  // near-lat(0)/near-req(1)/far-lat(2)/far-req(3).
  addUncoreGroup(
      "L3ExtMemLat",
      "L3 sampled CXL extension-memory latency near-lat(0)/near-req(1)/far-lat(2)/far-req(3)",
      PmuType::amd_l3,
      {"zen4::l3_xi_sampled_ext_mem_latency.near",
       "zen4::l3_xi_sampled_ext_mem_latency_requests.near",
       "zen4::l3_xi_sampled_ext_mem_latency.far",
       "zen4::l3_xi_sampled_ext_mem_latency_requests.far"});

  // L3 sampled CCX latency: near-lat(0)/near-req(1)/far-lat(2)/far-req(3).
  addUncoreGroup(
      "L3CcxLat",
      "L3 sampled CCX latency near-lat(0)/near-req(1)/far-lat(2)/far-req(3)",
      PmuType::amd_l3,
      {"zen4::l3_xi_sampled_ccx_latency.near",
       "zen4::l3_xi_sampled_ccx_latency_requests.near",
       "zen4::l3_xi_sampled_ccx_latency.far",
       "zen4::l3_xi_sampled_ccx_latency_requests.far"});

  // UMC bandwidth cycles: read_write_cyc(0)/write_cyc(1)/cyc(2).
  addUncoreGroup(
      "UmcZen5",
      "UMC bus cycles read_write_cyc(0)/write_cyc(1)/cyc(2)",
      PmuType::amd_umc,
      {"zen5::umc_read_write_cyc", "zen5::umc_write_cyc", "zen5::umc_cyc"});

  // CXL bandwidth via the 16 CCM instances (Venice/Zen6-only, Data Fabric PMU).
  // Each CCM instance is registered as its own single-event metric so the
  // kernel can time-multiplex them across the limited number of DF hardware
  // counters
  auto addVeniceCcmCxlGroup = [&](const std::string& id,
                                  const std::string& event_id) {
    EventRefs refs;
    refs.push_back(
        EventRef{event_id, PmuType::amd_df, event_id, EventExtraAttr{}, {}});
    std::map<TOptCpuArch, EventRefs> event_refs_by_arch;
    event_refs_by_arch[CpuArch::VENICE] = refs;
    metrics->add(
        std::make_shared<MetricDesc>(
            id,
            id,
            id,
            std::move(event_refs_by_arch),
            100'000'000,
            System::Permissions{},
            std::vector<std::string>{}));
  };
  for (int i = 0; i < 16; ++i) {
    addVeniceCcmCxlGroup(
        "CxlReadBw" + std::to_string(i),
        "zen6::ccm_cxl_read_beats.ccm" + std::to_string(i));
    addVeniceCcmCxlGroup(
        "CxlWriteBw" + std::to_string(i),
        "zen6::ccm_cxl_write_beats.ccm" + std::to_string(i));
  }

  // Data Fabric CS data requests on one CS port (Venice/Zen6-only):
  // rd_local(0)/rd_remote(1)/wr_local(2)/wr_remote(3).
  for (uint32_t port = 0; port < amd_msr::kNumZen6CsPorts; ++port) {
    const std::string cs = ".cs" + std::to_string(port);
    EventRefs refs;
    for (const char* type :
         {"rd_local", "rd_remote", "wr_local", "wr_remote"}) {
      const std::string eventId = std::string("zen6::cs_data_bw.") + type + cs;
      refs.push_back(
          EventRef{eventId, PmuType::amd_df, eventId, EventExtraAttr{}, {}});
    }
    std::map<TOptCpuArch, EventRefs> event_refs_by_arch;
    event_refs_by_arch[CpuArch::VENICE] = std::move(refs);
    const std::string id = "DfCsBw" + std::to_string(port);
    const std::string desc = "Data Fabric CS port " + std::to_string(port) +
        " data requests rd_local(0)/rd_remote(1)/wr_local(2)/wr_remote(3)";
    metrics->add(
        std::make_shared<MetricDesc>(
            id,
            desc,
            desc,
            std::move(event_refs_by_arch),
            100'000'000,
            System::Permissions{},
            std::vector<std::string>{}));
  }
}

void addArmUncoreMetrics(
    std::shared_ptr<Metrics>& metrics,
    uint32_t cpuSockets) {
  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_SCF_CYCLES",
          "Cycles on SCF uncore",
          "Cycles on SCF uncore",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "scf_cycles",
                   PmuType::nvidia_scf_pmu,
                   "cycles",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_SCF_CPU_WRITE_BYTES",
          "Write memory bandwidth in MBps from SCF to local CPU memory.",
          "Write memory bandwidth in MBps from SCF to local CPU memory.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "scf_cpu_write_bytes",
                   PmuType::nvidia_scf_pmu,
                   "cmem_wr_total_bytes",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_SCF_CPU_READ_BEATS",
          "Read memory beats (32 byte chunks) from SCF to local CPU memory.",
          "Read memory beats (32 byte chunks) from SCF to local CPU memory.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "scf_cpu_read_chunks",
                   PmuType::nvidia_scf_pmu,
                   "cmem_rd_data",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_SCF_CPU_REMOTE_READ_BEATS",
          "Read memory beats (32 byte chunks) from SCF to remote CPU memory.",
          "Read memory beats (32 byte chunks) from SCF to remote CPU memory.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "scf_cpu_remote_read_chunks",
                   PmuType::nvidia_scf_pmu,
                   "remote_socket_rd_data",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_SCF_CPU_REMOTE_WRITE_BYTES",
          "Counts the total number of bytes transferred to remote sockets' memory.",
          "Counts the total number of bytes transferred, to Remote sockets' memory by Write-backs, Write-unique, non-coherent Writes, and all atomics. For the non-coherent Writes, number of bytes is based on size field.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "scf_cpu_remote_write_bytes",
                   PmuType::nvidia_scf_pmu,
                   "remote_socket_wr_total_bytes",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_SCF_CPU_WB_ACCESS",
          "Write-back requests from SCF to local CPU memory.",
          "Write-back requests from SCF to local CPU memory.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "scf_cpu_mem_wb_access",
                   PmuType::nvidia_scf_pmu,
                   "cmem_wb_access",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_SCF_CPU_WR_ACCESS",
          "Write-unique and non-coherent write requests from SCF to local CPU memory.",
          "Write-unique and non-coherent write requests from SCF to local CPU memory.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "scf_cpu_mem_wr_access",
                   PmuType::nvidia_scf_pmu,
                   "cmem_wr_access",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_SCF_CPU_RD_ACCESS",
          "Read requests from SCF to local CPU memory.",
          "Read and non-coherent write requests from SCF to local CPU memory.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "scf_cpu_mem_rd_access",
                   PmuType::nvidia_scf_pmu,
                   "cmem_rd_access",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_SCF_CPU_RD_OUTSTANDING",
          "Outstanding read requests from SCF to local CPU memory.",
          "Outstanding read requests from SCF to local CPU memory.",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "scf_cpu_mem_rd_outstanding",
                   PmuType::nvidia_scf_pmu,
                   "cmem_rd_outstanding",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  const auto addNeoverseV3Uncore = [&metrics](
                                       const MetricId& id,
                                       const std::string& desc,
                                       PmuType pmu,
                                       const EventId& event) {
    metrics->add(
        std::make_shared<MetricDesc>(
            id,
            desc,
            desc,
            std::map<TOptCpuArch, EventRefs>{
                {CpuArch::NEOVERSE_V3,
                 EventRefs{EventRef{event, pmu, event, EventExtraAttr{}, {}}}}},
            100'000'000,
            System::Permissions{},
            std::vector<std::string>{}));
  };
  addNeoverseV3Uncore(
      "HW_DMC_MEM_BEATS",
      "Total DRAM data beats from the Phoenix DMC",
      PmuType::arm_cspmu_mc,
      "total_data_beats");
  addNeoverseV3Uncore(
      "HW_CMN_MC_REQ_LOCAL",
      "Estimated local memory-controller request count",
      PmuType::arm_cmn,
      "hns_mc_reqs_local_sn");
  addNeoverseV3Uncore(
      "HW_CMN_MC_REQ_REMOTE",
      "Estimated cross-die memory-controller request count",
      PmuType::arm_cmn,
      "hns_mc_reqs_remote_sn");

  // Vera-Rubin uncore metrics. On Vera the uncore PMU sysfs names
  // differ from Grace-Hopper (nvidia_ucf_pmu vs nvidia_scf_pmu, a single
  // nvidia_nvlink_c2c_pmu vs c2c0/c2c1, per-root-complex pcie), so these are
  // distinct metric ids. They bind on Vera (which maps to NEOVERSE_V2) and are
  // gracefully skipped on Grace-Hopper, which lacks these PMUs or, for PCIe,
  // these event names (the uncore reader setup catches the missing-event-def
  // and continues).
  const auto addVeraUncore = [&metrics](
                                 const MetricId& id,
                                 const std::string& desc,
                                 PmuType pmu,
                                 const EventId& event) {
    metrics->add(
        std::make_shared<MetricDesc>(
            id,
            desc,
            desc,
            std::map<TOptCpuArch, EventRefs>{
                {CpuArch::NEOVERSE_V2,
                 EventRefs{EventRef{event, pmu, event, EventExtraAttr{}, {}}}}},
            100'000'000,
            System::Permissions{},
            std::vector<std::string>{}));
  };
  // UCF (SCF + system-level-cache fabric) — memory bandwidth and SLC behavior.
  addVeraUncore(
      "HW_UCF_CYCLES",
      "Cycles on UCF (SCF/SLC) uncore (Vera-Rubin)",
      PmuType::nvidia_ucf_pmu,
      "cycles");
  addVeraUncore(
      "HW_UCF_MEM_BYTES_RD",
      "Bytes read from local CPU memory (LPDDR) via UCF",
      PmuType::nvidia_ucf_pmu,
      "mem_bytes_rd");
  addVeraUncore(
      "HW_UCF_MEM_BYTES_WR",
      "Bytes written to local CPU memory (LPDDR) via UCF",
      PmuType::nvidia_ucf_pmu,
      "mem_bytes_wr");
  addVeraUncore(
      "HW_UCF_MEM_ACCESS_RD",
      "Read accesses to local CPU memory via UCF",
      PmuType::nvidia_ucf_pmu,
      "mem_access_rd");
  addVeraUncore(
      "HW_UCF_MEM_ACCESS_WR",
      "Write accesses to local CPU memory via UCF",
      PmuType::nvidia_ucf_pmu,
      "mem_access_wr");
  addVeraUncore(
      "HW_UCF_SLC_HIT_RD",
      "System-level cache read hits",
      PmuType::nvidia_ucf_pmu,
      "slc_hit_rd");
  addVeraUncore(
      "HW_UCF_SLC_REFILL_RD",
      "System-level cache read refills (misses)",
      PmuType::nvidia_ucf_pmu,
      "slc_refill_rd");
  addVeraUncore(
      "HW_UCF_LOCAL_SNOOP",
      "Local snoop requests via UCF",
      PmuType::nvidia_ucf_pmu,
      "local_snoop");
  addVeraUncore(
      "HW_UCF_EXT_SNP_ACCESS",
      "External (cross-socket) snoop accesses via UCF",
      PmuType::nvidia_ucf_pmu,
      "ext_snp_access");
  // NVLink-C2C (CPU<->GPU) — Vera-Rubin single PMU with per-socket instances.
  addVeraUncore(
      "HW_VC2C_CYCLES",
      "Cycles on NVLink-C2C uncore (Vera-Rubin)",
      PmuType::nvidia_nvlink_c2c_pmu,
      "cycles");
  addVeraUncore(
      "HW_VC2C_IN_RD_REQ",
      "NVLink-C2C inbound read requests",
      PmuType::nvidia_nvlink_c2c_pmu,
      "in_rd_req");
  addVeraUncore(
      "HW_VC2C_OUT_RD_REQ",
      "NVLink-C2C outbound read requests",
      PmuType::nvidia_nvlink_c2c_pmu,
      "out_rd_req");
  addVeraUncore(
      "HW_VC2C_IN_WR_REQ",
      "NVLink-C2C inbound write requests",
      PmuType::nvidia_nvlink_c2c_pmu,
      "in_wr_req");
  addVeraUncore(
      "HW_VC2C_OUT_WR_REQ",
      "NVLink-C2C outbound write requests",
      PmuType::nvidia_nvlink_c2c_pmu,
      "out_wr_req");
  addVeraUncore(
      "HW_VC2C_IN_RD_CUM_OUTS",
      "NVLink-C2C inbound read cumulative outstanding (latency numerator)",
      PmuType::nvidia_nvlink_c2c_pmu,
      "in_rd_cum_outs");
  // CMEM latency — CPU memory (LPDDR) read latency (cum_outs / req / freq).
  addVeraUncore(
      "HW_CMEM_CYCLES",
      "Cycles on CMEM latency PMU (Vera-Rubin)",
      PmuType::nvidia_cmem_latency_pmu,
      "cycles");
  addVeraUncore(
      "HW_CMEM_RD_REQ",
      "CPU memory (LPDDR) read requests",
      PmuType::nvidia_cmem_latency_pmu,
      "rd_req");
  addVeraUncore(
      "HW_CMEM_RD_CUM_OUTS",
      "CPU memory read cumulative outstanding (latency numerator)",
      PmuType::nvidia_cmem_latency_pmu,
      "rd_cum_outs");
  // PCIe root-complex and target bandwidth (aggregated across all root
  // complexes under the Host scope).
  addVeraUncore(
      "HW_PCIE_RD_BYTES",
      "PCIe root-complex read bytes (all root complexes)",
      PmuType::nvidia_pcie_pmu,
      "rd_bytes");
  addVeraUncore(
      "HW_PCIE_WR_BYTES",
      "PCIe root-complex write bytes (all root complexes)",
      PmuType::nvidia_pcie_pmu,
      "wr_bytes");
  addVeraUncore(
      "HW_PCIE_TGT_RD_BYTES",
      "PCIe target read bytes (all root complexes)",
      PmuType::nvidia_pcie_tgt_pmu,
      "rd_bytes");
  addVeraUncore(
      "HW_PCIE_TGT_WR_BYTES",
      "PCIe target write bytes (all root complexes)",
      PmuType::nvidia_pcie_tgt_pmu,
      "wr_bytes");
  // NVLink C-link / D-link (NVSwitch-side) traffic.
  addVeraUncore(
      "HW_NVCLINK_IN_RD_REQ",
      "NVLink C-link inbound read requests",
      PmuType::nvidia_nvclink_pmu,
      "in_rd_req");
  addVeraUncore(
      "HW_NVDLINK_IN_RD_REQ",
      "NVLink D-link inbound read requests",
      PmuType::nvidia_nvdlink_pmu,
      "in_rd_req");

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_C2C0_CYCLES",
          "Cycles on C2C0 uncore",
          "Cycles on C2C0 uncore",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "c2c0_cycles",
                   PmuType::nvidia_nvlink_c2c0_pmu,
                   "cycles",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_C2C0_WRITE_BYTES_LOC",
          "NVLink C2C0 write bandwidth local",
          "NVLink C2C0 write bandwidth local",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "c2c0_wr_bytes_loc",
                   PmuType::nvidia_nvlink_c2c0_pmu,
                   "wr_bytes_loc",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_C2C0_WRITE_BYTES_REM",
          "NVLink C2C0 write bandwidth remote",
          "NVLink C2C0 write bandwidth remote",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "c2c0_wr_bytes_rem",
                   PmuType::nvidia_nvlink_c2c0_pmu,
                   "wr_bytes_rem",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_C2C0_READ_BYTES_LOC",
          "NVLink C2C0 read bandwidth local",
          "NVLink C2C0 read bandwidth local",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "c2c0_rd_bytes_loc",
                   PmuType::nvidia_nvlink_c2c0_pmu,
                   "rd_bytes_loc",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_C2C0_READ_BYTES_REM",
          "NVLink C2C0 read bandwidth remote",
          "NVLink C2C0 read bandwidth remote",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "c2c0_rd_bytes_rem",
                   PmuType::nvidia_nvlink_c2c0_pmu,
                   "rd_bytes_rem",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_C2C1_CYCLES",
          "Cycles on C2C1 uncore",
          "Cycles on C2C1 uncore",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "c2c1_cycles",
                   PmuType::nvidia_nvlink_c2c1_pmu,
                   "cycles",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_C2C1_WRITE_BYTES_LOC",
          "NVLink C2C1 write bandwidth local",
          "NVLink C2C1 write bandwidth local",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "c2c1_wr_bytes_loc",
                   PmuType::nvidia_nvlink_c2c1_pmu,
                   "wr_bytes_loc",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_C2C1_WRITE_BYTES_REM",
          "NVLink C2C1 write bandwidth remote",
          "NVLink C2C1 write bandwidth remote",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "c2c1_wr_bytes_rem",
                   PmuType::nvidia_nvlink_c2c1_pmu,
                   "wr_bytes_rem",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_C2C1_READ_BYTES_LOC",
          "NVLink C2C1 read bandwidth local",
          "NVLink C2C1 read bandwidth local",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "c2c1_rd_bytes_loc",
                   PmuType::nvidia_nvlink_c2c1_pmu,
                   "rd_bytes_loc",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_C2C1_READ_BYTES_REM",
          "NVLink C2C1 read bandwidth remote",
          "NVLink C2C1 read bandwidth remote",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::NEOVERSE_V2,
               EventRefs{EventRef{
                   "c2c1_rd_bytes_rem",
                   PmuType::nvidia_nvlink_c2c1_pmu,
                   "rd_bytes_rem",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  // Grace PCIe: bytes that PCIe devices (NICs, SSDs) read from and write to
  // local and remote memory, GPU memory included. Vera's PCIe PMU names its
  // events differently (HW_PCIE_RD_BYTES above). root_port is left unset:
  // kernels 6.14 and newer then count all root ports, older kernels none.
  struct GracePcieMetric {
    const char* id;
    const char* event;
    const char* desc;
  };
  for (const auto& m :
       {GracePcieMetric{
            "HW_PCIE_RD_BYTES_LOC", "rd_bytes_loc", "PCIe read bytes local"},
        GracePcieMetric{
            "HW_PCIE_RD_BYTES_REM", "rd_bytes_rem", "PCIe read bytes remote"},
        GracePcieMetric{
            "HW_PCIE_WR_BYTES_LOC", "wr_bytes_loc", "PCIe write bytes local"},
        GracePcieMetric{
            "HW_PCIE_WR_BYTES_REM",
            "wr_bytes_rem",
            "PCIe write bytes remote"}}) {
    metrics->add(
        std::make_shared<MetricDesc>(
            m.id,
            m.desc,
            m.desc,
            std::map<TOptCpuArch, EventRefs>{
                {CpuArch::NEOVERSE_V2,
                 EventRefs{EventRef{
                     std::string("pcie_") + m.event,
                     PmuType::nvidia_pcie_pmu,
                     m.event,
                     EventExtraAttr{},
                     {}}}}},
            100'000'000,
            System::Permissions{},
            std::vector<std::string>{}));
  }

  // Socket-specific metrics for remote socket read latency measurement
  // Only add these metrics when there are multiple sockets (socket count > 1)
  if (cpuSockets > 1) {
    for (uint32_t socketId = 0; socketId < cpuSockets; socketId++) {
      // Define metric templates for socket-specific metrics
      struct SocketMetricTemplate {
        std::string nameSuffix;
        std::string descTemplate;
        std::string longDescTemplate;
        std::string eventNameTemplate;
      };

      std::vector<SocketMetricTemplate> socketMetricTemplates = {
          {"_RD_OUTSTANDING",
           "Outstanding read requests to Socket {} memory from remote sockets",
           "Outstanding read requests directed to Socket {} memory controller from remote sockets. Used for measuring remote socket read latency.",
           "socket_{}_rd_outstanding"},
          {"_RD_DATA",
           "Counts the total number of SCF Read data beats transferred from CNVLINK Socket {} memory or NVLINK-C2C socket {} memory to Local CPU. Each data beat transfers up to 32 bytes.",
           "Counts the total number of SCF Read data beats transferred from CNVLINK Socket {} memory or NVLINK-C2C socket {} memory to Local CPU. Each data beat transfers up to 32 bytes.",
           "socket_{}_rd_data"},
          {"_WB_DATA",
           "Counts the total number of SCF Write-back data beats transferred from Local CPU to CNVLINK socket {} memory or NVLINK-C2C socket {} memory (excluding Write-unique/non-coherent Writes). Each wb_data beat transfers 32 bytes of data.",
           "Counts the total number of SCF Write-back data beats transferred from Local CPU to CNVLINK socket {} memory or NVLINK-C2C socket {} memory (excluding Write-unique/non-coherent Writes). Each wb_data beat transfers 32 bytes of data.",
           "socket_{}_wb_data"},
          {"_WR_DATA",
           "Counts the total number of bytes transferred, based on size field, for SCF Write-unique and non-coherent Writes from Local CPU to CNVLINK socket {} memory or NVLINK-C2C socket {} memory.",
           "Counts the total number of bytes transferred, based on size field, for SCF Write-unique and non-coherent Writes from Local CPU to CNVLINK socket {} memory or NVLINK-C2C socket {} memory.",
           "socket_{}_wr_data"},
          {"_RD_ACCESS",
           "Counts the number of SCF Read accesses from Local CPU to CNVLINK socket {} memory or NVLINK-C2C socket {} memory. Increments by total new Read accesses each cycle.",
           "Counts the number of SCF Read accesses from Local CPU to CNVLINK socket {} memory or NVLINK-C2C socket {} memory. Increments by total new Read accesses each cycle.",
           "socket_{}_rd_access"},
          {"_WB_ACCESS",
           "Count all Write-back (clean and dirty) accesses from Local CPU to CNVLINK socket {} memory or NVLINK-C2C socket {} memory.",
           "Count all Write-back (clean and dirty) accesses from Local CPU to CNVLINK socket {} memory or NVLINK-C2C socket {} memory.",
           "socket_{}_wb_access"},
          {"_WR_ACCESS",
           "Count the Write-unique and non-coherent Write accesses from Local CPU to CNVLINK socket {} memory or NVLINK-C2C socket {} memory.",
           "Count the Write-unique and non-coherent Write accesses from Local CPU to CNVLINK socket {} memory or NVLINK-C2C socket {} memory.",
           "socket_{}_wr_access"}};

      // Register metrics using templates
      for (size_t i = 0; i < socketMetricTemplates.size(); ++i) {
        const auto& tmpl = socketMetricTemplates[i];
        std::string metricName =
            "HW_SOCKET_" + std::to_string(socketId) + tmpl.nameSuffix;

        // Format description strings by replacing {} with socketId
        auto replaceSocketId = [socketId](std::string str) {
          size_t pos = 0;
          while ((pos = str.find("{}")) != std::string::npos) {
            str.replace(pos, 2, std::to_string(socketId));
          }
          return str;
        };
        // Replace {} placeholders with socketId
        std::string desc = replaceSocketId(tmpl.descTemplate);
        std::string longDesc = replaceSocketId(tmpl.longDescTemplate);
        std::string eventName = replaceSocketId(tmpl.eventNameTemplate);

        metrics->add(
            std::make_shared<MetricDesc>(
                metricName,
                desc,
                longDesc,
                std::map<TOptCpuArch, EventRefs>{
                    {CpuArch::NEOVERSE_V2,
                     EventRefs{EventRef{
                         eventName,
                         PmuType::nvidia_scf_pmu,
                         eventName,
                         EventExtraAttr{},
                         {}}}}},
                100'000'000,
                System::Permissions{},
                std::vector<std::string>{}));
      }

      const auto socket = std::to_string(socketId);
      const auto outstanding = "socket_" + socket + "_rd_outstanding";
      const auto accesses = "socket_" + socket + "_rd_access";
      metrics->add(
          std::make_shared<MetricDesc>(
              "HW_SOCKET_" + socket + "_RD_LATENCY",
              "Co-scheduled remote-socket read latency counters",
              "SCF cycles, outstanding reads, and read accesses to socket " +
                  socket + " in one perf event group on each source PMU.",
              std::map<TOptCpuArch, EventRefs>{
                  {CpuArch::NEOVERSE_V2,
                   EventRefs{
                       EventRef{
                           "scf_cycles",
                           PmuType::nvidia_scf_pmu,
                           "cycles",
                           EventExtraAttr{},
                           {}},
                       EventRef{
                           outstanding,
                           PmuType::nvidia_scf_pmu,
                           outstanding,
                           EventExtraAttr{},
                           {}},
                       EventRef{
                           accesses,
                           PmuType::nvidia_scf_pmu,
                           accesses,
                           EventExtraAttr{},
                           {}}}}},
              100'000'000,
              System::Permissions{},
              std::vector<std::string>{}));
    }
  }
}

// Uncore events for modern Intel architectures using PerfCounterManagerHbt
// includes ICX, SPR, SRF, EMR
// For now, enclose each event in a single metric since
// hbt will enable all events within a metric simultaneously
// and there may not be enough PMUs.
void addIntelUncoreMetrics(std::shared_ptr<Metrics>& metrics) {
  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_UNCORE_MEM_BW_READ",
          "DDR memory read bandwidth (MB/sec)",
          "DDR memory read bandwidth (MB/sec)",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::ICX,
               EventRefs{EventRef{
                   "uncore_cas_count_read",
                   PmuType::uncore_imc,
                   "UNC_M_CAS_COUNT.RD",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::SPR,
               EventRefs{EventRef{
                   "uncore_cas_count_read",
                   PmuType::uncore_imc,
                   "UNC_M_CAS_COUNT.RD",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::EMR,
               EventRefs{EventRef{
                   "uncore_cas_count_read",
                   PmuType::uncore_imc,
                   "UNC_M_CAS_COUNT.RD",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::SRF,
               EventRefs{
                   EventRef{
                       "uncore_cas_count_sch_0_read",
                       PmuType::uncore_imc,
                       "UNC_M_CAS_COUNT_SCH0.RD",
                       EventExtraAttr{},
                       {},
                   },
                   EventRef{
                       "uncore_cas_count_sch_1_read",
                       PmuType::uncore_imc,
                       "UNC_M_CAS_COUNT_SCH1.RD",
                       EventExtraAttr{},
                       {},
                   }}},
              {CpuArch::GNR,
               EventRefs{
                   EventRef{
                       "uncore_cas_count_sch_0_read",
                       PmuType::uncore_imc,
                       "UNC_M_CAS_COUNT_SCH0.RD",
                       EventExtraAttr{},
                       {},
                   },
                   EventRef{
                       "uncore_cas_count_sch_1_read",
                       PmuType::uncore_imc,
                       "UNC_M_CAS_COUNT_SCH1.RD",
                       EventExtraAttr{},
                       {},
                   }}},
          },
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_UNCORE_MEM_BW_WRITE",
          "DDR memory write bandwidth (MB/sec)",
          "DDR memory write bandwidth (MB/sec)",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::ICX,
               EventRefs{EventRef{
                   "uncore_cas_count_write",
                   PmuType::uncore_imc,
                   "UNC_M_CAS_COUNT.WR",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::SPR,
               EventRefs{EventRef{
                   "uncore_cas_count_write",
                   PmuType::uncore_imc,
                   "UNC_M_CAS_COUNT.WR",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::EMR,
               EventRefs{EventRef{
                   "uncore_cas_count_write",
                   PmuType::uncore_imc,
                   "UNC_M_CAS_COUNT.WR",
                   EventExtraAttr{},
                   {}}}},
              {CpuArch::SRF,
               EventRefs{
                   EventRef{
                       "uncore_cas_count_sch_0_write",
                       PmuType::uncore_imc,
                       "UNC_M_CAS_COUNT_SCH0.WR",
                       EventExtraAttr{},
                       {},
                   },
                   EventRef{
                       "uncore_cas_count_sch_1_write",
                       PmuType::uncore_imc,
                       "UNC_M_CAS_COUNT_SCH1.WR",
                       EventExtraAttr{},
                       {},
                   }}},
              {CpuArch::GNR,
               EventRefs{
                   EventRef{
                       "uncore_cas_count_sch_0_write",
                       PmuType::uncore_imc,
                       "UNC_M_CAS_COUNT_SCH0.WR",
                       EventExtraAttr{},
                       {},
                   },
                   EventRef{
                       "uncore_cas_count_sch_1_write",
                       PmuType::uncore_imc,
                       "UNC_M_CAS_COUNT_SCH1.WR",
                       EventExtraAttr{},
                       {},
                   }}},
          },
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_UNCORE_CHA_READ_MEM_BW_LOCAL",
          "Bandwidth (MB/sec) of read requests that miss the last level cache (LLC) and go to local memory.",
          "Counts read requests coming from a unit on this socket made into this CHA. Reads include all read opcodes (including RFO: the Read for Ownership issued before a write).",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "uncore_cha_reads_local",
                   PmuType::uncore_cha,
                   "UNC_CHA_REQUESTS.READS_LOCAL",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_UNCORE_CHA_WRITE_MEM_BW_LOCAL",
          "Bandwidth (MB/sec) of write requests that miss the last level cache (LLC) and go to local memory.",
          "Counts read requests coming from a remote socket made into the CHA. Reads include all read opcodes (including RFO: the Read for Ownership issued before a  write).",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "uncore_cha_writes_local",
                   PmuType::uncore_cha,
                   "UNC_CHA_REQUESTS.WRITES_LOCAL",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_UNCORE_CHA_READ_MEM_BW_REMOTE",
          "Bandwidth (MB/sec) of read requests that miss the last level cache (LLC) and go to remote memory.",
          "Counts read requests coming from a remote socket made into the CHA. Reads include all read opcodes (including RFO: the Read for Ownership issued before a  write).",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "uncore_cha_reads_remote",
                   PmuType::uncore_cha,
                   "UNC_CHA_REQUESTS.READS_REMOTE",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_UNCORE_CHA_WRITE_MEM_BW_REMOTE",
          "Bandwidth (MB/sec) of write requests that miss the last level cache (LLC) and go to remote memory.",
          "Counts the total number of read requests made into the Home Agent. Reads include all read opcodes (including RFO).  Writes include all writes (streaming, evictions, HitM, etc).",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "uncore_cha_writes_remote",
                   PmuType::uncore_cha,
                   "UNC_CHA_REQUESTS.WRITES_REMOTE",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_UNCORE_CHA_CLOCKTICKS",
          "Number of CHA clock cycles while the event is enabled",
          "Clockticks of the uncore caching and home agent (CHA)",
          std::map<TOptCpuArch, EventRefs>{
              {std::nullopt,
               EventRefs{EventRef{
                   "uncore_cha_clocktics",
                   PmuType::uncore_cha,
                   "UNC_CHA_CLOCKTICKS",
                   EventExtraAttr{},
                   {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  // Memory latency events for ICX and SPR
  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_UNCORE_MEMORY_LATENCY_LOCAL",
          "Average LLC demand data read miss latency for LOCAL requests (in ns)",
          "Average latency of a last level cache (LLC) demand data read miss (read memory access) addressed to local memory in nano seconds",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::ICX,
               EventRefs{
                   EventRef{
                       "uncore_cha_tor_occupancy.ia_miss_drd_local",
                       PmuType::uncore_cha,
                       "UNC_CHA_TOR_OCCUPANCY.IA_MISS_DRD_LOCAL",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "uncore_cha_tor_inserts.ia_miss_drd_local",
                       PmuType::uncore_cha,
                       "UNC_CHA_TOR_INSERTS.IA_MISS_DRD_LOCAL",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "uncore_cha_clocktics",
                       PmuType::uncore_cha,
                       "UNC_CHA_CLOCKTICKS",
                       EventExtraAttr{},
                       {}}}},
              {CpuArch::SPR,
               EventRefs{
                   EventRef{
                       "uncore_cha_tor_occupancy.ia_miss_drd_local",
                       PmuType::uncore_cha,
                       "UNC_CHA_TOR_OCCUPANCY.IA_MISS_DRD_LOCAL",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "uncore_cha_tor_inserts.ia_miss_drd_local",
                       PmuType::uncore_cha,
                       "UNC_CHA_TOR_INSERTS.IA_MISS_DRD_LOCAL",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "uncore_cha_clocktics",
                       PmuType::uncore_cha,
                       "UNC_CHA_CLOCKTICKS",
                       EventExtraAttr{},
                       {}}}},
              {CpuArch::EMR,
               EventRefs{
                   EventRef{
                       "uncore_cha_tor_occupancy.ia_miss_drd_local",
                       PmuType::uncore_cha,
                       "UNC_CHA_TOR_OCCUPANCY.IA_MISS_DRD_LOCAL",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "uncore_cha_tor_inserts.ia_miss_drd_local",
                       PmuType::uncore_cha,
                       "UNC_CHA_TOR_INSERTS.IA_MISS_DRD_LOCAL",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "uncore_cha_clocktics",
                       PmuType::uncore_cha,
                       "UNC_CHA_CLOCKTICKS",
                       EventExtraAttr{},
                       {}}}},
              {CpuArch::GNR,
               EventRefs{
                   EventRef{
                       "uncore_cha_tor_occupancy.ia_miss_drd_local",
                       PmuType::uncore_cha,
                       "UNC_CHA_TOR_OCCUPANCY.IA_MISS_DRD_LOCAL",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "uncore_cha_tor_inserts.ia_miss_drd_local",
                       PmuType::uncore_cha,
                       "UNC_CHA_TOR_INSERTS.IA_MISS_DRD_LOCAL",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "uncore_cha_clocktics",
                       PmuType::uncore_cha,
                       "UNC_CHA_CLOCKTICKS",
                       EventExtraAttr{},
                       {}}}},
          },
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_UNCORE_MEMORY_LATENCY_REMOTE",
          "Average LLC demand data read miss latency for REMOTE requests (in ns)",
          "Average latency of a last level cache (LLC) demand data read miss (read memory access) addressed to remote memory in nano seconds",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::ICX,
               EventRefs{
                   EventRef{
                       "uncore_cha_tor_occupancy.ia_miss_drd_remote",
                       PmuType::uncore_cha,
                       "UNC_CHA_TOR_OCCUPANCY.IA_MISS_DRD_REMOTE",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "uncore_cha_tor_inserts.ia_miss_drd_remote",
                       PmuType::uncore_cha,
                       "UNC_CHA_TOR_INSERTS.IA_MISS_DRD_REMOTE",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "uncore_cha_clocktics",
                       PmuType::uncore_cha,
                       "UNC_CHA_CLOCKTICKS",
                       EventExtraAttr{},
                       {}}}},
              {CpuArch::SPR,
               EventRefs{
                   EventRef{
                       "uncore_cha_tor_occupancy.ia_miss_drd_remote",
                       PmuType::uncore_cha,
                       "UNC_CHA_TOR_OCCUPANCY.IA_MISS_DRD_REMOTE",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "uncore_cha_tor_inserts.ia_miss_drd_remote",
                       PmuType::uncore_cha,
                       "UNC_CHA_TOR_INSERTS.IA_MISS_DRD_REMOTE",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "uncore_cha_clocktics",
                       PmuType::uncore_cha,
                       "UNC_CHA_CLOCKTICKS",
                       EventExtraAttr{},
                       {}}}},
              {CpuArch::EMR,
               EventRefs{
                   EventRef{
                       "uncore_cha_tor_occupancy.ia_miss_drd_remote",
                       PmuType::uncore_cha,
                       "UNC_CHA_TOR_OCCUPANCY.IA_MISS_DRD_REMOTE",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "uncore_cha_tor_inserts.ia_miss_drd_remote",
                       PmuType::uncore_cha,
                       "UNC_CHA_TOR_INSERTS.IA_MISS_DRD_REMOTE",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "uncore_cha_clocktics",
                       PmuType::uncore_cha,
                       "UNC_CHA_CLOCKTICKS",
                       EventExtraAttr{},
                       {}}}},
              {CpuArch::GNR,
               EventRefs{
                   EventRef{
                       "uncore_cha_tor_occupancy.ia_miss_drd_remote",
                       PmuType::uncore_cha,
                       "UNC_CHA_TOR_OCCUPANCY.IA_MISS_DRD_REMOTE",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "uncore_cha_tor_inserts.ia_miss_drd_remote",
                       PmuType::uncore_cha,
                       "UNC_CHA_TOR_INSERTS.IA_MISS_DRD_REMOTE",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "uncore_cha_clocktics",
                       PmuType::uncore_cha,
                       "UNC_CHA_CLOCKTICKS",
                       EventExtraAttr{},
                       {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));

  // SRF machines are currently single socket only
  metrics->add(
      std::make_shared<MetricDesc>(
          "HW_UNCORE_MEMORY_LATENCY",
          "Average LLC demand data read miss latency (in ns)",
          "Average latency of a last level cache (LLC) demand data read miss (read memory access) in nano seconds",
          std::map<TOptCpuArch, EventRefs>{
              {CpuArch::SRF,
               EventRefs{
                   EventRef{
                       "uncore_cha_tor_occupancy.ia_miss_drd_opt",
                       PmuType::uncore_cha,
                       "UNC_CHA_TOR_OCCUPANCY.IA_MISS_DRD_OPT",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "uncore_cha_tor_inserts.ia_miss_drd_opt",
                       PmuType::uncore_cha,
                       "UNC_CHA_TOR_INSERTS.IA_MISS_DRD_OPT",
                       EventExtraAttr{},
                       {}},
                   EventRef{
                       "uncore_cha_clocktics",
                       PmuType::uncore_cha,
                       "UNC_CHA_CLOCKTICKS",
                       EventExtraAttr{},
                       {}}}}},
          100'000'000,
          System::Permissions{},
          std::vector<std::string>{}));
}
} // namespace facebook::hbt::perf_event
