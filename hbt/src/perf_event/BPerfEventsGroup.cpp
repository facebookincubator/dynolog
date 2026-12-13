// Copyright (c) Meta Platforms, Inc. and affiliates.
//
// This source code is licensed under the MIT license found in the
// LICENSE file in the root directory of this source tree.

#include "hbt/src/perf_event/BPerfEventsGroup.h"
#include <bpf/bpf.h>
#include <bpf/libbpf.h>
#include <sys/xattr.h>
#include <unistd.h>
#include <algorithm>
#include <cctype>
#include <memory>
#include <optional>
#include <string_view>
#include "hbt/src/perf_event/bperf_leader_cgroup.skel.h"

namespace facebook::hbt::perf_event {

const static std::string kRegisterLink = "dyno_bperf_register";
const static std::string kUnregisterLink = "dyno_bperf_unregister";
const static std::string kPmuEnableExit = "dyno_bperf_pmu_enable";
const static std::string kContextSwitch = "dyno_bperf_context_switch";
const static std::string kTrigger = "dyno_bperf_trigger";

// Bump whenever the BPF program changes incompatibly, so a new leader replaces
// links pinned by an older one instead of reusing them.
//
// Assumes at most one leader version is pinned on a host at a time: a build
// unaware of the current suffix must never start after a newer build pinned
// its links. The per-thread map pins carry no suffix and always point at the
// latest loaded leader's map, so if two versions coexist, cleaning up the
// older one cannot tell its readers to stop.
constexpr std::string_view kPinVersionSuffix = "v2";

// Joins non-empty parts with "_": <base>[_<pin_name>][_<version>].
static inline std::string makePinPath(
    const std::string& base,
    const std::string& pin_name,
    std::string_view version = kPinVersionSuffix) {
  std::string path = base;
  if (!pin_name.empty()) {
    path += fmt::format("_{}", pin_name);
  }
  if (!version.empty()) {
    path += fmt::format("_{}", version);
  }
  return path;
}

static inline __u32 bpf_link_get_prog_id(int fd) {
  struct bpf_link_info link_info = {
      .id = 0,
  };
  __u32 link_info_len = sizeof(link_info);

  bpf_obj_get_info_by_fd(fd, &link_info, &link_info_len);
  return link_info.prog_id;
}

static inline __u32 bpf_map_get_id(int fd) {
  struct bpf_map_info map_info = {
      .id = 0,
  };
  __u32 map_info_len = sizeof(map_info);

  bpf_obj_get_info_by_fd(fd, &map_info, &map_info_len);
  return map_info.id;
}

static inline std::string bpf_map_get_name(int fd) {
  struct bpf_map_info map_info = {};
  __u32 map_info_len = sizeof(map_info);

  if (bpf_obj_get_info_by_fd(fd, &map_info, &map_info_len) != 0) {
    return "";
  }
  return std::string(map_info.name);
}

// Given a bpf_link fd, find the map fd by name from the associated program
static int bpf_link_get_map_fd_by_name(int link_fd, const std::string& name) {
  int prog_fd = -1;
  int result = -1;

  // Get the program ID from the link
  __u32 prog_id = bpf_link_get_prog_id(link_fd);
  if (prog_id == 0) {
    goto error;
  }

  // Get the program fd from the program ID
  prog_fd = ::bpf_prog_get_fd_by_id(prog_id);
  if (prog_fd < 0) {
    goto error;
  }

  {
    // Get the number of maps from the program
    struct bpf_prog_info prog_info = {};
    __u32 prog_info_len = sizeof(prog_info);
    if (::bpf_obj_get_info_by_fd(prog_fd, &prog_info, &prog_info_len) != 0) {
      goto error;
    }

    __u32 nr_map_ids = prog_info.nr_map_ids;
    if (nr_map_ids == 0) {
      goto error;
    }

    // Get all map IDs from the program
    std::vector<__u32> map_ids(nr_map_ids);
    prog_info = {};
    prog_info.nr_map_ids = nr_map_ids;
    prog_info.map_ids = reinterpret_cast<__u64>(map_ids.data());
    prog_info_len = sizeof(prog_info);

    if (::bpf_obj_get_info_by_fd(prog_fd, &prog_info, &prog_info_len) != 0) {
      goto error;
    }

    // Find the map with the matching name
    for (__u32 map_id : map_ids) {
      int map_fd = ::bpf_map_get_fd_by_id(map_id);
      if (map_fd < 0) {
        continue;
      }

      std::string map_name = bpf_map_get_name(map_fd);
      if (map_name == name) {
        result = map_fd;
        goto done;
      }
      ::close(map_fd);
    }
  }

error:
done:
  if (prog_fd >= 0) {
    ::close(prog_fd);
  }
  return result;
}

/// name: Path of ebpf map
BPerfEventsGroup::BPerfEventsGroup(
    const EventConfs& confs,
    int cgroup_update_level,
    bool support_per_thread,
    const std::string& pin_name,
    const std::filesystem::path& bpf_pinned_map_dir,
    bool pin_links)
    : confs_(confs),
      cgroup_update_level_(cgroup_update_level),
      per_thread_(support_per_thread),
      pin_links_(pin_links),
      pin_name_(pin_name),
      bpf_pinned_map_dir_(bpf_pinned_map_dir) {
  if (!pin_links_) {
    cleanupLinks();
  }
  for (const auto& conf : confs_) {
    struct perf_event_attr attr = {
        .type = conf.configs.type,
        .size = sizeof(attr),
        .config = conf.configs.config,
        .read_format =
            PERF_FORMAT_TOTAL_TIME_ENABLED | PERF_FORMAT_TOTAL_TIME_RUNNING,
        .config1 = conf.configs.config1,
        .config2 = conf.configs.config2};
    attrs_.push_back(attr);
  }
  cpu_cnt_ = ::libbpf_num_possible_cpus();
  from_pinned_ = restoreFromLinks();
  HBT_LOG_INFO() << "Restored bpf links: " << from_pinned_;
}

BPerfEventsGroup::BPerfEventsGroup(
    const MetricDesc& metric,
    const PmuDeviceManager& pmu_manager,
    int cgroup_update_level,
    bool support_per_thread,
    const std::string& pin_name,
    const std::filesystem::path& bpf_pinned_map_dir,
    bool pin_links)
    : BPerfEventsGroup(
          metric.makeNoCpuTopologyConfs(pmu_manager),
          cgroup_update_level,
          support_per_thread,
          pin_name,
          bpf_pinned_map_dir,
          pin_links) {}
inline ino_t mapFdWrapperPtrIntoInode(
    const std::shared_ptr<FdWrapper>& fd_wrapper) {
  if (fd_wrapper == nullptr) {
    return static_cast<ino_t>(0);
  }
  return fd_wrapper->getInode();
}

BPerfEventsGroup::~BPerfEventsGroup() {
  this->close();
}

size_t BPerfEventsGroup::getNumEvents() const {
  return attrs_.size();
}

bool BPerfEventsGroup::addCgroup(
    std::shared_ptr<hbt::FdWrapper> fd,
    int cgroup_update_level) {
  if (cgroup_update_level_ > 0 && cgroup_update_level != cgroup_update_level_) {
    HBT_LOG_ERROR() << "BPerfEventsGroup will only track cgroups at level "
                    << cgroup_update_level_
                    << ", but addCgroup() ask to add a cgroup at level "
                    << cgroup_update_level;
    return false;
  }
  auto id = fd->getInode();
  if (cgroup_fds_.contains(id)) {
    HBT_LOG_WARNING() << "Cgroup " << id << " is already being monitored";
    return false;
  }
  std::vector<bpf_perf_event_value> val(
      (size_t)cpu_cnt_ * BPERF_MAX_GROUP_SIZE, (struct bpf_perf_event_value){});
  auto err = ::bpf_map_update_elem(cgroup_output_fd_, &id, val.data(), BPF_ANY);
  if (err) {
    HBT_LOG_ERROR() << "Failed to initlize map elem: " << err;
    return false;
  }

  cgroup_fds_.insert({id, std::move(fd)});
  invalidateCgroupCache();
  return true;
}

bool BPerfEventsGroup::removeCgroup(__u64 id) {
  if (!cgroup_fds_.contains(id)) {
    HBT_LOG_WARNING() << "Cgroup " << id << " is not being tracked";
    return false;
  }
  auto err = ::bpf_map_delete_elem(cgroup_output_fd_, &id);
  if (err) {
    HBT_LOG_ERROR() << "Failed to delete cgroup: " << err;
    return false;
  }

  cgroup_fds_.erase(id);
  return true;
}

void BPerfEventsGroup::invalidateCgroupCache() {
  if (enabled_) {
    skel_->bss->cur_cgroup_cache_version += 1;
  }
}

bool BPerfEventsGroup::disable() {
  if (!enabled_ || from_pinned_) {
    return false;
  }
  syncGlobal_();
  if (::bpf_link__destroy(leader_link_) != 0) {
    HBT_LOG_WARNING() << "Failed to destroy leader link";
  }
  leader_link_ = nullptr;
  for (auto& fd : pe_fds_) {
    ::ioctl(fd, PERF_EVENT_IOC_DISABLE, 0);
  }
  enabled_ = false;
  return true;
}

bool BPerfEventsGroup::open() {
  if (opened_) {
    HBT_LOG_WARNING() << "BPerfEventsGroup is already opened";
    return true;
  }
  HBT_LOG_INFO() << "Loading leader program.";
  int err = reloadSkel_();
  if (err < 0) {
    HBT_LOG_ERROR() << "Failed to load leader program.";
    return false;
  }
  HBT_DCHECK(global_output_fd_ >= 0);
  HBT_DCHECK(cgroup_output_fd_ >= 0);
  opened_ = true;
  return true;
}

void BPerfEventsGroup::close() {
  for (auto& fd : pe_fds_) {
    ::close(fd);
    fd = -1;
  }
  ::bpf_link__destroy(leader_link_);
  leader_link_ = nullptr;
  ::bperf_leader_cgroup__destroy(skel_);
  skel_ = nullptr;
  opened_ = false;
}

bool BPerfEventsGroup::isOpen() const {
  return opened_;
}

[[nodiscard]] bool BPerfEventsGroup::enable(bool reset) {
  HBT_ARG_CHECK_EQ(reset, false)
      << "BPerfEventsGroup does not support resetting counters";
  if (enabled_) {
    HBT_LOG_WARNING() << "BPerfEventsGroup is already enabled.";
    return true;
  }
  for (auto& fd : pe_fds_) {
    ::ioctl(fd, PERF_EVENT_IOC_ENABLE, 0);
  }

  leader_link_ = ::bpf_program__attach(skel_->progs.bperf_on_sched_switch);
  if (!leader_link_) {
    HBT_LOG_WARNING()
        << "Failed to attach leader prog to ctx switch tracepoint";
    return false;
  }
  if (pin_links_) {
    if (!pinLinks()) {
      HBT_LOG_WARNING() << "Failed to pin bpf links";
    }
  }
  // set proper offset_
  ::memset(offsets_, 0, sizeof(offsets_));
  enabled_ = true;
  readGlobal(offsets_, true);
  return true;
}

// trigger the BPF program on a given CPU, so that value the counter is
// saved to the output maps
int BPerfEventsGroup::syncCpu_(__u32 cpu, int leader_fd) {
  DECLARE_LIBBPF_OPTS(
      bpf_test_run_opts,
      opts,
      .ctx_in = nullptr,
      .ctx_size_in = 0,
      .retval = 0,
      .flags = BPF_F_TEST_RUN_ON_CPU,
      .cpu = cpu, );
  return ::bpf_prog_test_run_opts(leader_fd, &opts);
}

void BPerfEventsGroup::syncGlobal_() const {
  const std::lock_guard<std::mutex> lock(sync_mutex_);
  int err;

  for (int cpu = 0; cpu < cpu_cnt_; cpu++) {
    err = syncCpu_(cpu, trigger_prog_fd_);

    if (err) {
      HBT_LOG_WARNING() << "Failed to sync event on cpu " << cpu;
    }
  }
}

[[nodiscard]] int BPerfEventsGroup::reloadSkel_() {
  skel_ = bperf_leader_cgroup__open();
  int event_cnt = confs_.size();
  int err;

  if (skel_ == nullptr) {
    HBT_LOG_ERROR() << "Failed to open skeleton.";
    return -1;
  }

  ::bpf_map__set_max_entries(skel_->maps.events, cpu_cnt_ * event_cnt);

  per_thread_data_size_ = sizeof(struct bperf_thread_data) +
      sizeof(struct bperf_perf_event_data) * event_cnt;
  /* roundup to 64 byte aligned */
  per_thread_data_size_ = bperf_roundup(per_thread_data_size_, 64);
  ::bpf_map__set_value_size(skel_->maps.per_thread_data, per_thread_data_size_);

  skel_->bss->cpu_cnt = cpu_cnt_;
  skel_->rodata->event_cnt = event_cnt;
  skel_->rodata->task_counting_enabled = per_thread_ ? 1 : 0;
  skel_->bss->cgroup_update_level = cgroup_update_level_;

  if (!per_thread_) {
    bpf_program__set_autoload(skel_->progs.bperf_register_thread, false);
    bpf_program__set_autoload(skel_->progs.bperf_unregister_thread, false);
    bpf_program__set_autoload(skel_->progs.bperf_pmu_enable_exit, false);
    bpf_program__set_autoload(skel_->progs.find_perf_events, false);
    bpf_map__set_autocreate(skel_->maps.per_thread_data, false);
    bpf_map__set_autocreate(skel_->maps.per_thread_idx, false);
  }
  if (err = bperf_leader_cgroup__load(skel_); err) {
    HBT_LOG_ERROR() << "Failed to load skeleton.";
    return err;
  }

  trigger_prog_fd_ = ::bpf_program__fd(skel_->progs.bperf_read_trigger);
  global_output_fd_ = ::bpf_map__fd(skel_->maps.global_output);
  cgroup_output_fd_ = ::bpf_map__fd(skel_->maps.cgroup_output);

  err = loadPerfEvent_(skel_);
  if (err != 0) {
    HBT_LOG_ERROR() << "Failed to load perf events";
  }

  if (per_thread_) {
    preparePerThreadBPerf_(skel_);
  }

  return 0;
}

int BPerfEventsGroup::pinThreadMaps_(bperf_leader_cgroup* skel) {
  int err, map_fd;
  auto path = bpf_pinned_map_dir_ / perThreadIndexMapFileName(pin_name_);

  map_fd = ::bpf_map__fd(skel->maps.per_thread_idx);
  ::unlink(path.c_str());
  if (err = ::bpf_obj_pin(map_fd, path.c_str()); err) {
    HBT_LOG_WARNING() << "Someone pinned the map at " << path << ". "
                      << "Error: " << toErrorCode(-err).message();
    return -1;
  }
  if (err = ::chmod(
          path.c_str(),
          S_IRUSR | S_IWUSR | S_IRGRP | S_IWGRP | S_IROTH | S_IWOTH);
      err) {
    HBT_LOG_WARNING() << "Failed to chmod the map at " << path << ". ";
  }

  path = bpf_pinned_map_dir_ / perThreadArrayMapFileName(pin_name_);
  map_fd = ::bpf_map__fd(skel->maps.per_thread_data);
  ::unlink(path.c_str());
  if (err = ::bpf_obj_pin(map_fd, path.c_str()); err) {
    HBT_LOG_WARNING() << "Someone pinned the map at " << path << ". "
                      << "Error: " << toErrorCode(-err).message();
    return -1;
  }
  if (err = ::chmod(
          path.c_str(),
          S_IRUSR | S_IWUSR | S_IRGRP | S_IWGRP | S_IROTH | S_IWOTH);
      err) {
    HBT_LOG_WARNING() << "Failed to chmod the map at " << path << ". ";
  }
  return 0;
}

int BPerfEventsGroup::preparePerThreadBPerf_(bperf_leader_cgroup* skel) {
  char buf[per_thread_data_size_];
  struct bperf_thread_metadata* metadata = (struct bperf_thread_metadata*)buf;
  int err, fd;
  int zero = 0;

  static_assert(
      sizeof(struct bperf_thread_metadata) <= sizeof(struct bperf_thread_data));
  err = lookupPerfEvent_(skel);
  if (err) {
    HBT_LOG_ERROR() << "Failed to lookup perf events";
    return err;
  }

  err = pinThreadMaps_(skel);
  if (err != 0) {
    HBT_LOG_ERROR() << "Failed to pin maps for per thread monitoring";
    return err;
  }

  fd = ::bpf_map__fd(skel->maps.per_thread_data);
  skel->bss->per_thread_data_id = bpf_map_get_id(fd);

  register_thread_link_ =
      ::bpf_program__attach(skel->progs.bperf_register_thread);
  if (!register_thread_link_) {
    HBT_LOG_ERROR() << "Failed to attach register_per_thread";
    return -1;
  }

  unregister_thread_link_ =
      ::bpf_program__attach(skel->progs.bperf_unregister_thread);
  if (!unregister_thread_link_) {
    HBT_LOG_ERROR() << "Failed to attach trace_bpf_mmap_close";
    goto error_out;
  }

  /* Initialize idx_list */
  for (int i = 0; i <= BPERF_MAX_THREAD_READER; i++) {
    skel->bss->idx_list[i] = i;
  }

  /* Use the first element of array per_thread_data for meta data */
  skel->bss->idx_list_first_free = 1;
  memset(metadata, 0, per_thread_data_size_);
  err = ::bpf_map__lookup_elem(
      skel->maps.per_thread_data,
      &zero,
      sizeof(zero),
      metadata,
      per_thread_data_size_,
      0);
  if (err) {
    goto error_out;
  }

  metadata->metadata_size = sizeof(struct bperf_thread_metadata);
  metadata->thread_data_size = sizeof(struct bperf_thread_data);
  metadata->event_data_size = sizeof(struct bperf_perf_event_data);
  metadata->event_cnt = skel->rodata->event_cnt;
  metadata->flags = bperf_flags_set_enabled(metadata->flags);

  err = ::bpf_map__update_elem(
      skel->maps.per_thread_data,
      &zero,
      sizeof(zero),
      metadata,
      per_thread_data_size_,
      BPF_ANY);
  if (err) {
    goto error_out;
  }

  pmu_enable_exit_link_ =
      ::bpf_program__attach(skel->progs.bperf_pmu_enable_exit);
  if (!pmu_enable_exit_link_) {
    HBT_LOG_ERROR() << "Failed to attach bperf_pmu_enable_exit";
    goto error_out;
  }

  return 0;

error_out:
  ::bpf_link__destroy(register_thread_link_);
  register_thread_link_ = nullptr;
  ::bpf_link__destroy(unregister_thread_link_);
  unregister_thread_link_ = nullptr;
  ::bpf_link__destroy(pmu_enable_exit_link_);
  pmu_enable_exit_link_ = nullptr;
  return -1;
}

[[nodiscard]] int BPerfEventsGroup::loadPerfEvent_(
    struct bperf_leader_cgroup* skel) {
  int err = 0, e;

