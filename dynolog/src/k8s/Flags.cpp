/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include "dynolog/src/k8s/Flags.h"

#ifdef USE_K8S_PODRESOURCES

#include <gflags/gflags.h>

DEFINE_bool(
    enable_pod_resources_attribution,
    false,
    "Enable kubelet pod-resources attribution: query the local kubelet's "
    "pod-resources gRPC socket each cycle and join the (pod_namespace, "
    "pod_name, container_name) onto each accelerator record by device id. "
    "Used by both GPU (DcgmGroupInfo) and TPU (TpuGroupInfo) modules; "
    "filtered to accelerator resources via "
    "--pod_resources_gpu_resource / --pod_resources_tpu_resource.");

DEFINE_bool(
    enable_k8s_pod_watch,
    false,
    "Maintain a node-scoped Kubernetes Pod LIST/WATCH cache for attribution. "
    "Requires K8S_NODE_NAME and pods list/watch RBAC. Cache misses retain the "
    "existing per-Pod GET fallback.");

DEFINE_bool(
    enable_node_label_attribution,
    false,
    "Read the local node's labels from the Kubernetes API (requires "
    "K8S_NODE_NAME and nodes get RBAC) and attach them to accelerator "
    "records: labels listed in --node_label_attribution_mappings_file, plus "
    "TPU partition id/state for the slice shape on TPU nodes.");

DEFINE_bool(
    enable_node_taint_attribution,
    false,
    "Read the local node's spec.taints from the Kubernetes API (requires "
    "K8S_NODE_NAME and nodes get RBAC) and attach boolean match results for "
    "taints listed in --node_taint_attribution_mappings_file to accelerator "
    "records.");

namespace dynolog::k8s {

bool isK8sPodWatchEnabled() {
  return FLAGS_enable_k8s_pod_watch;
}

} // namespace dynolog::k8s

DEFINE_string(
    pod_resources_socket,
    "/var/lib/kubelet/pod-resources/kubelet.sock",
    "Path to kubelet pod-resources gRPC unix socket.");

DEFINE_string(
    pod_resources_gpu_resource,
    "nvidia.com/gpu",
    "Comma-separated K8s extended resource names to allow for GPU device "
    "assignments. A single name retains exact-resource filtering. "
    "DCGM_FI_DEV_UUID values join against the allowed resources' device_ids.");

DEFINE_string(
    pod_resources_gpu_dra_driver,
    "gpu.nvidia.com",
    "DRA driver whose ResourceClaim devices are attributed to GPUs: one "
    "driver name, not a list, matched verbatim. Each "
    "claimed (pool, device) is mapped to a GPU UUID through the "
    "resource.k8s.io ResourceSlices this driver publishes for the local node "
    "(requires K8S_NODE_NAME and resourceslices list RBAC). Empty disables "
    "DRA attribution.");

DEFINE_string(
    pod_resources_tpu_resource,
    "google.com/tpu",
    "K8s extended resource name to filter for TPU device assignments. "
    "tpu-device-plugin accelerator_id values join against this "
    "resource's device_ids.");

#endif // USE_K8S_PODRESOURCES
