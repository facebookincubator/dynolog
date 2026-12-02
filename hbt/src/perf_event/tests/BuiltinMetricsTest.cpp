// Copyright (c) Meta Platforms, Inc. and affiliates.
//
// This source code is licensed under the MIT license found in the
// LICENSE file in the root directory of this source tree.

#include "hbt/src/perf_event/BuiltinMetrics.h"
#include "hbt/src/perf_event/PerCpuCountSampleGenerator.h"
#include "hbt/src/perf_event/json_events/generated/intel/JsonEvents.h"

#include <fmt/ostream.h>
#include <gtest/gtest.h>
#include <map>
#include <tuple>
#include <vector>

using namespace facebook::hbt::perf_event;

class BuiltinMetricsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    pmu_manager = makePmuDeviceManager();
    metrics = makeAvailableMetrics();
  }

  std::shared_ptr<PmuDeviceManager> pmu_manager;
  std::shared_ptr<Metrics> metrics;
};

TEST_F(BuiltinMetricsTest, Init) {
  EXPECT_GT(pmu_manager->getNumPmus(), 0);
  const auto& descs = metrics->getMetricDescs();
  EXPECT_GE(descs.size(), 3) << "Have at least ipc, page_faults and topdown";
  for (const auto& [k, d] : descs) {
    EXPECT_GT(d->brief_desc.size(), 0);
    EXPECT_GT(d->full_desc.size(), 0);
    EXPECT_GT(d->default_sampling_period, 0);
  }
  auto ipc_desc = metrics->getMetricDesc("ipc");
  EXPECT_EQ(ipc_desc->id, "ipc");
  EXPECT_EQ(ipc_desc->event_refs_by_arch.size(), 1);
  auto cpuInfo = pmu_manager->cpuInfo;
  HBT_LOG_INFO() << fmt::format(
      "CpuInfo: {} CpuArch: {}",
      fmt::streamed(cpuInfo),
      fmt::streamed(cpuInfo.cpu_arch));
  EXPECT_EQ(ipc_desc->event_refs_by_arch.at(std::nullopt).size(), 2);
}

TEST_F(BuiltinMetricsTest, ArmCpuIncludesArmCoreMetrics) {
  auto cpuInfo = facebook::hbt::CpuInfo::load();
  cpuInfo.cpu_family = CpuFamily::ARM;
  cpuInfo.cpu_arch = CpuArch::NEOVERSE_V2;
  auto armMetrics = makeAvailableMetricsForCpu(cpuInfo);

  auto llCacheMissDesc = armMetrics->getMetricDesc("HW_CORE_LL_CACHE_MISS_RD");
  ASSERT_NE(llCacheMissDesc, nullptr);

  auto eventRefs = llCacheMissDesc->getEventRefs(cpuInfo);
  ASSERT_TRUE(eventRefs.has_value());
  ASSERT_EQ(eventRefs->size(), 1);
  EXPECT_EQ(eventRefs->at(0).event_id, "ll_cache_miss_rd");
}

TEST_F(BuiltinMetricsTest, NeoverseV2RetiredTakenBranchAlias) {
  auto cpuInfo = facebook::hbt::CpuInfo::load();
  cpuInfo.cpu_family = CpuFamily::ARM;
  cpuInfo.cpu_arch = CpuArch::NEOVERSE_V2;
  auto pmuManager = std::make_shared<PmuDeviceManager>(cpuInfo);
  pmuManager->addPmu(
      std::make_shared<PmuDevice>(
          "armv8_pmuv3_test",
          PmuType::armv8_pmuv3,
          0,
          PERF_TYPE_RAW,
          "A dummy armv8_pmuv3 device",
          true));
  populatePmuDeviceManager(pmuManager);

  const auto pcWriteSpec =
      pmuManager->findEventDef("PC_WRITE_SPEC", PmuType::armv8_pmuv3);
  ASSERT_NE(pcWriteSpec, nullptr);
  EXPECT_EQ(pcWriteSpec->encoding.code, 0x76u);
  EXPECT_EQ(
      pmuManager->findEventDef(
          "branch-instructions-ret-tkn", PmuType::armv8_pmuv3),
      pcWriteSpec);
}

TEST_F(BuiltinMetricsTest, NeoverseV3UncoreMetricsRegistered) {
  auto v3Metrics = std::make_shared<Metrics>();
  addArmUncoreMetrics(v3Metrics);

  struct ExpectedMetric {
    const char* id;
    PmuType pmuType;
    const char* eventId;
  };
  const std::vector<ExpectedMetric> expected{
      {"HW_DMC_MEM_BEATS", PmuType::arm_cspmu_mc, "total_data_beats"},
      {"HW_CMN_MC_REQ_LOCAL", PmuType::arm_cmn, "hns_mc_reqs_local_sn"},
      {"HW_CMN_MC_REQ_REMOTE", PmuType::arm_cmn, "hns_mc_reqs_remote_sn"},
  };

  for (const auto& metric : expected) {
    const auto desc = v3Metrics->getMetricDesc(metric.id);
    const auto refs = desc->getEventRefs(CpuArch::NEOVERSE_V3);
    ASSERT_TRUE(refs.has_value()) << metric.id;
    ASSERT_EQ(refs->size(), 1u) << metric.id;
    EXPECT_EQ(refs->at(0).pmu_type, metric.pmuType) << metric.id;
    EXPECT_EQ(refs->at(0).event_id, metric.eventId) << metric.id;
    EXPECT_FALSE(desc->getEventRefs(CpuArch::NEOVERSE_V2).has_value())
        << metric.id;
  }
}