  for (e = 0; e < attrs_.size(); e++) {
    for (int cpu = 0; cpu < cpu_cnt_; cpu++) {
      int group_fd = e == 0 ? -1 : pe_fds_[cpu];
      int key = e * cpu_cnt_ + cpu;
      auto fd = static_cast<int>(::syscall(
          __NR_perf_event_open, &attrs_[e], -1 /* pid */, cpu, group_fd, 0));
      if (fd < 0) {
        err = -1;
        continue;
      }
      if (::bpf_map_update_elem(
              ::bpf_map__fd(skel->maps.events), &key, &fd, BPF_ANY) != 0) {
        err = -1;
      }
      pe_fds_.push_back(fd);
    }
  }
  return err;
}

std::vector<struct bpf_perf_event_value> BPerfEventsGroup::readFromBpf_(
    int fd,
    __u64 id) const {
  std::vector<struct bpf_perf_event_value> values(
      (size_t)cpu_cnt_ * BPERF_MAX_GROUP_SIZE);
  if (!enabled_) {
    return {};
  }

  syncGlobal_();
  if (int ret = ::bpf_map_lookup_elem(fd, &id, values.data()); ret) {
    HBT_LOG_ERROR() << "cannot look up key " << id
                    << " from output map. Return value: " << ret;
    return {};
  }

  return values;
}

int BPerfEventsGroup::read(
    struct bpf_perf_event_value* output,
    int fd,
    __u64 id,
    bool skip_offset) const {
  auto event_cnt = confs_.size();

  auto values = readFromBpf_(fd, id);

  if (values.empty()) {
    return -1;
  }

  ::memset(output, 0, sizeof(*output) * BPERF_MAX_GROUP_SIZE);

  for (size_t e = 0; e < event_cnt; e++) {
    for (int c = 0; c < cpu_cnt_; c++) {
      int idx = c * BPERF_MAX_GROUP_SIZE + e;
      output[e].counter += values[idx].counter;
      output[e].enabled += values[idx].enabled;
      output[e].running += values[idx].running;
    }
    if (!skip_offset) {
      output[e].counter -= offsets_[e].counter;
      output[e].enabled -= offsets_[e].enabled;
      output[e].running -= offsets_[e].running;
    }
  }
  return event_cnt;
}

int BPerfEventsGroup::readPerCpu(
    std::map<
        int,
        std::array<struct bpf_perf_event_value, BPERF_MAX_GROUP_SIZE>>& output,
    int fd,
    __u64 id) const {
  auto event_cnt = confs_.size();

  auto values = readFromBpf_(fd, id);

  if (values.empty()) {
    HBT_LOG_ERROR() << "readPerCpu: cannot look up key " << id
                    << " from output map";
    return -1;
  }

  for (size_t e = 0; e < event_cnt; e++) {
    for (int c = 0; c < cpu_cnt_; c++) {
      int idx = c * BPERF_MAX_GROUP_SIZE + e;
      output[c][e].counter = values[idx].counter;
      output[c][e].enabled = values[idx].enabled;
      output[c][e].running = values[idx].running;
    }
  }

  return event_cnt;
}

int BPerfEventsGroup::readGlobal(
    struct bpf_perf_event_value* output,
    bool skip_offset) const {
  return read(output, global_output_fd_, 0, skip_offset);
}

bool BPerfEventsGroup::readGlobal(ReadValues& rv, bool skip_offset) const {
  const auto num_events = rv.getNumEvents();
  HBT_ARG_CHECK_EQ(confs_.size(), rv.getNumEvents());

  struct bpf_perf_event_value values[BPERF_MAX_GROUP_SIZE];
  if (readGlobal(values, skip_offset) == num_events) {
    toReadValues(rv, values);
    return true;
  } else {
    return false;
  }
}

int BPerfEventsGroup::readGlobalPerCpu(
    std::
        map<int, std::array<struct bpf_perf_event_value, BPERF_MAX_GROUP_SIZE>>&
            output) const {
  return readPerCpu(output, global_output_fd_, 0);
}

bool BPerfEventsGroup::readGlobalPerCpu(std::map<int, ReadValues>& rv) const {
  std::map<int, std::array<struct bpf_perf_event_value, BPERF_MAX_GROUP_SIZE>>
      output;
  int numEvents = readGlobalPerCpu(output);
  for (auto& [cpu, values] : output) {
    rv.insert({cpu, ReadValues(numEvents)});
    toReadValues(rv.at(cpu), values.data());
  }
  return numEvents > 0;
}

int BPerfEventsGroup::readCgroup(struct bpf_perf_event_value* output, __u64 id)
    const {
  return read(output, cgroup_output_fd_, id, true /* skip_offset */);
}

bool BPerfEventsGroup::readCgroup(ReadValues& rv, __u64 id) const {
  const auto num_events = rv.getNumEvents();
  HBT_ARG_CHECK_EQ(confs_.size(), rv.getNumEvents());

  struct bpf_perf_event_value values[BPERF_MAX_GROUP_SIZE];
  if (readCgroup(values, id) == num_events) {
    toReadValues(rv, values);
    return true;
  } else {
    return false;
  }
}

EventConfs BPerfEventsGroup::getEventConfs() const {
  return confs_;
}

void BPerfEventsGroup::toReadValues(
    ReadValues& rv,
    struct bpf_perf_event_value* values) {
  // BPerf does not really create groups in the sense perf_event does.
  // There is no simultaneous enable and disable of events, therefore,
  // the enabled (and running) time of events in the same group may be
  // slightly different (usually by a few nanoseconds).
  // We abstract this detail by averaging the times for all events
  // in the group, providing a close enough approximation.
  const auto num_events = rv.getNumEvents();
  uint64_t sum_time_enabled = 0;
  uint64_t sum_time_running = 0;

