/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include "dynolog/src/OtlpEndpoint.h"

namespace dynolog {

namespace {

// The base URL: OTEL_EXPORTER_OTLP_1P_ENDPOINT, else
// OTEL_EXPORTER_OTLP_ENDPOINT, else the flag.
std::string baseEndpoint(
    const std::string& flag_endpoint,
    const EnvLookup& get_env) {
  if (const char* base = get_env("OTEL_EXPORTER_OTLP_1P_ENDPOINT")) {
    return base;
  }
  if (const char* base = get_env("OTEL_EXPORTER_OTLP_ENDPOINT")) {
    return base;
  }
  return flag_endpoint;
}

} // namespace

std::string otlpLogsUrl(
    const std::string& flag_endpoint,
    const EnvLookup& get_env) {
  // An empty variable counts as set, as an empty OTEL_EXPORTER_OTLP_ENDPOINT
  // always has in this exporter. otlpMetricsUrl() skips empty ones.
  if (const char* url = get_env("OTEL_EXPORTER_OTLP_1P_LOGS_ENDPOINT")) {
    return url;
  }
  std::string endpoint = baseEndpoint(flag_endpoint, get_env);
  // Strip trailing slash to avoid double-slash in URL
  if (!endpoint.empty() && endpoint.back() == '/') {
    endpoint.pop_back();
  }
  return endpoint + "/v1/logs";
}

std::string otlpMetricsUrl(
    const std::string& flag_endpoint,
    const EnvLookup& get_env) {
  // Like getEnvOr() in OtlpMetricsLogger.cpp, skip empty variables.
  const EnvLookup get_non_empty = [&get_env](const char* name) -> const char* {
    const char* val = get_env(name);
    return (val && val[0] != '\0') ? val : nullptr;
  };
  if (const char* url =
          get_non_empty("OTEL_EXPORTER_OTLP_1P_METRICS_ENDPOINT")) {
    return url;
  }
  std::string endpoint = baseEndpoint(flag_endpoint, get_non_empty);
  if (endpoint.empty()) {
    return endpoint;
  }

  // Ensure endpoint ends with /v1/metrics for HTTP proto transport.
  const std::string kMetricsPath = "/v1/metrics";
  // Strip any trailing slash first so an endpoint already ending in
  // "/v1/metrics/" is not turned into "/v1/metrics/v1/metrics".
  if (!endpoint.empty() && endpoint.back() == '/') {
    endpoint.pop_back();
  }
  if (endpoint.size() < kMetricsPath.size() ||
      endpoint.compare(
          endpoint.size() - kMetricsPath.size(),
          kMetricsPath.size(),
          kMetricsPath) != 0) {
    endpoint += kMetricsPath;
  }
  return endpoint;
}

} // namespace dynolog