// Dyno reads each DfCsBw group by event index, so the per-port request types
// must stay in this order, all on amd_df, and exist only on Venice.
TEST_F(BuiltinMetricsTest, VeniceDfCsBwGroupsBundleFourRequestTypesPerPort) {
  auto amdMetrics = std::make_shared<Metrics>();
  addAmdUncoreMetrics(amdMetrics);

  for (int port = 0; port < 16; ++port) {
    const std::string id = "DfCsBw" + std::to_string(port);
    const std::string cs = ".cs" + std::to_string(port);
    const std::vector<std::string> expected{
        "zen6::cs_data_bw.rd_local" + cs,
        "zen6::cs_data_bw.rd_remote" + cs,
        "zen6::cs_data_bw.wr_local" + cs,
        "zen6::cs_data_bw.wr_remote" + cs,
    };
    const auto desc = amdMetrics->getMetricDesc(id);
    ASSERT_NE(desc, nullptr) << id;
    const auto refs = desc->getEventRefs(CpuArch::VENICE);
    ASSERT_TRUE(refs.has_value()) << id;
    std::vector<std::string> eventIds;
    for (const auto& ref : *refs) {
      EXPECT_EQ(ref.pmu_type, PmuType::amd_df) << id;
      eventIds.push_back(ref.event_id);
    }
    EXPECT_EQ(eventIds, expected) << id;
    EXPECT_FALSE(desc->getEventRefs(CpuArch::TURIN).has_value()) << id;
  }
}

TEST_F(BuiltinMetricsTest, CommonL1CacheMissesResolveByArchitecture) {
  struct TestCase {
    CpuFamily family;
    CpuArch arch;
    PmuType pmuType;
    const char* l1dEvent;
    const char* l1iEvent;
  };

  const std::vector<TestCase> testCases{
      {CpuFamily::INTEL,
       CpuArch::SPR,
       PmuType::cpu,
       "L1D.REPLACEMENT",
       "L2_RQSTS.ALL_CODE_RD"},
      {CpuFamily::INTEL,
       CpuArch::ICL,
       PmuType::cpu,
       "L1D.REPLACEMENT",
       "L2_RQSTS.ALL_CODE_RD"},
      {CpuFamily::INTEL,
       CpuArch::EMR,
       PmuType::cpu,
       "L1D.REPLACEMENT",
       "L2_RQSTS.ALL_CODE_RD"},
      {CpuFamily::INTEL,
       CpuArch::SRF,
       PmuType::cpu,
       "L1D.REPLACEMENT",
       "ICACHE.MISSES"},
      {CpuFamily::AMDZEN3,
       CpuArch::BERGAMO,
       PmuType::cpu,
       "l1_dcache_misses",
       "l1_icache_fill_misses"},
      {CpuFamily::AMDZEN6,
       CpuArch::VENICE,
       PmuType::cpu,
       "zen6::l1_dcache_misses",
       "l1_icache_fill_misses"},
      {CpuFamily::ARM,
       CpuArch::NEOVERSE_V2,
       PmuType::armv8_pmuv3,
       "l1d_cache_refill",
       "l1i_cache_refill"},
      {CpuFamily::ARM,
       CpuArch::NEOVERSE_V3,
       PmuType::armv8_pmuv3,
       "l1d_cache_refill",
       "l1i_cache_refill"},
  };

  for (const auto& testCase : testCases) {
    auto cpuInfo = facebook::hbt::CpuInfo::load();
    cpuInfo.cpu_family = testCase.family;
    cpuInfo.cpu_arch = testCase.arch;
    auto availableMetrics = makeAvailableMetricsForCpu(cpuInfo);

    for (const auto& [metricId, eventId] :
         std::vector<std::pair<const char*, const char*>>{
             {"l1d_cache_misses", testCase.l1dEvent},
             {"l1i_cache_misses", testCase.l1iEvent}}) {
      auto desc = availableMetrics->getMetricDesc(metricId);
      ASSERT_NE(desc, nullptr) << metricId;
      auto refs = desc->getEventRefs(cpuInfo);
      ASSERT_TRUE(refs.has_value()) << metricId;
      ASSERT_EQ(refs->size(), 1u) << metricId;
      EXPECT_EQ(refs->at(0).pmu_type, testCase.pmuType) << metricId;
      EXPECT_EQ(refs->at(0).event_id, eventId) << metricId;
    }
  }
}

TEST_F(BuiltinMetricsTest, BergamoTaskL1MetricsReuseAmdCoreCatalog) {
  auto cpuInfo = facebook::hbt::CpuInfo::load();
  cpuInfo.cpu_family = CpuFamily::AMDZEN3;
  cpuInfo.cpu_arch = CpuArch::BERGAMO;
  auto availableMetrics = makeAvailableMetricsForCpu(cpuInfo);

  for (const auto& [metricId, eventId] :
       std::vector<std::pair<const char*, const char*>>{
           {"CORE_L1_DCACHE_MISSES", "l1_dcache_misses"},
           {"CORE_L1_ICACHE_FILL_MISSES", "l1_icache_fill_misses"}}) {
    auto desc = availableMetrics->getMetricDesc(metricId);
    ASSERT_NE(desc, nullptr) << metricId;
    auto refs = desc->getEventRefs(cpuInfo);
    ASSERT_TRUE(refs.has_value()) << metricId;
    ASSERT_EQ(refs->size(), 1u) << metricId;
    EXPECT_EQ(refs->at(0).event_id, eventId) << metricId;
  }

  auto l2 = availableMetrics->getMetricDesc("l2_cache_misses");
  auto l2Refs = l2->getEventRefs(cpuInfo);
  ASSERT_TRUE(l2Refs.has_value());
  ASSERT_EQ(l2Refs->size(), 3u);
  EXPECT_EQ(l2Refs->at(0).event_id, "l2_cache_misses_no_prefetcher");
  EXPECT_EQ(l2Refs->at(1).event_id, "l1_l2_pf_hit_in_l3");
  EXPECT_EQ(l2Refs->at(2).event_id, "l1_l2_pf_miss_in_l3");

  auto l3 = availableMetrics->getMetricDesc("l3_cache_misses");
  auto l3Refs = l3->getEventRefs(cpuInfo);
  ASSERT_TRUE(l3Refs.has_value());
  ASSERT_EQ(l3Refs->size(), 1u);
  EXPECT_EQ(l3Refs->at(0).event_id, "LONGEST_LAT_CACHE.MISS");
}

