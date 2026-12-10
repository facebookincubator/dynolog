/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include "dynolog/src/gpumon/amd/AmdSmiWrapper.h"

#include <glog/logging.h>
#include <gtest/gtest.h>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include "dynolog/src/gpumon/amd/AmdSmiErrorLogging.h"

using namespace ::dynolog::gpumon;

TEST(AmdSmiWrapperTest, notInitializedByDefault) {
  const AmdSmiWrapper wrapper;
  EXPECT_FALSE(wrapper.isInitialized());
}

TEST(AmdSmiWrapperTest, getMetricsThrowsBeforeInit) {
  const AmdSmiWrapper wrapper;
  EXPECT_THROW(wrapper.getMetrics(), std::runtime_error);
}

// Two consecutive 1s samples from a busy MI300X whose pcie_bandwidth_inst
// read the 18 Mb/s idle floor at the later sample; amd-smi metric reported
// approximately 330-400 Mb/s.
TEST(AveragePcieBandwidthTest, averagesAccumulatorOverCounterTicks) {
  const PcieBandwidthAccSample prev{
      .bandwidth_acc = 219059847286, .accumulation_counter = 530961935};
  const PcieBandwidthAccSample cur{
      .bandwidth_acc = 219060304101, .accumulation_counter = 530962934};
  // 456815 accumulated Mb/s over 999 ticks
  EXPECT_EQ(averagePcieBandwidthMegabitsPerSec(prev, cur), 457);
}

TEST(AveragePcieBandwidthTest, idleLinkIsZero) {
  const PcieBandwidthAccSample prev{
      .bandwidth_acc = 1000, .accumulation_counter = 10};
  const PcieBandwidthAccSample cur{
      .bandwidth_acc = 1000, .accumulation_counter = 1010};
  EXPECT_EQ(averagePcieBandwidthMegabitsPerSec(prev, cur), 0);
}

TEST(AveragePcieBandwidthTest, counterNotAdvancingIsMissing) {
  const PcieBandwidthAccSample sample{
      .bandwidth_acc = 1000, .accumulation_counter = 10};
  EXPECT_EQ(averagePcieBandwidthMegabitsPerSec(sample, sample), -1);
}

TEST(AveragePcieBandwidthTest, resetBetweenSamplesIsMissing) {
  const PcieBandwidthAccSample prev{
      .bandwidth_acc = 500000, .accumulation_counter = 1000};
  const PcieBandwidthAccSample counterReset{
      .bandwidth_acc = 600000, .accumulation_counter = 5};
  const PcieBandwidthAccSample accReset{
      .bandwidth_acc = 100, .accumulation_counter = 2000};
  EXPECT_EQ(averagePcieBandwidthMegabitsPerSec(prev, counterReset), -1);
  EXPECT_EQ(averagePcieBandwidthMegabitsPerSec(prev, accReset), -1);
}

TEST(AveragePcieBandwidthTest, unsupportedFieldIsMissing) {
  constexpr uint64_t kSentinel = std::numeric_limits<uint64_t>::max();
  const PcieBandwidthAccSample prev{
      .bandwidth_acc = 1000, .accumulation_counter = 10};
  const PcieBandwidthAccSample noAcc{
      .bandwidth_acc = kSentinel, .accumulation_counter = 1010};
  const PcieBandwidthAccSample noCounter{
      .bandwidth_acc = 2000, .accumulation_counter = kSentinel};
  EXPECT_EQ(averagePcieBandwidthMegabitsPerSec(prev, noAcc), -1);
  EXPECT_EQ(averagePcieBandwidthMegabitsPerSec(prev, noCounter), -1);
  EXPECT_EQ(averagePcieBandwidthMegabitsPerSec(noAcc, prev), -1);
}

namespace {

amdsmi_status_t describeStatus(amdsmi_status_t, const char** text) {
  *text = "injected status description";
  return AMDSMI_STATUS_SUCCESS;
}

amdsmi_status_t returnNullDescription(amdsmi_status_t, const char** text) {
  *text = nullptr;
  return AMDSMI_STATUS_SUCCESS;
}

amdsmi_status_t failToDescribeStatus(amdsmi_status_t, const char**) {
  return AMDSMI_STATUS_INVAL;
}

[[noreturn]] amdsmi_status_t throwWhileDescribingStatus(
    amdsmi_status_t,
    const char**) {
  throw std::runtime_error("injected decoder failure");
}

class RecordingLogSink : public google::LogSink {
 public:
  RecordingLogSink() {
    google::AddLogSink(this);
  }

  ~RecordingLogSink() override {
    google::RemoveLogSink(this);
  }

  void send(
      google::LogSeverity severity,
      const char*,
      const char*,
      int,
      const ::tm*,
      const char* message,
      size_t messageLen) override {
    const std::string text(message, messageLen);
    if (text.find("AMD SMI:") != std::string::npos) {
      std::lock_guard<std::mutex> lock(mutex_);
      messages_.push_back(text);
      severities_.push_back(severity);
    }
  }

  std::vector<std::string> messages() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return messages_;
  }

  std::vector<google::LogSeverity> severities() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return severities_;
  }

 private:
  mutable std::mutex mutex_;
  std::vector<std::string> messages_;
  std::vector<google::LogSeverity> severities_;
};

class AmdSmiErrorLoggingTest : public testing::Test {
 protected:
  gflags::FlagSaver flagSaver_;
  RecordingLogSink sink_;
};

