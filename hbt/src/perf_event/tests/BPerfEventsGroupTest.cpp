// Copyright (c) Meta Platforms, Inc. and affiliates.
//
// This source code is licensed under the MIT license found in the
// LICENSE file in the root directory of this source tree.

#include "hbt/src/perf_event/BPerfEventsGroup.h"
#include "hbt/src/perf_event/BuiltinMetrics.h"

#include <bpf/bpf.h>
#include <gtest/gtest.h>
#include <linux/perf_event.h>
#include <sched.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

using namespace facebook::hbt;
using namespace facebook::hbt::perf_event;

// TODO it's not guaranteed that a process in /sys/fs/cgroup/system.slice/ get
// scheduled during a 10ms window so change EXPECT_GT to EXPECT_GE for now. We
// should use a dedicated cgroup for testing in the future.
namespace {
void checkReading(
    struct bpf_perf_event_value* val,
    struct bpf_perf_event_value* prev,
    int n) {
  for (int i = 0; i < n; i++) {
    EXPECT_GE(val[i].counter, prev[i].counter);
    EXPECT_GE(val[i].enabled, prev[i].enabled);
    EXPECT_GE(val[i].running, prev[i].running);
  }
}
} // namespace

TEST(BPerfEventsGroupTest, RunSystemWide) {
  auto pmu_manager = makePmuDeviceManager();
  auto pmu = pmu_manager->findPmuDeviceByName("generic_hardware");
  auto ev_def = pmu_manager->findEventDef("cycles");
  if (!ev_def) {
    GTEST_SKIP() << "Cannot find event cycles";
  }
  auto ev_conf =
      pmu->makeConf(ev_def->id, EventExtraAttr(), EventValueTransforms());

  auto system = BPerfEventsGroup(EventConfs({ev_conf}), 0);
  struct bpf_perf_event_value val[BPERF_MAX_GROUP_SIZE];
  struct bpf_perf_event_value prev[BPERF_MAX_GROUP_SIZE] = {};
  if (!system.open() || !system.enable()) {
    GTEST_SKIP() << "Skip RunSystemWide test, do we have CAP_PERFMON?";
  }
  for (auto i = 0; i < 10; i++) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    auto n = system.readGlobal(val);
    EXPECT_GT(n, 0);
    checkReading(val, prev, n);
    ::memcpy(prev, val, sizeof(prev));
  }

  std::map<int, std::array<struct bpf_perf_event_value, BPERF_MAX_GROUP_SIZE>>
      perCpuValues;
  auto n = system.readGlobalPerCpu(perCpuValues);
  EXPECT_GT(n, 0);
  EXPECT_EQ(perCpuValues.size(), CpuSet::makeAllOnline().numCpus());
  for (const auto& [cpu, values] : perCpuValues) {
    EXPECT_GE(values[0].counter, 0);
  }
}

TEST(BPerfEventsGroupTest, RunCgroup) {
  auto pmu_manager = makePmuDeviceManager();
  auto pmu = pmu_manager->findPmuDeviceByName("generic_hardware");
  auto cycles_def = pmu_manager->findEventDef("cycles");
  auto instructions_def = pmu_manager->findEventDef("instructions");
  if (!cycles_def || !instructions_def) {
    GTEST_SKIP() << "Cannot find event cycles/instructions";
  }
  auto cycles_conf =
      pmu->makeConf(cycles_def->id, EventExtraAttr(), EventValueTransforms());
  auto instructions_conf = pmu->makeConf(
      instructions_def->id, EventExtraAttr(), EventValueTransforms());
  auto cgrpFdPtr = std::make_shared<FdWrapper>("/sys/fs/cgroup/system.slice/");
  auto cgrp = BPerfEventsGroup(EventConfs({cycles_conf, instructions_conf}), 1);
  struct bpf_perf_event_value val[BPERF_MAX_GROUP_SIZE];
  struct bpf_perf_event_value prev[BPERF_MAX_GROUP_SIZE] = {};

  if (!cgrp.open() || !cgrp.enable()) {
    GTEST_SKIP() << "Skip RunCgroup test, do we have CAP_PERFMON?";
  }

  cgrp.addCgroup(cgrpFdPtr, 1);

  cgrp.disable();
  std::this_thread::sleep_for(std::chrono::milliseconds(10));
  cgrp.enable();
  std::this_thread::sleep_for(std::chrono::milliseconds(10));
  for (auto i = 0; i < 10; i++) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    auto n = cgrp.readCgroup(val, cgrpFdPtr->getInode());
    EXPECT_GT(n, 0);
    checkReading(val, prev, n);
    ::memcpy(prev, val, sizeof(prev));
  }
}