TEST_F(BuiltinMetricsTest, VeniceTaskCacheProxyMetricsResolve) {
  auto cpuInfo = facebook::hbt::CpuInfo::load();
  cpuInfo.cpu_family = CpuFamily::AMDZEN6;
  cpuInfo.cpu_arch = CpuArch::VENICE;
  auto availableMetrics = makeAvailableMetricsForCpu(cpuInfo);

  auto l2 = availableMetrics->getMetricDesc("l2_cache_misses");
  auto l2Refs = l2->getEventRefs(cpuInfo);
  ASSERT_TRUE(l2Refs.has_value());
  ASSERT_EQ(l2Refs->size(), 3u);
  EXPECT_EQ(l2Refs->at(0).event_id, "l2_cache_misses_no_prefetcher");
  EXPECT_EQ(l2Refs->at(1).event_id, "l1_l2_pf_hit_in_l3");
  EXPECT_EQ(l2Refs->at(2).event_id, "l1_l2_pf_miss_in_l3");

  for (const auto& [metricId, eventId] :
       std::vector<std::pair<const char*, const char*>>{
           {"l2_cache_fills_l3_misses_responses", "l2_fill_l3_miss_resp"},
           {"l2_cache_fills_dram_responses", "l2_fill_dram_resp"}}) {
    auto desc = availableMetrics->getMetricDesc(metricId);
    auto refs = desc->getEventRefs(cpuInfo);
    ASSERT_TRUE(refs.has_value()) << metricId;
    ASSERT_EQ(refs->size(), 1u) << metricId;
    EXPECT_EQ(refs->at(0).event_id, eventId) << metricId;
  }
}

TEST_F(BuiltinMetricsTest, IclAndEmrTaskL1MetricsReuseIntelCoreCatalog) {
  for (const auto arch : {CpuArch::ICL, CpuArch::EMR}) {
    auto cpuInfo = facebook::hbt::CpuInfo::load();
    cpuInfo.cpu_family = CpuFamily::INTEL;
    cpuInfo.cpu_arch = arch;
    auto availableMetrics = makeAvailableMetricsForCpu(cpuInfo);

    for (const auto& [metricId, eventId] :
         std::vector<std::pair<const char*, const char*>>{
             {"HW_CORE_DCACHE_MISSES", "L1D.REPLACEMENT"},
             {"HW_CORE_ICACHE_MISSES", "L2_RQSTS.ALL_CODE_RD"}}) {
      auto desc = availableMetrics->getMetricDesc(metricId);
      ASSERT_NE(desc, nullptr) << metricId << " on " << arch;
      auto refs = desc->getEventRefs(cpuInfo);
      ASSERT_TRUE(refs.has_value()) << metricId << " on " << arch;
      ASSERT_EQ(refs->size(), 1u) << metricId << " on " << arch;
      EXPECT_EQ(refs->at(0).event_id, eventId) << metricId << " on " << arch;
    }
  }
}

TEST_F(BuiltinMetricsTest, SprTaskCacheMetricsReuseIntelCoreCatalog) {
  auto cpuInfo = facebook::hbt::CpuInfo::load();
  cpuInfo.cpu_family = CpuFamily::INTEL;
  cpuInfo.cpu_arch = CpuArch::SPR;
  auto availableMetrics = makeAvailableMetricsForCpu(cpuInfo);

  const std::vector<std::pair<const char*, const char*>> expected{
      {"HW_CORE_DCACHE_MISSES", "L1D.REPLACEMENT"},
      {"HW_CORE_ICACHE_MISSES", "L2_RQSTS.ALL_CODE_RD"},
      {"HW_CORE_L2_MISSES", "L2_LINES_IN.ALL"},
      {"HW_CORE_LLC_MISSES", "LONGEST_LAT_CACHE.MISS"},
  };
  for (const auto& [metricId, eventId] : expected) {
    auto desc = availableMetrics->getMetricDesc(metricId);
    ASSERT_NE(desc, nullptr) << metricId;
    auto refs = desc->getEventRefs(cpuInfo);
    ASSERT_TRUE(refs.has_value()) << metricId;
    ASSERT_EQ(refs->size(), 1u) << metricId;
    EXPECT_EQ(refs->at(0).pmu_type, PmuType::cpu) << metricId;
    EXPECT_EQ(refs->at(0).event_id, eventId) << metricId;
  }
}

TEST_F(BuiltinMetricsTest, SrfTaskCacheMetricsReuseIntelCoreCatalog) {
  auto cpuInfo = facebook::hbt::CpuInfo::load();
  cpuInfo.cpu_family = CpuFamily::INTEL;
  cpuInfo.cpu_arch = CpuArch::SRF;
  auto availableMetrics = makeAvailableMetricsForCpu(cpuInfo);

  const std::vector<std::pair<const char*, const char*>> expected{
      {"HW_CORE_DCACHE_MISSES", "L1D.REPLACEMENT"},
      {"HW_CORE_ICACHE_MISSES", "ICACHE.MISSES"},
      {"HW_CORE_L2_MISSES", "L2_LINES_IN.ALL"},
      {"HW_CORE_LLC_MISSES", "LONGEST_LAT_CACHE.MISS"},
  };
  for (const auto& [metricId, eventId] : expected) {
    auto desc = availableMetrics->getMetricDesc(metricId);
    ASSERT_NE(desc, nullptr) << metricId;
    auto refs = desc->getEventRefs(cpuInfo);
    ASSERT_TRUE(refs.has_value()) << metricId;
    ASSERT_EQ(refs->size(), 1u) << metricId;
    EXPECT_EQ(refs->at(0).pmu_type, PmuType::cpu) << metricId;
    EXPECT_EQ(refs->at(0).event_id, eventId) << metricId;
  }
}