TEST_F(AmdSmiErrorLoggingTest, successDoesNotLogEvenWhenVerbose) {
  FLAGS_amdsmi_verbose_errors = true;

  EXPECT_TRUE(
      detail::checkAmdSmiStatus(
          AMDSMI_STATUS_SUCCESS, "amdsmi_get_gpu_memory_total"));
  EXPECT_TRUE(sink_.messages().empty());
}

TEST_F(AmdSmiErrorLoggingTest, errorsStayQuietWhenDisabled) {
  FLAGS_amdsmi_verbose_errors = false;

  EXPECT_FALSE(
      detail::checkAmdSmiStatus(
          AMDSMI_STATUS_INVAL,
          "amdsmi_get_gpu_memory_total",
          throwWhileDescribingStatus));
  detail::logAmdSmiDiagnostic("getMetrics", "invalid partition metadata");
  EXPECT_TRUE(sink_.messages().empty());
}

TEST_F(AmdSmiErrorLoggingTest, failureIncludesApiAndNumericStatus) {
  FLAGS_amdsmi_verbose_errors = true;

  EXPECT_FALSE(
      detail::checkAmdSmiStatus(
          AMDSMI_STATUS_INVAL, "amdsmi_get_gpu_memory_total"));
  const auto messages = sink_.messages();
  ASSERT_EQ(messages.size(), 1);
  EXPECT_NE(
      messages[0].find("amdsmi_get_gpu_memory_total() failed"),
      std::string::npos);
  EXPECT_NE(
      messages[0].find(
          "status " + std::to_string(static_cast<int>(AMDSMI_STATUS_INVAL))),
      std::string::npos);
}

TEST_F(AmdSmiErrorLoggingTest, unknownStatusDoesNotMaskFailure) {
  FLAGS_amdsmi_verbose_errors = true;
  const auto unknown = static_cast<amdsmi_status_t>(9999);

  EXPECT_FALSE(detail::checkAmdSmiStatus(unknown, "amdsmi_get_power_info"));
  const auto messages = sink_.messages();
  ASSERT_EQ(messages.size(), 1);
  EXPECT_NE(messages[0].find("status 9999"), std::string::npos);
}

TEST_F(AmdSmiErrorLoggingTest, diagnosticIncludesOperationAndContext) {
  FLAGS_amdsmi_verbose_errors = true;

  detail::logAmdSmiDiagnostic(
      "amdsmi_get_clk_freq", "invalid current frequency index 32");
  const auto messages = sink_.messages();
  ASSERT_EQ(messages.size(), 1);
  EXPECT_NE(messages[0].find("amdsmi_get_clk_freq"), std::string::npos);
  EXPECT_NE(messages[0].find("frequency index 32"), std::string::npos);
}

TEST_F(AmdSmiErrorLoggingTest, includesDecodedStatusDescription) {
  FLAGS_amdsmi_verbose_errors = true;

  EXPECT_FALSE(
      detail::checkAmdSmiStatus(
          AMDSMI_STATUS_INVAL, "amdsmi_get_power_info", describeStatus));
  const auto messages = sink_.messages();
  ASSERT_EQ(messages.size(), 1);
  EXPECT_NE(messages[0].find("injected status description"), std::string::npos);
  const std::vector<google::LogSeverity> expected{google::GLOG_WARNING};
  EXPECT_EQ(sink_.severities(), expected);
}

TEST_F(AmdSmiErrorLoggingTest, nullDescriptionKeepsNumericFailure) {
  FLAGS_amdsmi_verbose_errors = true;

  EXPECT_FALSE(
      detail::checkAmdSmiStatus(
          AMDSMI_STATUS_INVAL, "amdsmi_get_power_info", returnNullDescription));
  ASSERT_EQ(sink_.messages().size(), 1);
}

TEST_F(AmdSmiErrorLoggingTest, decoderErrorKeepsOriginalFailure) {
  FLAGS_amdsmi_verbose_errors = true;

  EXPECT_FALSE(
      detail::checkAmdSmiStatus(
          AMDSMI_STATUS_INVAL, "amdsmi_get_power_info", failToDescribeStatus));
  const auto messages = sink_.messages();
  ASSERT_EQ(messages.size(), 1);
  EXPECT_NE(
      messages[0].find("amdsmi_get_power_info() failed"), std::string::npos);
}

TEST_F(AmdSmiErrorLoggingTest, decoderExceptionIsOnlyDiagnostic) {
  FLAGS_amdsmi_verbose_errors = true;

  EXPECT_FALSE(
      detail::checkAmdSmiStatus(
          AMDSMI_STATUS_INVAL,
          "amdsmi_get_power_info",
          throwWhileDescribingStatus));
  const auto messages = sink_.messages();
  ASSERT_EQ(messages.size(), 1);
  EXPECT_NE(messages[0].find("injected decoder failure"), std::string::npos);
  EXPECT_NE(
      messages[0].find("amdsmi_get_power_info() failed"), std::string::npos);
}

TEST_F(AmdSmiErrorLoggingTest, wrapperStateErrorStillThrowsAndLogs) {
  FLAGS_amdsmi_verbose_errors = true;
  AmdSmiWrapper wrapper;

  try {
    wrapper.getMetrics();
    ADD_FAILURE() << "Expected initialization error";
  } catch (const std::runtime_error& e) {
    EXPECT_STREQ(e.what(), "amdsmi has not been initialized");
  }
  const auto messages = sink_.messages();
  ASSERT_EQ(messages.size(), 1);
  EXPECT_NE(messages[0].find("getMetrics"), std::string::npos);
  EXPECT_NE(messages[0].find("has not been initialized"), std::string::npos);
}

} // namespace