TEST(BPerfEventsGroupTest, MetricConstructor) {
  auto pmu_manager = makePmuDeviceManager();
  auto m = std::make_shared<MetricDesc>(
      "ipc",
      "IPC including user but excluding kernel, and hypervisor.",
      "Intructions-per-Cycle (IPC) including user but excluding kernel, and hypervisor. ",
      std::map<TOptCpuArch, EventRefs>{
          {// We'll use generic events so no need to specify CPU architecture.
           std::nullopt,
           EventRefs{
               EventRef{
                   .nickname = "inst",
                   // Using Linux's kernel generic events.
                   .pmu_type = PmuType::generic_hardware,
                   // The event-name as defined in PMU of generic events.
                   .event_id = "retired_instructions",
                   // Capture user-space only.
                   // See EventExtraAttr for other convenience factory
                   // functions. Or create your own EventExtraAttr.
                   .extra_attr = EventExtraAttr::makeUserOnly()},
               EventRef{
                   .nickname = "cycles",
                   // Using Linux's kernel generic events.
                   .pmu_type = PmuType::generic_hardware,
                   // The event-name as defined in PMU of generic events.
                   .event_id = "cpu_cycles",
                   // Capture user-space only.
                   // See EventExtraAttr for other convenience factory
                   // functions. Or create your own EventExtraAttr.
                   .extra_attr = EventExtraAttr::makeUserOnly()}}}},
      0, // 0 sampling_period is ok because we do not require sampling.
      System::Permissions{}, // No special system permissions required for these
                             // events.
      std::vector<std::string>{} // No post-processing dives
  );

  auto eg = BPerfEventsGroup(*m, *pmu_manager, 0);
  if (!eg.open() || !eg.enable()) {
    GTEST_SKIP() << "Skip RunSystemWide test, do we have CAP_PERFMON?";
  }
  struct bpf_perf_event_value val[BPERF_MAX_GROUP_SIZE];
  struct bpf_perf_event_value prev[BPERF_MAX_GROUP_SIZE] = {};
  for (auto i = 0; i < 10; i++) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    auto n = eg.readGlobal(val);
    EXPECT_GT(n, 0);
    checkReading(val, prev, n);
    ::memcpy(prev, val, sizeof(prev));
  }
}

TEST(BPerfEventsGroupTest, EnableDisable) {
  auto pmu_manager = makePmuDeviceManager();
  auto pmu = pmu_manager->findPmuDeviceByName("generic_hardware");
  auto cycles_def = pmu_manager->findEventDef("cycles");
  auto instructions_def = pmu_manager->findEventDef("instructions");
  if (!cycles_def || !instructions_def) {
    GTEST_SKIP() << "Cannot find event cycles/instructions";
  }
  auto cycles_conf =
      pmu->makeConf(cycles_def->id, EventExtraAttr(), EventValueTransforms());
  auto instructions_conf = pmu->makeConf(
      instructions_def->id, EventExtraAttr(), EventValueTransforms());
  auto eg = BPerfEventsGroup(EventConfs({cycles_conf, instructions_conf}), 0);
  struct bpf_perf_event_value val[BPERF_MAX_GROUP_SIZE] = {};
  struct bpf_perf_event_value prev[BPERF_MAX_GROUP_SIZE] = {};

  if (!eg.open()) {
    GTEST_SKIP() << "Skip RunCgroup test, do we have CAP_PERFMON?";
  }

  EXPECT_TRUE(eg.enable());
  EXPECT_TRUE(eg.enable());
  std::this_thread::sleep_for(std::chrono::milliseconds(10));
  eg.disable();
  eg.readGlobal(prev);
  std::this_thread::sleep_for(std::chrono::milliseconds(10));
  eg.readGlobal(val);

  EXPECT_EQ(prev[0].counter, val[0].counter);
  EXPECT_EQ(prev[0].enabled, val[0].enabled);
  EXPECT_EQ(prev[0].running, val[0].running);
}