TEST_F(BuiltinMetricsTest, SierraForestTakenBranchAliasResolves) {
  auto pmuManager = std::make_shared<PmuDeviceManager>(
      facebook::hbt::CpuInfo("Intel", 6, 175, 0));
  populatePmuDeviceManager(pmuManager);

  const auto eventDef =
      pmuManager->findEventDef("BR_INST_RETIRED.NEAR_TAKEN", PmuType::cpu);
  ASSERT_NE(eventDef, nullptr);
  EXPECT_EQ(eventDef->encoding.code, 0xc4u);
  EXPECT_EQ(eventDef->encoding.umask, 0xc0u);
  ASSERT_TRUE(eventDef->features.has_value());
  EXPECT_EQ(eventDef->features->pebs, 1u);
  EXPECT_EQ(eventDef->isPrecise(), true);
  EXPECT_EQ(eventDef->errata, "SRF7");
  EXPECT_EQ(
      pmuManager->findEventDef("branch-instructions-ret-tkn", PmuType::cpu),
      eventDef);
  EXPECT_EQ(
      pmuManager->findEventDef("br_inst_retired.near_taken", PmuType::cpu),
      eventDef);
}

TEST_F(BuiltinMetricsTest, SierraForestL2CacheMissesUseLinesIn) {
  auto cpuInfo = facebook::hbt::CpuInfo::load();
  cpuInfo.cpu_family = CpuFamily::INTEL;
  cpuInfo.cpu_arch = CpuArch::SRF;
  auto availableMetrics = makeAvailableMetricsForCpu(cpuInfo);

  auto desc = availableMetrics->getMetricDesc("l2_cache_misses");
  ASSERT_NE(desc, nullptr);
  auto refs = desc->getEventRefs(cpuInfo);
  ASSERT_TRUE(refs.has_value());
  ASSERT_EQ(refs->size(), 1u);
  EXPECT_EQ(refs->at(0).pmu_type, PmuType::cpu);
  EXPECT_EQ(refs->at(0).event_id, "L2_LINES_IN.ALL");

  auto pmuManager = std::make_shared<PmuDeviceManager>(
      facebook::hbt::CpuInfo("Intel", 6, 175, 0));
  populatePmuDeviceManager(pmuManager);
  auto eventDef = pmuManager->findEventDef("L2_LINES_IN.ALL");
  ASSERT_NE(eventDef, nullptr);
  EXPECT_EQ(eventDef->encoding.code, 0x25u);
  EXPECT_EQ(eventDef->encoding.umask, 0x1eu);

  eventDef = pmuManager->findEventDef("L1D.REPLACEMENT");
  ASSERT_NE(eventDef, nullptr);
  EXPECT_EQ(eventDef->encoding.code, 0x51u);
  EXPECT_EQ(eventDef->encoding.umask, 0x01u);
}

TEST_F(BuiltinMetricsTest, LegacyIntelCatalogsPreserveDramAccessOverlay) {
  const std::vector<std::pair<uint32_t, CpuArch>> architectures{
      {61, CpuArch::BDW},
      {79, CpuArch::BDX},
      {86, CpuArch::BDW_DE},
      {78, CpuArch::SKL},
  };

  for (const auto& [model, arch] : architectures) {
    const facebook::hbt::CpuInfo cpuInfo("Intel", 6, model, 0);
    ASSERT_EQ(cpuInfo.cpu_arch, arch) << model;
    auto pmuManager = std::make_shared<PmuDeviceManager>(cpuInfo);
    populatePmuDeviceManager(pmuManager);
    EXPECT_NE(
        pmuManager->findEventDef("DynoPerfCounter::DRAM_ACCESS_READS"), nullptr)
        << arch;
  }
}

TEST_F(BuiltinMetricsTest, SprAndEmrCatalogsSupportEveryStepping) {
  const std::vector<std::pair<uint32_t, CpuArch>> architectures{
      {143, CpuArch::SPR},
      {207, CpuArch::EMR},
  };
  const std::vector<std::tuple<const char*, uint64_t, uint64_t>> events{
      {"UNC_M_CAS_COUNT.RD", 0x05, 0xcf},
      {"UNC_M_CAS_COUNT.WR", 0x05, 0xf0},
  };

  for (const auto& [model, arch] : architectures) {
    for (uint32_t stepping = 0; stepping < 16; ++stepping) {
      SCOPED_TRACE(
          fmt::format("{} stepping {}", fmt::streamed(arch), stepping));
      const facebook::hbt::CpuInfo cpuInfo("Intel", 6, model, stepping);
      ASSERT_EQ(cpuInfo.cpu_arch, arch);
      auto pmuManager = std::make_shared<PmuDeviceManager>(cpuInfo);
      pmuManager->addPmu(
          std::make_shared<PmuDevice>(
              "uncore_imc", PmuType::uncore_imc, 0, 0, "Test IMC PMU", true));
      ASSERT_NO_THROW(generated::addEvents(model, stepping, *pmuManager));

      for (const auto& [eventId, code, umask] : events) {
        const auto event = pmuManager->findEventDef(eventId);
        ASSERT_NE(event, nullptr) << eventId;
        EXPECT_EQ(event->encoding.code, code) << eventId;
        EXPECT_EQ(event->encoding.umask, umask) << eventId;
      }
    }
  }
}

