/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include "dynolog/src/k8s/EnvAttribution.h"

#include <glog/logging.h>

#include <fstream>
#include <string>

DEFINE_string(
    env_attribution_mappings_file,
    "",
    "Path to a CSV file defining env-var → column-name attribution mappings. "
    "Each non-empty, non-'#' line is: <env_var_name>,<output_column_name>. "
    "When empty, the built-in Slurm default mapping is used.");

DEFINE_string(
    node_label_attribution_mappings_file,
    "",
    "Path to a CSV file defining node-label → column-name attribution "
    "mappings. Each non-empty, non-'#' line is: "
    "<node_label_key>,<output_column_name>. Node labels are only read when "
    "--enable_node_label_attribution is set.");

DEFINE_string(
    node_taint_attribution_mappings_file,
    "",
    "Path to a CSV file defining node-taint -> column-name attribution "
    "mappings. Each non-empty, non-'#' line is: "
    "<key>[=<value>][:<effect>],<output_column_name>. Emits 'true' when a "
    "matching taint is present on the node and 'false' when absent. Node "
    "taints are only read when --enable_node_taint_attribution is set.");

namespace dynolog {

namespace {

// Reads <key>,<value> rows into `out`. Returns false if the file can't be
// opened.
bool parseMappingFile(
    const std::string& path,
    std::unordered_map<std::string, std::string>& out) {
  std::ifstream file(path);
  if (!file.is_open()) {
    return false;
  }
  std::string line;
  while (std::getline(file, line)) {
    if (line.empty() || line[0] == '#') {
      continue;
    }
    // Split on first comma: key,output_column_name
    auto pos = line.find(',');
    if (pos == std::string::npos || pos == 0 || pos + 1 >= line.size()) {
      LOG(WARNING) << "Skipping malformed attribution mapping line in " << path
                   << ": " << line;
      continue;
    }
    std::string key = line.substr(0, pos);
    std::string column = line.substr(pos + 1);
    // Trim leading + trailing whitespace/CR (handles CRLF input and
    // tolerates user-friendly spacing around the comma separator).
    auto isWs = [](char c) {
      return c == '\r' || c == '\n' || c == ' ' || c == '\t';
    };
    auto trim = [&](std::string& s) {
      while (!s.empty() && isWs(s.back())) {
        s.pop_back();
      }
      size_t i = 0;
      while (i < s.size() && isWs(s[i])) {
        ++i;
      }
      if (i > 0) {
        s.erase(0, i);
      }
    };
    trim(key);
    trim(column);
    if (key.empty() || column.empty()) {
      continue;
    }
    out[key] = column;
  }
  return true;
}

} // namespace

const std::unordered_map<std::string, std::string>&
getDefaultEnvAttributionMap() {
  // Used on bare-metal Slurm hosts when no --env_attribution_mappings_file
  // is provided. Mirrors the historical hardcoded mapping in
  // DcgmGroupInfo.cpp so non-K8s deployments behave identically.
  static const std::unordered_map<std::string, std::string> kDefault = {
      {"SLURM_JOB_ID", "job_id"},
      {"USER", "username"},
      {"SLURM_JOB_ACCOUNT", "slurm_account"},
      {"SLURM_JOB_PARTITION", "slurm_partition"},
  };
  return kDefault;
}

std::unordered_map<std::string, std::string> loadEnvAttributionMap(
    const std::string& path) {
  std::unordered_map<std::string, std::string> result;
  if (!parseMappingFile(path, result)) {
    LOG(WARNING) << "Could not open env_attribution_mappings_file: " << path
                 << "; falling back to built-in default map";
    return getDefaultEnvAttributionMap();
  }
  LOG(INFO) << "Loaded " << result.size() << " env-attribution mappings from "
            << path;
  return result;
}

std::unordered_map<std::string, std::string> loadNodeLabelAttributionMap(
    const std::string& path) {
  std::unordered_map<std::string, std::string> result;
  if (!parseMappingFile(path, result)) {
    LOG(WARNING) << "Could not open node_label_attribution_mappings_file: "
                 << path << "; no node labels will be mapped";
    return {};
  }
  LOG(INFO) << "Loaded " << result.size()
            << " node-label attribution mappings from " << path;
  return result;
}

const std::unordered_map<std::string, std::string>&
getNodeLabelAttributionMappings() {
  static const auto mappings = [] {
    if (FLAGS_node_label_attribution_mappings_file.empty()) {
      return std::unordered_map<std::string, std::string>{};
    }
    return loadNodeLabelAttributionMap(
        FLAGS_node_label_attribution_mappings_file);
  }();
  return mappings;
}

NodeTaintSelector parseNodeTaintSelector(const std::string& selector) {
  NodeTaintSelector parsed;
  if (selector.empty()) {
    return parsed;
  }
  std::string keyAndValue = selector;
  if (const auto colon = selector.rfind(':'); colon != std::string::npos) {
    const std::string effect = selector.substr(colon + 1);
    if (effect.empty()) {
      return parsed;
    }
    parsed.effect = effect;
    keyAndValue = selector.substr(0, colon);
  }
  if (const auto eq = keyAndValue.find('='); eq != std::string::npos) {
    parsed.key = keyAndValue.substr(0, eq);
    parsed.value = keyAndValue.substr(eq + 1);
  } else {
    parsed.key = keyAndValue;
  }
  if (parsed.key.empty()) {
    return {};
  }
  return parsed;
}

bool nodeTaintMatches(
    const NodeTaint& taint,
    const NodeTaintSelector& selector) {
  if (selector.key.empty() || taint.key != selector.key) {
    return false;
  }
  if (selector.value.has_value() && taint.value != *selector.value) {
    return false;
  }
  if (selector.effect.has_value() && taint.effect != *selector.effect) {
    return false;
  }
  return true;
}

std::unordered_map<std::string, std::string> loadNodeTaintAttributionMap(
    const std::string& path) {
  std::unordered_map<std::string, std::string> result;
  if (!parseMappingFile(path, result)) {
    LOG(WARNING) << "Could not open node_taint_attribution_mappings_file: "
                 << path << "; no node taints will be mapped";
    return {};
  }
  LOG(INFO) << "Loaded " << result.size()
            << " node-taint attribution mappings from " << path;
  return result;
}

const std::unordered_map<std::string, std::string>&
getNodeTaintAttributionMappings() {
  static const auto mappings = [] {
    if (FLAGS_node_taint_attribution_mappings_file.empty()) {
      return std::unordered_map<std::string, std::string>{};
    }
    return loadNodeTaintAttributionMap(
        FLAGS_node_taint_attribution_mappings_file);
  }();
  return mappings;
}

const std::unordered_map<std::string, std::string>&
getEnvAttributionMappings() {
  static const auto mappings = [] {
    if (!FLAGS_env_attribution_mappings_file.empty()) {
      return loadEnvAttributionMap(FLAGS_env_attribution_mappings_file);
    }
    return getDefaultEnvAttributionMap();
  }();
  return mappings;
}

} // namespace dynolog
