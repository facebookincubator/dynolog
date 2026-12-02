/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#pragma once

#include <functional>
#include <string>

// Resolves the URL each OTLP exporter sends to. A host can run two
// collectors: a general one, named by the standard OTEL_EXPORTER_OTLP_*
// variables, and a first-party (1P) one, named by OTEL_EXPORTER_OTLP_1P_*
// variables that mirror them. A 1P variable wins over the standard ones;
// each function below says how it treats an empty one.

namespace dynolog {

// Looks up an environment variable. Returns nullptr when it is unset, like
// std::getenv. Tests pass a fake environment.
using EnvLookup = std::function<const char*(const char*)>;

// Returns the URL for the OTel logs exporter (--use_otel):
//   1. OTEL_EXPORTER_OTLP_1P_LOGS_ENDPOINT, as written;
//   2. else a base URL with a trailing slash dropped and /v1/logs added. The
//      base is OTEL_EXPORTER_OTLP_1P_ENDPOINT, else
//      OTEL_EXPORTER_OTLP_ENDPOINT, else `flag_endpoint` (--otel_endpoint).
// A variable that is set counts even when it is empty.
std::string otlpLogsUrl(
    const std::string& flag_endpoint,
    const EnvLookup& get_env);

// Returns the URL for the OTLP metrics exporter (--use_otlp), or "" when no
// endpoint is configured:
//   1. OTEL_EXPORTER_OTLP_1P_METRICS_ENDPOINT, as written;
//   2. else a base URL with a trailing slash dropped and /v1/metrics added
//      unless it already ends with it. The base is
//      OTEL_EXPORTER_OTLP_1P_ENDPOINT, else OTEL_EXPORTER_OTLP_ENDPOINT, else
//      `flag_endpoint` (--otlp_endpoint).
// An empty variable counts as unset.
std::string otlpMetricsUrl(
    const std::string& flag_endpoint,
    const EnvLookup& get_env);

} // namespace dynolog