TEST_F(BuiltinMetricsTest, VendorCoreMetricCatalogsRemainAvailable) {
  auto intelMetrics = std::make_shared<Metrics>();
  addIntelCoreMetrics(intelMetrics);
  EXPECT_NE(intelMetrics->getMetricDesc("HW_CORE_DCACHE_MISSES"), nullptr);
  EXPECT_NE(intelMetrics->getMetricDesc("HW_CORE_ICACHE_MISSES"), nullptr);

  auto amdMetrics = std::make_shared<Metrics>();
  addAmdCoreMetrics(amdMetrics);
  EXPECT_NE(amdMetrics->getMetricDesc("CORE_L1_DCACHE_MISSES"), nullptr);
  EXPECT_NE(amdMetrics->getMetricDesc("CORE_L1_ICACHE_FILL_MISSES"), nullptr);

  auto armMetrics = std::make_shared<Metrics>();
  addArmCoreMetrics(armMetrics);
  EXPECT_NE(armMetrics->getMetricDesc("HW_CORE_L1_DCACHE_REFILL"), nullptr);
  EXPECT_NE(armMetrics->getMetricDesc("HW_CORE_L1_ICACHE_REFILL"), nullptr);
}

TEST_F(BuiltinMetricsTest, NeoverseV3CoreMetricsBindV3Events) {
  auto armMetrics = std::make_shared<Metrics>();
  addArmCoreMetrics(armMetrics);

  const std::map<std::string, std::string> neoverseV3Events{
      {"HW_CORE_BR_MIS_PRED_RETIRED", "BR_MIS_PRED_RETIRED_V3"},
      {"HW_CORE_BR_RETIRED", "BR_RETIRED_V3"},
      {"HW_CORE_FP_SCALE_OPS_SPEC", "FP_SCALE_OPS_SPEC_V3"},
      {"HW_CORE_FP_FIXED_OPS_SPEC", "FP_FIXED_OPS_SPEC_V3"},
      {"HW_CORE_OP_RETIRED", "OP_RETIRED_V3"},
      {"HW_CORE_OP_SPEC", "OP_SPEC_V3"},
      {"HW_CORE_STALL_SLOT_BACKEND", "STALL_SLOT_BACKEND_V3"},
      {"HW_CORE_STALL_SLOT_FRONTEND", "STALL_SLOT_FRONTEND_V3"},
      {"HW_CORE_STALL_SLOT", "STALL_SLOT_V3"},
      {"HW_CORE_STALL_FRONTEND_FLUSH", "STALL_FRONTEND_FLUSH_V3"},
  };
  for (const auto& [metricId, eventId] : neoverseV3Events) {
    const auto metric = armMetrics->getMetricDesc(metricId);
    ASSERT_NE(metric, nullptr) << metricId;
    const auto refs = metric->getEventRefs(CpuArch::NEOVERSE_V3);
    ASSERT_TRUE(refs.has_value()) << metricId;
    ASSERT_EQ(refs->size(), 1u) << metricId;
    EXPECT_EQ(refs->at(0).event_id, eventId) << metricId;
  }

  for (const auto* metricId :
       {"HW_CORE_BR_MIS_PRED_RETIRED",
        "HW_CORE_FP_SCALE_OPS_SPEC",
        "HW_CORE_FP_FIXED_OPS_SPEC",
        "HW_CORE_STALL_SLOT",
        "HW_CORE_STALL_FRONTEND_FLUSH"}) {
    const auto metric = armMetrics->getMetricDesc(metricId);
    ASSERT_NE(metric, nullptr) << metricId;
    EXPECT_FALSE(metric->getEventRefs(CpuArch::NEOVERSE_V2).has_value())
        << metricId;
  }
}

TEST_F(BuiltinMetricsTest, VeraUncoreMetricsRegistered) {
  // addArmUncoreMetrics is arch-neutral C++ (only its call site in
  // addUncoreMetrics is __aarch64__-gated), so it can be exercised directly on
  // any host. Registers the Vera-Rubin uncore metrics for NEOVERSE_V2.
  auto veraMetrics = std::make_shared<Metrics>();
  addArmUncoreMetrics(veraMetrics, /*cpuSockets=*/2);

  const auto& descs = veraMetrics->getMetricDescs();
  // A representative metric per Vera uncore PMU family must be registered.
  for (const auto* id :
       {"HW_UCF_MEM_BYTES_RD",
        "HW_UCF_CYCLES",
        "HW_VC2C_CYCLES",
        "HW_CMEM_RD_CUM_OUTS",
        "HW_PCIE_RD_BYTES",
        "HW_PCIE_TGT_WR_BYTES",
        "HW_NVCLINK_IN_RD_REQ",
        "HW_NVDLINK_IN_RD_REQ"}) {
    EXPECT_EQ(descs.count(id), 1u) << "missing Vera uncore metric " << id;
  }

  // The event ref must bind the expected PMU + sysfs event for NEOVERSE_V2.
  auto desc = veraMetrics->getMetricDesc("HW_UCF_MEM_BYTES_RD");
  auto refs = desc->getEventRefs(CpuArch::NEOVERSE_V2);
  ASSERT_TRUE(refs.has_value());
  ASSERT_EQ(refs->size(), 1u);
  EXPECT_EQ(refs->at(0).pmu_type, PmuType::nvidia_ucf_pmu);
  EXPECT_EQ(refs->at(0).event_id, "mem_bytes_rd");
}