TEST(BPerfEventsGroupTest, cgroup_update_level) {
  auto pmu_manager = makePmuDeviceManager();
  auto pmu = pmu_manager->findPmuDeviceByName("generic_hardware");
  auto cycles_def = pmu_manager->findEventDef("cycles");
  auto instructions_def = pmu_manager->findEventDef("instructions");
  if (!cycles_def || !instructions_def) {
    GTEST_SKIP() << "Cannot find event cycles/instructions";
  }
  auto cycles_conf =
      pmu->makeConf(cycles_def->id, EventExtraAttr(), EventValueTransforms());
  auto instructions_conf = pmu->makeConf(
      instructions_def->id, EventExtraAttr(), EventValueTransforms());
  auto cgrpFdPtr = std::make_shared<FdWrapper>("/sys/fs/cgroup/system.slice/");
  auto cgrp = BPerfEventsGroup(EventConfs({cycles_conf, instructions_conf}), 2);

  if (!cgrp.open() || !cgrp.enable()) {
    GTEST_SKIP() << "Skip RunCgroup test, do we have CAP_PERFMON?";
  }

  EXPECT_FALSE(cgrp.addCgroup(cgrpFdPtr, 1))
      << "BPerfEvents should only be able to track cgroup at level 3";
}

namespace {
std::optional<std::pair<std::string, int>> getSelfCgroupV2PathAndLevel() {
  std::ifstream in("/proc/self/cgroup");
  std::string line;
  while (std::getline(in, line)) {
    constexpr std::string_view kPrefix = "0::";
    if (line.rfind(kPrefix, 0) != 0) {
      continue;
    }
    const std::string rel = line.substr(kPrefix.size());
    int level = 0;
    size_t pos = 0;
    while (pos < rel.size()) {
      while (pos < rel.size() && rel[pos] == '/') {
        ++pos;
      }
      if (pos < rel.size()) {
        ++level;
        while (pos < rel.size() && rel[pos] != '/') {
          ++pos;
        }
      }
    }
    if (level <= 0) {
      return std::nullopt;
    }
    return std::make_pair(std::string("/sys/fs/cgroup") + rel, level);
  }
  return std::nullopt;
}
class TestableBPerfEventsGroup : public BPerfEventsGroup {
 public:
  using BPerfEventsGroup::BPerfEventsGroup;

  int readCgroupPerCpu(
      std::map<
          int,
          std::array<struct bpf_perf_event_value, BPERF_MAX_GROUP_SIZE>>&
          output,
      __u64 id) const {
    return readPerCpu(output, cgroup_output_fd_, id);
  }

  bool readCgroupPerCpuNoSync(
      int cpu,
      __u64 id,
      struct bpf_perf_event_value& out) const {
    std::vector<struct bpf_perf_event_value> values(
        static_cast<size_t>(cpu_cnt_) * BPERF_MAX_GROUP_SIZE);
    if (::bpf_map_lookup_elem(cgroup_output_fd_, &id, values.data()) != 0) {
      return false;
    }
    out = values[static_cast<size_t>(cpu) * BPERF_MAX_GROUP_SIZE];
    return true;
  }
};

struct KernelCgroupPerfCounter {
  struct ReadFormat {
    uint64_t value = 0;
    uint64_t timeEnabled = 0;
    uint64_t timeRunning = 0;
  };
  int fd = -1;

  ~KernelCgroupPerfCounter() {
    if (fd >= 0) {
      ::close(fd);
    }
  }

  bool open(uint64_t config, int cgroupFd, int cpu) {
    struct perf_event_attr attr = {};
    attr.size = sizeof(attr);
    attr.type = PERF_TYPE_HARDWARE;
    attr.config = config;
    attr.read_format =
        PERF_FORMAT_TOTAL_TIME_ENABLED | PERF_FORMAT_TOTAL_TIME_RUNNING;
    attr.disabled = 1;
    fd = static_cast<int>(::syscall(
        __NR_perf_event_open, &attr, cgroupFd, cpu, -1, PERF_FLAG_PID_CGROUP));
    return fd >= 0;
  }

  bool enable() const {
    return ::ioctl(fd, PERF_EVENT_IOC_ENABLE, 0) == 0;
  }

