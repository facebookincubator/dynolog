/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include "dynolog/src/OtlpEndpoint.h"

#include <gtest/gtest.h>

#include <string>
#include <unordered_map>
#include <utility>

namespace dynolog {

namespace {

// An environment that holds only `vars`. The tests never read or change the
// process environment.
EnvLookup fakeEnv(std::unordered_map<std::string, std::string> vars) {
  return [vars = std::move(vars)](const char* name) -> const char* {
    auto it = vars.find(name);
    return it == vars.end() ? nullptr : it->second.c_str();
  };
}

constexpr const char* kFlag = "http://localhost:4318";

} // namespace

// ---- Logs (--use_otel) ----

TEST(OtlpEndpointTest, Logs1PSignalEndpointWins) {
  EXPECT_EQ(
      otlpLogsUrl(
          kFlag,
          fakeEnv({
              {"OTEL_EXPORTER_OTLP_1P_LOGS_ENDPOINT",
               "http://[2001:db8::1]:4319/v1/logs"},
              {"OTEL_EXPORTER_OTLP_1P_ENDPOINT", "http://[2001:db8::2]:4319"},
              {"OTEL_EXPORTER_OTLP_ENDPOINT", "http://[2001:db8::3]:4318"},
          })),
      "http://[2001:db8::1]:4319/v1/logs");
  // Used as written: no path is added and a trailing slash stays.
  EXPECT_EQ(
      otlpLogsUrl(
          kFlag,
          fakeEnv({
              {"OTEL_EXPORTER_OTLP_1P_LOGS_ENDPOINT",
               "http://[2001:db8::1]:4319/"},
          })),
      "http://[2001:db8::1]:4319/");
  // The metrics variable doesn't apply to logs.
  EXPECT_EQ(
      otlpLogsUrl(
          kFlag,
          fakeEnv({
              {"OTEL_EXPORTER_OTLP_1P_METRICS_ENDPOINT",
               "http://[2001:db8::1]:4319/v1/metrics"},
          })),
      "http://localhost:4318/v1/logs");
}

TEST(OtlpEndpointTest, Logs1PBaseGetsPath) {
  EXPECT_EQ(
      otlpLogsUrl(
          kFlag,
          fakeEnv({
              {"OTEL_EXPORTER_OTLP_1P_ENDPOINT", "http://[2001:db8::1]:4319"},
              {"OTEL_EXPORTER_OTLP_ENDPOINT", "http://[2001:db8::3]:4318"},
          })),
      "http://[2001:db8::1]:4319/v1/logs");
  EXPECT_EQ(
      otlpLogsUrl(
          kFlag,
          fakeEnv({
              {"OTEL_EXPORTER_OTLP_1P_ENDPOINT", "http://[2001:db8::1]:4319/"},
          })),
      "http://[2001:db8::1]:4319/v1/logs");
}

TEST(OtlpEndpointTest, LogsWithout1PVariablesUnchanged) {
  // The flag, else OTEL_EXPORTER_OTLP_ENDPOINT, with /v1/logs added.
  EXPECT_EQ(otlpLogsUrl(kFlag, fakeEnv({})), "http://localhost:4318/v1/logs");
  EXPECT_EQ(
      otlpLogsUrl("http://localhost:4318/", fakeEnv({})),
      "http://localhost:4318/v1/logs");
  EXPECT_EQ(
      otlpLogsUrl(
          kFlag,
          fakeEnv({
              {"OTEL_EXPORTER_OTLP_ENDPOINT", "http://[2001:db8::3]:4318/"},
          })),
      "http://[2001:db8::3]:4318/v1/logs");
  // A set but empty variable counts as set.
  EXPECT_EQ(
      otlpLogsUrl(kFlag, fakeEnv({{"OTEL_EXPORTER_OTLP_ENDPOINT", ""}})),
      "/v1/logs");
}

TEST(OtlpEndpointTest, LogsEmpty1PVariableCountsAsSet) {
  EXPECT_EQ(
      otlpLogsUrl(
          kFlag,
          fakeEnv({
              {"OTEL_EXPORTER_OTLP_1P_LOGS_ENDPOINT", ""},
              {"OTEL_EXPORTER_OTLP_1P_ENDPOINT", "http://[2001:db8::1]:4319"},
          })),
      "");
  EXPECT_EQ(
      otlpLogsUrl(
          kFlag,
          fakeEnv({
              {"OTEL_EXPORTER_OTLP_1P_ENDPOINT", ""},
              {"OTEL_EXPORTER_OTLP_ENDPOINT", "http://[2001:db8::3]:4318"},
          })),
      "/v1/logs");
}

// ---- Metrics (--use_otlp) ----

TEST(OtlpEndpointTest, Metrics1PSignalEndpointWins) {
  EXPECT_EQ(
      otlpMetricsUrl(
          kFlag,
          fakeEnv({
              {"OTEL_EXPORTER_OTLP_1P_METRICS_ENDPOINT",
               "http://[2001:db8::1]:4319/v1/metrics"},
              {"OTEL_EXPORTER_OTLP_1P_ENDPOINT", "http://[2001:db8::2]:4319"},
              {"OTEL_EXPORTER_OTLP_ENDPOINT", "http://[2001:db8::3]:4318"},
          })),
      "http://[2001:db8::1]:4319/v1/metrics");
  // Used as written: no path is added and a trailing slash stays.
  EXPECT_EQ(
      otlpMetricsUrl(
          kFlag,
          fakeEnv({
              {"OTEL_EXPORTER_OTLP_1P_METRICS_ENDPOINT",
               "http://[2001:db8::1]:4319/"},
          })),
      "http://[2001:db8::1]:4319/");
  // The logs variable doesn't apply to metrics.
  EXPECT_EQ(
      otlpMetricsUrl(
          kFlag,
          fakeEnv({
              {"OTEL_EXPORTER_OTLP_1P_LOGS_ENDPOINT",
               "http://[2001:db8::1]:4319/v1/logs"},
          })),
      "http://localhost:4318/v1/metrics");
}

TEST(OtlpEndpointTest, Metrics1PBaseGetsPath) {
  EXPECT_EQ(
      otlpMetricsUrl(
          kFlag,
          fakeEnv({
              {"OTEL_EXPORTER_OTLP_1P_ENDPOINT", "http://[2001:db8::1]:4319"},
              {"OTEL_EXPORTER_OTLP_ENDPOINT", "http://[2001:db8::3]:4318"},
          })),
      "http://[2001:db8::1]:4319/v1/metrics");
  EXPECT_EQ(
      otlpMetricsUrl(
          kFlag,
          fakeEnv({
              {"OTEL_EXPORTER_OTLP_1P_ENDPOINT", "http://[2001:db8::1]:4319/"},
          })),
      "http://[2001:db8::1]:4319/v1/metrics");
  // As with the other base URLs, the path isn't added twice.
  EXPECT_EQ(
      otlpMetricsUrl(
          kFlag,
          fakeEnv({
              {"OTEL_EXPORTER_OTLP_1P_ENDPOINT",
               "http://[2001:db8::1]:4319/v1/metrics/"},
          })),
      "http://[2001:db8::1]:4319/v1/metrics");
}

TEST(OtlpEndpointTest, MetricsWithout1PVariablesUnchanged) {
  // No endpoint turns metrics export off.
  EXPECT_EQ(otlpMetricsUrl("", fakeEnv({})), "");
  // OTEL_EXPORTER_OTLP_ENDPOINT, else the flag, with /v1/metrics added
  // unless it's already there.
  EXPECT_EQ(
      otlpMetricsUrl(kFlag, fakeEnv({})), "http://localhost:4318/v1/metrics");
  EXPECT_EQ(
      otlpMetricsUrl("http://localhost:4318/v1/metrics/", fakeEnv({})),
      "http://localhost:4318/v1/metrics");
  EXPECT_EQ(
      otlpMetricsUrl(
          kFlag,
          fakeEnv({
              {"OTEL_EXPORTER_OTLP_ENDPOINT", "http://[2001:db8::3]:4318"},
          })),
      "http://[2001:db8::3]:4318/v1/metrics");
  // An empty variable counts as unset.
  EXPECT_EQ(
      otlpMetricsUrl(kFlag, fakeEnv({{"OTEL_EXPORTER_OTLP_ENDPOINT", ""}})),
      "http://localhost:4318/v1/metrics");
}

TEST(OtlpEndpointTest, MetricsEmpty1PVariableCountsAsUnset) {
  EXPECT_EQ(
      otlpMetricsUrl(
          kFlag,
          fakeEnv({
              {"OTEL_EXPORTER_OTLP_1P_METRICS_ENDPOINT", ""},
              {"OTEL_EXPORTER_OTLP_1P_ENDPOINT", "http://[2001:db8::1]:4319"},
          })),
      "http://[2001:db8::1]:4319/v1/metrics");
  EXPECT_EQ(
      otlpMetricsUrl(
          kFlag,
          fakeEnv({
              {"OTEL_EXPORTER_OTLP_1P_METRICS_ENDPOINT", ""},
              {"OTEL_EXPORTER_OTLP_1P_ENDPOINT", ""},
              {"OTEL_EXPORTER_OTLP_ENDPOINT", "http://[2001:db8::3]:4318"},
          })),
      "http://[2001:db8::3]:4318/v1/metrics");
  EXPECT_EQ(
      otlpMetricsUrl(
          "",
          fakeEnv({
              {"OTEL_EXPORTER_OTLP_1P_METRICS_ENDPOINT", ""},
              {"OTEL_EXPORTER_OTLP_1P_ENDPOINT", ""},
          })),
      "");
}

} // namespace dynolog