TEST_F(BuiltinMetricsTest, GracePcieMetricsBindGraceEvents) {
  auto armMetrics = std::make_shared<Metrics>();
  addArmUncoreMetrics(armMetrics, /*cpuSockets=*/2);

  const std::map<std::string, std::string> gracePcieEvents{
      {"HW_PCIE_RD_BYTES_LOC", "rd_bytes_loc"},
      {"HW_PCIE_RD_BYTES_REM", "rd_bytes_rem"},
      {"HW_PCIE_WR_BYTES_LOC", "wr_bytes_loc"},
      {"HW_PCIE_WR_BYTES_REM", "wr_bytes_rem"},
  };
  for (const auto& [metricId, eventId] : gracePcieEvents) {
    const auto metric = armMetrics->getMetricDesc(metricId);
    ASSERT_NE(metric, nullptr) << metricId;
    const auto refs = metric->getEventRefs(CpuArch::NEOVERSE_V2);
    ASSERT_TRUE(refs.has_value()) << metricId;
    ASSERT_EQ(refs->size(), 1u) << metricId;
    EXPECT_EQ(refs->at(0).pmu_type, PmuType::nvidia_pcie_pmu) << metricId;
    EXPECT_EQ(refs->at(0).event_id, eventId) << metricId;
  }
}

TEST_F(BuiltinMetricsTest, HwCacheEvents) {
  // -- test for hw cache events
  auto l1_dcache_load_hits = pmu_manager->findEventDef(
      "l1_dcache_load_hits", std::nullopt, "generic_hw_cache");
  EXPECT_NE(l1_dcache_load_hits, nullptr);
  auto dtlb_load_misses =
      pmu_manager->findEventDef("dTLB-load-misses", std::nullopt);
  EXPECT_NE(dtlb_load_misses, nullptr);
  auto llc_load_misses =
      pmu_manager->findEventDef("LLC-load-misses", std::nullopt);
  EXPECT_NE(llc_load_misses, nullptr);
  uint64_t l1_cache_encoding = (PERF_COUNT_HW_CACHE_L1D) |
      (PERF_COUNT_HW_CACHE_OP_READ << 8) |
      (PERF_COUNT_HW_CACHE_RESULT_ACCESS << 16);
  EXPECT_EQ(l1_dcache_load_hits->encoding.code, l1_cache_encoding);
  EXPECT_EQ(
      l1_dcache_load_hits->full_desc, "Level 1 data cache load operation hits");
  EXPECT_EQ(l1_dcache_load_hits->isPrecise(), std::nullopt);
}

TEST_F(BuiltinMetricsTest, HwEvents) {
  // -- test for hw events
  auto instructions =
      pmu_manager->findEventDef("instructions", PmuType::generic_hardware);
  EXPECT_NE(instructions, nullptr);
  auto cpu_cycles =
      pmu_manager->findEventDef("cpu_cycles", PmuType::generic_hardware);
  EXPECT_NE(cpu_cycles, nullptr);
  auto cache_references =
      pmu_manager->findEventDef("cache_references", PmuType::generic_hardware);
  EXPECT_NE(cache_references, nullptr);
  auto cache_misses =
      pmu_manager->findEventDef("cache-misses", PmuType::generic_hardware);
  EXPECT_NE(cache_misses, nullptr);
  auto branch_instructions = pmu_manager->findEventDef(
      "branch_instructions", PmuType::generic_hardware);
  EXPECT_NE(branch_instructions, nullptr);
  auto bus_cycles =
      pmu_manager->findEventDef("bus_cycles", PmuType::generic_hardware);
  EXPECT_NE(bus_cycles, nullptr);
  auto branch_misses =
      pmu_manager->findEventDef("branch-misses", PmuType::generic_hardware);
  EXPECT_NE(branch_misses, nullptr);
  auto bus_cycles_hyphen =
      pmu_manager->findEventDef("bus-cycles", PmuType::generic_hardware);
  EXPECT_NE(bus_cycles_hyphen, nullptr);
  auto branch_instructions_hyphen = pmu_manager->findEventDef(
      "branch-instructions", PmuType::generic_hardware);
  EXPECT_NE(branch_instructions_hyphen, nullptr);
  auto cache_references_hyphen =
      pmu_manager->findEventDef("cache-references", PmuType::generic_hardware);
  EXPECT_NE(cache_references_hyphen, nullptr);
  auto retired_instructions = pmu_manager->findEventDef(
      "retired_instructions", PmuType::generic_hardware);
  EXPECT_NE(retired_instructions, nullptr);
  auto ref_cycles =
      pmu_manager->findEventDef("ref-cycles", PmuType::generic_hardware);
  EXPECT_NE(ref_cycles, nullptr);
  auto stalled_cycles_frontend = pmu_manager->findEventDef(
      "stalled-cycles-frontend", PmuType::generic_hardware);
  EXPECT_NE(stalled_cycles_frontend, nullptr);
  auto stalled_cycles_backend = pmu_manager->findEventDef(
      "stalled-cycles-frontend", PmuType::generic_hardware);
  EXPECT_NE(stalled_cycles_frontend, nullptr);
}

TEST_F(BuiltinMetricsTest, SwEvents) {
  // -- test for sw events
  auto task_clock = pmu_manager->findEventDef("task_clock", PmuType::software);
  EXPECT_NE(task_clock, nullptr);
  auto context_switches =
      pmu_manager->findEventDef("context-switches", PmuType::software);
  EXPECT_NE(context_switches, nullptr);
  auto task_clock_hyphen =
      pmu_manager->findEventDef("task-clock", PmuType::software);
  EXPECT_NE(task_clock_hyphen, nullptr);
  auto cpu_migrations =
      pmu_manager->findEventDef("cpu-migrations", PmuType::software);
  EXPECT_NE(cpu_migrations, nullptr);
  auto minor_faults =
      pmu_manager->findEventDef("minor-faults", PmuType::software);
  EXPECT_NE(minor_faults, nullptr);
  auto major_faults =
      pmu_manager->findEventDef("major-faults", PmuType::software);
  EXPECT_NE(major_faults, nullptr);
  auto alignment_faults =
      pmu_manager->findEventDef("alignment-faults", PmuType::software);
  EXPECT_NE(alignment_faults, nullptr);
  auto emulation_faults =
      pmu_manager->findEventDef("emulation-faults", PmuType::software);
  EXPECT_NE(emulation_faults, nullptr);
  auto page_faults =
      pmu_manager->findEventDef("page-faults", PmuType::software);
  EXPECT_NE(page_faults, nullptr);
  auto cpu_clock = pmu_manager->findEventDef("cpu_clock", PmuType::software);
  EXPECT_NE(cpu_clock, nullptr);
  auto cpu_clock_hyphen =
      pmu_manager->findEventDef("cpu-clock", PmuType::software);
  EXPECT_NE(cpu_clock_hyphen, nullptr);
}