  bool read(ReadFormat& out) const {
    return ::read(fd, &out, sizeof(out)) == static_cast<ssize_t>(sizeof(out));
  }
};
} // namespace

TEST(BPerfEventsGroupTest, SameCgroupThreadSwitchAccounting) {
  auto selfCgroup = getSelfCgroupV2PathAndLevel();
  if (!selfCgroup) {
    GTEST_SKIP() << "Cannot determine non-root cgroup v2 path for self";
  }

  auto pmu_manager = makePmuDeviceManager();
  auto pmu = pmu_manager->findPmuDeviceByName("generic_hardware");
  auto instructions_def = pmu_manager->findEventDef("instructions");
  if (!instructions_def) {
    GTEST_SKIP() << "Cannot find event instructions";
  }

  auto instructions_conf = pmu->makeConf(
      instructions_def->id, EventExtraAttr(), EventValueTransforms());

  auto cgrpFdPtr = std::make_shared<FdWrapper>(selfCgroup->first);
  auto cgrp = TestableBPerfEventsGroup(
      EventConfs({instructions_conf}),
      selfCgroup->second,
      /*support_per_thread=*/false);
  if (!cgrp.open() || !cgrp.enable()) {
    GTEST_SKIP() << "Skip SameCgroupThreadSwitchAccounting, need CAP_PERFMON";
  }
  ASSERT_TRUE(cgrp.addCgroup(cgrpFdPtr, selfCgroup->second));

  const int numCpus = static_cast<int>(CpuSet::makeAllOnline().numCpus());
  const int targetCpu = ::sched_getcpu();
  ASSERT_GE(targetCpu, 0);
  // Pin the main thread off targetCpu when possible so syncGlobal_() syscalls
  // do not execute on targetCpu between the reference and BPerf reads.
  if (numCpus >= 2) {
    const int mainCpu = (targetCpu + 1) % numCpus;
    cpu_set_t mainSet;
    CPU_ZERO(&mainSet);
    CPU_SET(mainCpu, &mainSet);
    ASSERT_EQ(::sched_setaffinity(0, sizeof(mainSet), &mainSet), 0);
  }

  // Independent kernel cgroup counter on targetCpu to check BPerf parity.
  KernelCgroupPerfCounter refInsts;
  if (!refInsts.open(PERF_COUNT_HW_INSTRUCTIONS, cgrpFdPtr->fd, targetCpu)) {
    GTEST_SKIP() << "Cannot open PERF_FLAG_PID_CGROUP reference counter";
  }
  ASSERT_TRUE(refInsts.enable());

  // Alternate two same-cgroup threads on targetCpu with futex/cv wakeups, then
  // hold targetCpu in this cgroup so main can inspect cgroup_output before and
  // after syncGlobal_() to verify the fast exit deferred flushes. Run up to
  // 5 short bursts so an unrelated preemption on targetCpu during one burst
  // does not cause flakiness.
  constexpr int kMaxAttempts = 5;
  bool sawDeferredFlush = false;
  uint64_t lastNoSync = 0;
  uint64_t lastFlushedBySync = 0;

  for (int attempt = 0; attempt < kMaxAttempts && !sawDeferredFlush;
       ++attempt) {
    std::mutex mu;
    std::condition_variable cv;
    int turn = 0;
    constexpr int kRounds = 40;
    std::atomic<int> affinityErrors{0};
    std::atomic<bool> workDone{false};
    std::atomic<bool> releaseHolder{false};
    uint64_t sink = 0;

    std::map<int, std::array<struct bpf_perf_event_value, BPERF_MAX_GROUP_SIZE>>
        bperfBefore, bperfAfter;
    KernelCgroupPerfCounter::ReadFormat refBefore = {}, refAfter = {};

    ASSERT_TRUE(refInsts.read(refBefore));
    ASSERT_EQ(cgrp.readCgroupPerCpu(bperfBefore, cgrpFdPtr->getInode()), 1);

    auto worker = [&](int myTurn) {
      cpu_set_t set;
      CPU_ZERO(&set);
      CPU_SET(targetCpu, &set);
      if (::sched_setaffinity(0, sizeof(set), &set) != 0) {
        {
          std::lock_guard<std::mutex> lock(mu);
          affinityErrors.fetch_add(1);
        }
        cv.notify_all();
        return;
      }

      for (int r = 0; r < kRounds; ++r) {
        std::unique_lock<std::mutex> lock(mu);
        cv.wait(lock, [&]() {
          return turn == myTurn || affinityErrors.load() > 0;
        });
        if (affinityErrors.load() > 0) {
          return;
        }
        uint64_t acc = 0;
        for (int i = 0; i < 20000; ++i) {
          acc += static_cast<uint64_t>(i * (r + 1));
        }
        sink += acc;
        turn = 1 - myTurn;
        lock.unlock();
        cv.notify_one();
      }

      if (myTurn == 0) {
        workDone.store(true, std::memory_order_release);
        uint64_t spin = 0;
        while (!releaseHolder.load(std::memory_order_acquire)) {
          ++spin;
        }
        if (spin == 0) {
          sink += 1;
        }
      }
    };

    std::thread t0(worker, 0);
    std::thread t1(worker, 1);
    while (!workDone.load(std::memory_order_acquire) &&
           affinityErrors.load() == 0) {
      std::this_thread::yield();
    }

    struct bpf_perf_event_value noSyncVal = {};
    ASSERT_TRUE(cgrp.readCgroupPerCpuNoSync(
        targetCpu, cgrpFdPtr->getInode(), noSyncVal));
    std::map<int, std::array<struct bpf_perf_event_value, BPERF_MAX_GROUP_SIZE>>
        bperfMid;
    ASSERT_EQ(cgrp.readCgroupPerCpu(bperfMid, cgrpFdPtr->getInode()), 1);

    releaseHolder.store(true, std::memory_order_release);
    t0.join();
    t1.join();

    // Now that both worker threads have exited, targetCpu is quiet in this
    // cgroup so BPerf and the kernel reference counter observe the same window.
    ASSERT_EQ(cgrp.readCgroupPerCpu(bperfAfter, cgrpFdPtr->getInode()), 1);
    ASSERT_TRUE(refInsts.read(refAfter));

    ASSERT_EQ(affinityErrors.load(), 0)
        << "sched_setaffinity failed on target CPU " << targetCpu;
    EXPECT_GT(sink, 0ULL);

    const auto& bBefore = bperfBefore.at(targetCpu)[0];
    const auto& bMid = bperfMid.at(targetCpu)[0];
    const auto& bAfter = bperfAfter.at(targetCpu)[0];
    const uint64_t bperfCounter = bAfter.counter - bBefore.counter;
    const uint64_t bperfEnabled = bAfter.enabled - bBefore.enabled;
    const uint64_t bperfRunning = bAfter.running - bBefore.running;
    lastNoSync = noSyncVal.counter - bBefore.counter;
    lastFlushedBySync = bMid.counter - noSyncVal.counter;

    const uint64_t refCounter = refAfter.value - refBefore.value;
    const uint64_t refEnabled = refAfter.timeEnabled - refBefore.timeEnabled;
    const uint64_t refRunning = refAfter.timeRunning - refBefore.timeRunning;

    EXPECT_GT(bperfCounter, 0ULL);
    EXPECT_GT(refCounter, 0ULL);

    // Enabled time is never multiplexed and must match the kernel cgroup
    // counter on targetCpu.
    const double enabledRatio =
        static_cast<double>(bperfEnabled) / static_cast<double>(refEnabled);
    EXPECT_GT(enabledRatio, 0.85)
        << "bperfEnabled=" << bperfEnabled << ", refEnabled=" << refEnabled;
    EXPECT_LT(enabledRatio, 1.15)
        << "bperfEnabled=" << bperfEnabled << ", refEnabled=" << refEnabled;

    if (bperfRunning == bperfEnabled && refRunning == refEnabled) {
      const double countRatio =
          static_cast<double>(bperfCounter) / static_cast<double>(refCounter);
      EXPECT_GT(countRatio, 0.85)
          << "bperf=" << bperfCounter << ", ref=" << refCounter;
      EXPECT_LT(countRatio, 1.15)
          << "bperf=" << bperfCounter << ", ref=" << refCounter;
    }

    if (lastFlushedBySync > lastNoSync) {
      sawDeferredFlush = true;
    }
  }

  EXPECT_TRUE(sawDeferredFlush)
      << "Expected fast exit to defer counts until syncGlobal_() (last noSync="
      << lastNoSync << ", flushedBySync=" << lastFlushedBySync << ")";
}
