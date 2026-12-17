/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#pragma once

#include <gflags/gflags.h>

#include <optional>
#include <string>
#include <unordered_map>

// Shared env-var attribution helpers used by both gpumon (DcgmGroupInfo)
// and tpumon (TpuGroupInfo) to translate pod-spec / process-environment
// key/value pairs into Scuba column names via a CSV mapping.
//
// Not USE_K8S_PODRESOURCES-guarded: the same mapping format is used on
// bare-metal Slurm (via /proc/<pid>/environ) as on K8s (via
// K8sPodCache::lookupAttribution). Placed under dynolog/src/k8s/ because
// the primary consumer is K8sPodCache; the SLURM path is a smaller
// legacy consumer.

DECLARE_string(env_attribution_mappings_file);
DECLARE_string(node_label_attribution_mappings_file);
DECLARE_string(node_taint_attribution_mappings_file);

namespace dynolog {

// A single entry from a Kubernetes Node's spec.taints list.
struct NodeTaint {
  std::string key;
  std::string value;
  std::string effect;

  bool operator==(const NodeTaint& other) const = default;
};

// Parsed form of a Kubernetes taint selector: <key>[=<value>][:<effect>].
// Empty key indicates an invalid selector.
struct NodeTaintSelector {
  std::string key;
  std::optional<std::string> value;
  std::optional<std::string> effect;

  bool operator==(const NodeTaintSelector& other) const = default;
};

// Parses a taint selector of the form <key>[=<value>][:<effect>].
// Returns a selector with an empty key if malformed.
NodeTaintSelector parseNodeTaintSelector(const std::string& selector);

// Returns true when `taint` satisfies every specified field of `selector`.
bool nodeTaintMatches(
    const NodeTaint& taint,
    const NodeTaintSelector& selector);

// Built-in default env-attribution map, used on bare-metal Slurm when
// no --env_attribution_mappings_file is supplied.
const std::unordered_map<std::string, std::string>&
getDefaultEnvAttributionMap();

// Loads a 2-column CSV of <env_var_name>,<output_column_name> rows.
// Lines beginning with '#' and empty lines are ignored.
// Returns the loaded map; on failure, returns the built-in default map
// and logs a warning.
std::unordered_map<std::string, std::string> loadEnvAttributionMap(
    const std::string& path);

// Returns the process-wide env-attribution map. Reads
// FLAGS_env_attribution_mappings_file on first call and caches the
// result. Falls back to getDefaultEnvAttributionMap() when the flag is
// empty. Both gpumon and tpumon use this so the mapping loads exactly
// once per process regardless of which module first invokes it.
const std::unordered_map<std::string, std::string>& getEnvAttributionMappings();

// Loads a 2-column CSV of <node_label_key>,<output_column_name> rows, in
// the same format as the env-attribution CSV. Returns an empty map (and
// logs a warning) if the file can't be opened.
std::unordered_map<std::string, std::string> loadNodeLabelAttributionMap(
    const std::string& path);

// Returns the process-wide node-label attribution map, read from
// FLAGS_node_label_attribution_mappings_file on first call. Empty when the
// flag is empty.
const std::unordered_map<std::string, std::string>&
getNodeLabelAttributionMappings();

// Loads a 2-column CSV of <taint_selector>,<output_column_name> rows, where
// <taint_selector> follows <key>[=<value>][:<effect>]. Returns an empty map
// (and logs a warning) if the file can't be opened.
std::unordered_map<std::string, std::string> loadNodeTaintAttributionMap(
    const std::string& path);

// Returns the process-wide node-taint attribution map, read from
// FLAGS_node_taint_attribution_mappings_file on first call. Empty when the
// flag is empty.
const std::unordered_map<std::string, std::string>&
getNodeTaintAttributionMappings();

} // namespace dynolog