TEST_F(BuiltinMetricsTest, TracepointEvents) {
  // -- test for tracepoint events
  /*
   * XXX: Temporarily disable because this test requires
   * tracing capabilities that are not always present in SandCastle.
  auto tracepoint = pmu_manager->findEventDef("syscalls:sys_enter_mmap",
  PmuType::tracepoint); EXPECT_NE(tracepoint, nullptr); tracepoint =
  pmu_manager->findEventDef("syscalls:sys_enter_clone", PmuType::tracepoint);
  EXPECT_NE(tracepoint, nullptr);
  tracepoint = pmu_manager->findEventDef("exceptions:page_fault_user",
  PmuType::tracepoint); EXPECT_NE(tracepoint, nullptr); tracepoint =
  pmu_manager->findEventDef("irq:softirq_entry", PmuType::tracepoint);
  EXPECT_NE(tracepoint, nullptr);
  tracepoint = pmu_manager->findEventDef("migrate:mm_migrate_pages",
  PmuType::tracepoint); EXPECT_NE(tracepoint, nullptr); tracepoint =
  pmu_manager->findEventDef("net:netif_receive_skb_entry", PmuType::tracepoint);
  EXPECT_NE(tracepoint, nullptr);
  tracepoint = pmu_manager->findEventDef("net:net_dev_start_xmit",
  PmuType::tracepoint); EXPECT_NE(tracepoint, nullptr); tracepoint =
  pmu_manager->findEventDef("random:urandom_read", PmuType::tracepoint);
  EXPECT_NE(tracepoint, nullptr);
  tracepoint = pmu_manager->findEventDef("sched:sched_switch",
  PmuType::tracepoint); EXPECT_NE(tracepoint, nullptr); tracepoint =
  pmu_manager->findEventDef("sched:sched_wakeup", PmuType::tracepoint);
  EXPECT_NE(tracepoint, nullptr);
  tracepoint = pmu_manager->findEventDef("tlb:tlb_flush", PmuType::tracepoint);
  EXPECT_NE(tracepoint, nullptr);
  tracepoint = pmu_manager->findEventDef("workqueue:workqueue_queue_work",
  PmuType::tracepoint); EXPECT_NE(tracepoint, nullptr); tracepoint =
  pmu_manager->findEventDef("workqueue:workqueue_execute_start",
  PmuType::tracepoint); EXPECT_NE(tracepoint, nullptr); tracepoint =
  pmu_manager->findEventDef("xfs:xfs_extent_busy", PmuType::tracepoint);
  EXPECT_NE(tracepoint, nullptr);
  */
}

TEST_F(BuiltinMetricsTest, CanonicalEventName) {
  pmu_manager->addEvent(
      std::make_shared<EventDef>(
          PmuType::generic_hardware,
          "Dummy-EVENT",
          EventDef::Encoding{.code = PERF_COUNT_HW_BRANCH_MISSES},
          "Dummy event for testing canonical name.",
          "Dummy event for testing canonical name."));
  auto dummy_event = pmu_manager->findEventDef(
      "dummy_event", std::nullopt, "generic_hardware");
  EXPECT_NE(dummy_event, nullptr);
  pmu_manager->addEvent(
      std::make_shared<EventDef>(
          PmuType::generic_hardware,
          "dummy-event2",
          EventDef::Encoding{.code = PERF_COUNT_HW_BRANCH_MISSES},
          "Dummy event2 for testing canonical name.",
          "Dummy event2 for testing canonical name."));
  // test duplicated aliases would not fail
  std::vector<EventId> aliases = {"alias", "alias"};
  pmu_manager->addAliases("dummy-event2", aliases);
  auto dummy_event2 = pmu_manager->findEventDef("dummy_event2");
  EXPECT_NE(dummy_event2, nullptr);
  pmu_manager->addEvent(
      std::make_shared<EventDef>(
          PmuType::generic_hardware,
          "DUMMYEVENT3",
          EventDef::Encoding{.code = PERF_COUNT_HW_BRANCH_MISSES},
          "Dummy event3 for testing canonical name.",
          "Dummy event3 for testing canonical name."));
  auto dummy_event3 = pmu_manager->findEventDef("dummyevent3");
  EXPECT_NE(dummy_event3, nullptr);
  // test when user enters non-canonical event alias
  auto dummy_event4 = pmu_manager->findEventDef("dummyEvent3");
  EXPECT_NE(dummy_event4, nullptr);
}