  for (auto e = 0; e < num_events; e++) {
    // 64 bits unsigned value will not overflow in several years.
    sum_time_enabled += values[e].enabled;
    sum_time_running += values[e].running;

    rv.t->count[e] = values[e].counter;
  }
  // Integer round-up division to get the average time enabled/running.
  rv.t->time_enabled = (sum_time_enabled + num_events - 1) / num_events;
  rv.t->time_running = (sum_time_running + num_events - 1) / num_events;
}

int BPerfEventsGroup::lookupPerfEvent_(struct bperf_leader_cgroup* skel) {
  LIBBPF_OPTS(bpf_iter_attach_opts, opts);
  union bpf_iter_link_info linfo;
  struct bpf_link* link;
  int iter_fd;
  char buf[128];
  int e, err;

  for (e = 0; e < attrs_.size(); e++) {
    for (int cpu = 0; cpu < cpu_cnt_; cpu++) {
      int key = e * cpu_cnt_ + cpu;
      int fd = pe_fds_[key];

      err = ::bpf_map_update_elem(
          ::bpf_map__fd(skel->maps.event_fd_to_idx), &fd, &key, BPF_ANY);
      if (err) {
        return err;
      }
    }
  }

  memset(&linfo, 0, sizeof(linfo));
  linfo.task.pid = getpid();
  opts.link_info = &linfo;
  opts.link_info_len = sizeof(linfo);

  skel->bss->leader_pid = linfo.task.pid;

  link = bpf_program__attach_iter(skel->progs.find_perf_events, &opts);
  if (!link) {
    return -1;
  }

  iter_fd = bpf_iter_create(bpf_link__fd(link));
  if (iter_fd < 0) {
    err = -1;
    goto out;
  }
  err = ::read(iter_fd, buf, sizeof(buf));

out:
  ::close(iter_fd);
  ::bpf_link__destroy(link);
  return err;
}

bool BPerfEventsGroup::pinLinks() {
  if (!register_thread_link_ || !unregister_thread_link_ ||
      !pmu_enable_exit_link_ || !leader_link_ || trigger_prog_fd_ < 0) {
    HBT_LOG_ERROR() << "thread-level BPerf progs have not been attached yet";
    return false;
  }
  if (bpf_link__pin(
          register_thread_link_,
          (bpf_pinned_map_dir_ / makePinPath(kRegisterLink, pin_name_))
              .c_str()) != 0) {
    HBT_LOG_ERROR() << "failed to pin bpf link "
                    << bpf_pinned_map_dir_ /
            makePinPath(kRegisterLink, pin_name_);
    goto error;
  }
  if (bpf_link__pin(
          unregister_thread_link_,
          (bpf_pinned_map_dir_ / makePinPath(kUnregisterLink, pin_name_))
              .c_str()) != 0) {
    HBT_LOG_ERROR() << "failed to pin bpf link "
                    << bpf_pinned_map_dir_ /
            makePinPath(kUnregisterLink, pin_name_);
    goto error;
  }
  if (bpf_link__pin(
          pmu_enable_exit_link_,
          (bpf_pinned_map_dir_ / makePinPath(kPmuEnableExit, pin_name_))
              .c_str()) != 0) {
    HBT_LOG_ERROR() << "failed to pin bpf link "
                    << bpf_pinned_map_dir_ /
            makePinPath(kPmuEnableExit, pin_name_);
    goto error;
  }
  if (bpf_link__pin(
          leader_link_,
          (bpf_pinned_map_dir_ / makePinPath(kContextSwitch, pin_name_))
              .c_str()) != 0) {
    HBT_LOG_ERROR() << "failed to pin bpf link "
                    << bpf_pinned_map_dir_ /
            makePinPath(kContextSwitch, pin_name_);
    goto error;
  }
  if (bpf_obj_pin(
          trigger_prog_fd_,
          (bpf_pinned_map_dir_ / makePinPath(kTrigger, pin_name_)).c_str()) !=
      0) {
    HBT_LOG_ERROR() << "failed to pin bpf prog "
                    << bpf_pinned_map_dir_ / makePinPath(kTrigger, pin_name_);
    goto error;
  }
  return true;

error:
  cleanupLinks();
  return false;
}

void BPerfEventsGroup::cleanupLinks() {
  // stop register/unregister first to prevent new readers and
  // avoid other modifiers of the bpf map
  if (register_thread_link_) {
    bpf_link__unpin(register_thread_link_);
    register_thread_link_ = nullptr;
  }
  if (unregister_thread_link_) {
    bpf_link__unpin(unregister_thread_link_);
    unregister_thread_link_ = nullptr;
  }

  disablePerThreadMetadata(pin_name_, bpf_pinned_map_dir_);

  if (pmu_enable_exit_link_) {
    bpf_link__unpin(pmu_enable_exit_link_);
    pmu_enable_exit_link_ = nullptr;
  }
  if (leader_link_) {
    bpf_link__unpin(leader_link_);
    leader_link_ = nullptr;
  }

  cleanupPinnedLinks(pin_name_, bpf_pinned_map_dir_);
  this->close();
}

void BPerfEventsGroup::disablePerThreadMetadata(
    const std::string& pin_name,
    const std::filesystem::path& bpf_pinned_map_dir) {
  auto path = bpf_pinned_map_dir / perThreadArrayMapFileName(pin_name);
  int map_fd = ::bpf_obj_get(path.c_str());
  if (map_fd < 0) {
    return;
  }
  int zero = 0;
  char buf[BPERF_MAX_THREAD_DATA_SIZE] = {};
  auto* metadata = reinterpret_cast<struct bperf_thread_metadata*>(buf);
  if (::bpf_map_lookup_elem(map_fd, &zero, buf) == 0) {
    metadata->flags = bperf_flags_clear_enabled(metadata->flags);
    if (::bpf_map_update_elem(map_fd, &zero, buf, BPF_ANY)) {
      HBT_LOG_WARNING() << "failed to disable per-thread metadata";
    }
  }
  ::close(map_fd);
}

static void cleanupPinnedLinksWithSuffix(
    const std::string& pin_name,
    const std::filesystem::path& bpf_pinned_map_dir,
    std::string_view suffix) {
  // unlink register/unregister first to prevent new readers and
  // avoid other modifiers of the bpf map
  ::unlink((bpf_pinned_map_dir / makePinPath(kRegisterLink, pin_name, suffix))
               .c_str());
  ::unlink((bpf_pinned_map_dir / makePinPath(kUnregisterLink, pin_name, suffix))
               .c_str());

  // Relies on the single-version assumption (see kPinVersionSuffix): the
  // unsuffixed per-thread map pin belongs to the leader being cleaned up.
  BPerfEventsGroup::disablePerThreadMetadata(pin_name, bpf_pinned_map_dir);

  ::unlink((bpf_pinned_map_dir / makePinPath(kPmuEnableExit, pin_name, suffix))
               .c_str());
  ::unlink((bpf_pinned_map_dir / makePinPath(kContextSwitch, pin_name, suffix))
               .c_str());
  ::unlink(
      (bpf_pinned_map_dir / makePinPath(kTrigger, pin_name, suffix)).c_str());
}

static bool isVersion(std::string_view version) {
  return version.size() > 1 && version.starts_with("v") &&
      std::all_of(version.begin() + 1, version.end(), [](unsigned char c) {
           return std::isdigit(c);
         });
}

// Version of the pinned leader link: "" for links pinned before versioning
// was added, "v<N>" otherwise, or nullopt if none is pinned.
// Relies on the single-version assumption (see kPinVersionSuffix).
static std::optional<std::string> getPinnedVersionSuffix(
    const std::string& pin_name,
    const std::filesystem::path& bpf_pinned_map_dir) {
  const auto prefix = makePinPath(kContextSwitch, pin_name, "");
  std::error_code ec;
  for (auto it = std::filesystem::directory_iterator(bpf_pinned_map_dir, ec);
       !ec && it != std::filesystem::directory_iterator();
       it.increment(ec)) {
    const auto name = it->path().filename().string();
    if (name == prefix) {
      return std::string();
    }
    if (!name.starts_with(prefix + "_")) {
      continue;
    }
    const auto version = std::string_view(name).substr(prefix.size() + 1);
    if (isVersion(version)) {
      return std::string(version);
    }
  }
  if (ec && ec != std::errc::no_such_file_or_directory) {
    HBT_LOG_ERROR() << "failed to scan " << bpf_pinned_map_dir
                    << " for pinned bperf links: " << ec.message();
  }
  return std::nullopt;
}

// Removes the pinned links of whichever version is pinned. Falls back to the
// current version so partially pinned links without a leader are removed too.
void BPerfEventsGroup::cleanupPinnedLinks(
    const std::string& pin_name,
    const std::filesystem::path& bpf_pinned_map_dir) {
  const auto suffix = getPinnedVersionSuffix(pin_name, bpf_pinned_map_dir)
                          .value_or(std::string(kPinVersionSuffix));
  HBT_LOG_INFO() << "cleaning up bperf links pinned with version suffix '"
                 << suffix << "'";
  cleanupPinnedLinksWithSuffix(pin_name, bpf_pinned_map_dir, suffix);
}

bool BPerfEventsGroup::shouldRecreateLinks() {
  const auto suffix = getPinnedVersionSuffix(pin_name_, bpf_pinned_map_dir_);
  return suffix.has_value() && *suffix != kPinVersionSuffix;
}

bool BPerfEventsGroup::restoreFromLinks() {
  int leader_link_fd = -1;
  if (register_thread_link_ || unregister_thread_link_ ||
      pmu_enable_exit_link_ || leader_link_ || trigger_prog_fd_ >= 0) {
    HBT_LOG_ERROR() << "links are already created";
    return false;
  }
  if (shouldRecreateLinks()) {
    HBT_LOG_INFO() << "found bperf links pinned by another version, expected '"
                   << kPinVersionSuffix << "'. Recreating links";
    goto error;
  }
  register_thread_link_ = bpf_link__open(
      (bpf_pinned_map_dir_ / makePinPath(kRegisterLink, pin_name_)).c_str());
  if (!register_thread_link_) {
    HBT_LOG_ERROR() << "failed to open bpf register_thread_link_";
    goto error;
  }
  unregister_thread_link_ = bpf_link__open(
      (bpf_pinned_map_dir_ / makePinPath(kUnregisterLink, pin_name_)).c_str());
  if (!unregister_thread_link_) {
    HBT_LOG_ERROR() << "failed to open bpf unregister_thread_link_";
    goto error;
  }
  pmu_enable_exit_link_ = bpf_link__open(
      (bpf_pinned_map_dir_ / makePinPath(kPmuEnableExit, pin_name_)).c_str());
  if (!pmu_enable_exit_link_) {
    HBT_LOG_ERROR() << "failed to open bpf pmu_enable_exit_link_";
    goto error;
  }
  leader_link_ = bpf_link__open(
      (bpf_pinned_map_dir_ / makePinPath(kContextSwitch, pin_name_)).c_str());
  if (!leader_link_) {
    HBT_LOG_ERROR() << "failed to open bpf leader_link_";
    goto error;
  }
  trigger_prog_fd_ = bpf_obj_get(
      (bpf_pinned_map_dir_ / makePinPath(kTrigger, pin_name_)).c_str());
  if (trigger_prog_fd_ < 0) {
    HBT_LOG_ERROR() << "failed to open bpf trigger_prog_fd_";
    goto error;
  }

  leader_link_fd = bpf_link__fd(leader_link_);
  if (leader_link_fd < 0) {
    HBT_LOG_ERROR() << "failed to get leader link fd";
    goto error;
  }

  global_output_fd_ =
      bpf_link_get_map_fd_by_name(leader_link_fd, "global_output");
  if (global_output_fd_ < 0) {
    HBT_LOG_ERROR() << "failed to find global_output map from leader link";
    goto error;
  }

  cgroup_output_fd_ =
      bpf_link_get_map_fd_by_name(leader_link_fd, "cgroup_output");
  if (cgroup_output_fd_ < 0) {
    HBT_LOG_ERROR() << "failed to find cgroup_output map from leader link";
    goto error;
  }

  per_thread_data_size_ = sizeof(struct bperf_thread_data) +
      sizeof(struct bperf_perf_event_data) * confs_.size();
  /* roundup to 64 byte aligned */
  per_thread_data_size_ = bperf_roundup(per_thread_data_size_, 64);

  opened_ = true;
  enabled_ = true;

  ::close(leader_link_fd);

  return true;

error:

  ::close(leader_link_fd);

  opened_ = false;
  enabled_ = false;
  ::close(global_output_fd_);
  global_output_fd_ = -1;
  ::close(cgroup_output_fd_);
  cgroup_output_fd_ = -1;
  pe_fds_.clear();
  ::close(trigger_prog_fd_);
  trigger_prog_fd_ = -1;
  bpf_link__destroy(leader_link_);
  leader_link_ = nullptr;
  bpf_link__destroy(register_thread_link_);
  register_thread_link_ = nullptr;
  bpf_link__destroy(unregister_thread_link_);
  unregister_thread_link_ = nullptr;
  bpf_link__destroy(pmu_enable_exit_link_);
  pmu_enable_exit_link_ = nullptr;

  // Stale-version or partial pins would make pinLinks() fail with EEXIST and
  // keep the old leader attached, so drop every pinned version before reload.
  if (pin_links_) {
    cleanupPinnedLinks(pin_name_, bpf_pinned_map_dir_);
  }

  return false;
}

} // namespace facebook::hbt::perf_event