TEST_F(BuiltinMetricsTest, PerfEventAttrPrecise) {
  auto ev_def = pmu_manager->findEventDef("cycles");
  EXPECT_TRUE(ev_def != nullptr);
  EXPECT_EQ(ev_def->id, "cpu_cycles");
  EXPECT_EQ(ev_def->isPrecise(), std::nullopt);

  auto ipc_desc = metrics->getMetricDesc("ipc");
  EXPECT_EQ(ipc_desc->id, "ipc");

  // A map of CPU ID: Event Configuration.
  PerCpuEventConfs per_cpu_confs;

  // Set CPU 0. An alternative is to use CpuSet.
  cpu_set_t cpus;
  CPU_ZERO(&cpus);
  CPU_SET(0, &cpus);

  // Build the event configuration for each CPU in mon_cpus.
  pmu_manager->makePerCpuConfs(
      ev_def->pmu_type,
      ev_def->id,
      // Make it track user-space only.
      EventExtraAttr::makeUserOnly(PreciseIpLevel::kRequireZeroSkid),
      // No transformations for values.
      EventValueTransforms(),
      cpus,
      per_cpu_confs);

  // One event.
  EXPECT_EQ(per_cpu_confs.size(), 1);

  // Event at CPU 0.
  auto ev_conf = per_cpu_confs[0];

  struct perf_event_attr attr;
  CpuCountSampleGenerator::init_perf_event_attrs(
      {ev_conf}, 1'000'000, &attr, true);

  // Verify that perf_event_attr was set correctly.
  EXPECT_EQ(attr.type, PERF_TYPE_HARDWARE);
  EXPECT_EQ(attr.sample_period, 1'000'000);
  EXPECT_EQ(attr.precise_ip, 3);
}

TEST_F(BuiltinMetricsTest, PerfEventAttrPreciseJson) {
  if (facebook::hbt::CpuInfo::load().cpu_family != CpuFamily::INTEL) {
    GTEST_SKIP() << "Unsupported cpu_family "
                 << facebook::hbt::CpuInfo::load().cpu_family
                 << " (run this test on Intel)";
  }

  auto ev_def = pmu_manager->findEventDef("UOPS_RETIRED.ALL");
  if (!ev_def) {
    ev_def = pmu_manager->findEventDef("UOPS_RETIRED.RETIRE_SLOTS");
  }

  ASSERT_TRUE(ev_def != nullptr);
  EXPECT_TRUE(
      ev_def->id == "UOPS_RETIRED.ALL" ||
      ev_def->id == "UOPS_RETIRED.RETIRE_SLOTS");

  // UOPS_RETIRED.RETIRE_SLOTS is only precise on systems where UOPS_RETIRED.ALL
  // is already present.
  EXPECT_EQ(
      ev_def->isPrecise(), ev_def->id == "UOPS_RETIRED.ALL" ? true : false);

  // A map of CPU ID: Event Configuration.
  PerCpuEventConfs per_cpu_confs;

  // Set CPU 0. An alternative is to use CpuSet.
  cpu_set_t cpus;
  CPU_ZERO(&cpus);
  CPU_SET(0, &cpus);

  // Build the event configuration for each CPU in mon_cpus.
  pmu_manager->makePerCpuConfs(
      ev_def->pmu_type,
      ev_def->id,
      // Make it track user-space only.
      EventExtraAttr::makeUserOnly(PreciseIpLevel::kRequireZeroSkid),
      // No transformations for values.
      EventValueTransforms(),
      cpus,
      per_cpu_confs);

  // One event.
  EXPECT_EQ(per_cpu_confs.size(), 1);

  // Event at CPU 0.
  auto ev_conf = per_cpu_confs[0];

  struct perf_event_attr attr;
  CpuCountSampleGenerator::init_perf_event_attrs(
      {ev_conf}, 1'000'000, &attr, false);

  // Verify that perf_event_attr was set correctly.
  EXPECT_EQ(attr.type, PERF_TYPE_RAW);
  EXPECT_EQ(attr.sample_period, 1'000'000);
  EXPECT_EQ(attr.precise_ip, 3);
}

TEST_F(BuiltinMetricsTest, LibPfm4) {
  // Get generic events.
  auto hw_pmu = pmu_manager->findPmuDeviceByName("generic_hardware");
  EXPECT_TRUE(hw_pmu != nullptr);
  auto generic_events = hw_pmu->makeLibPfm4Groups();
  EXPECT_GT(generic_events->size(), 8);
  // Get raw events (like Intel JSON ones).
  auto cpu_pmu = pmu_manager->findPmuDeviceByName("cpu");
  EXPECT_TRUE(cpu_pmu != nullptr);
  auto raw_events = cpu_pmu->makeLibPfm4Groups();
  // Lightweight version of json events has smaller number of event groups
  EXPECT_GT(raw_events->size(), 10);
}

TEST_F(BuiltinMetricsTest, IntelPtPmu) {
  auto ipt_pmu = pmu_manager->findPmuDeviceByName("intel_pt");
  if (!ipt_pmu) {
    HBT_LOG_WARNING() << "Skip IntelPtPmu test as machine doesn't support";
    return;
  }
  EXPECT_TRUE(ipt_pmu->inSysFs());
  EXPECT_FALSE(ipt_pmu->format.empty());
  EXPECT_FALSE(ipt_pmu->caps.empty());
  // "pt" format entry should present if intel pt feature is supported.
  EXPECT_TRUE(ipt_pmu->format.contains("pt"));
  EXPECT_EQ(ipt_pmu->format["pt"].name, "pt");
  EXPECT_EQ(ipt_pmu->format["pt"].type, PmuDevice::ConfigType::config);
  EXPECT_EQ(ipt_pmu->format["pt"].msb, 0);
}

TEST_F(BuiltinMetricsTest, IntelPtDefaultEvent) {
  auto ipt_pmu = pmu_manager->findPmuDeviceByName("intel_pt");
  if (!ipt_pmu) {
    HBT_LOG_WARNING() << "Skip IntelPtPmu test as machine doesn't support";
    return;
  }
  auto eventDefPtr = ipt_pmu->findEventDef("ipt-default");
  ASSERT_TRUE(eventDefPtr);

  auto eventConfig = eventDefPtr->makeConfigs(ipt_pmu->getPmuId());
  EXPECT_NE(eventConfig.config, 0x0);
}
