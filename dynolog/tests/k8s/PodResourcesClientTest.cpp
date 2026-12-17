/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include "dynolog/src/k8s/PodResourcesClient.h"
#include "dynolog/src/k8s/Flags.h"

#include <grpcpp/grpcpp.h>
#include <gtest/gtest.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>

#include "dynolog/src/k8s/kubelet_podresources/api.grpc.pb.h"

namespace dynolog::k8s {
namespace {

constexpr char kConfiguredResources[] =
    "nvidia.com/gpu,example.com/accelerator";

using Owners =
    std::map<std::string, std::tuple<std::string, std::string, std::string>>;

Owners owners(PodResourcesClient& client) {
  Owners result;
  for (const auto& [id, pod] : client.listGpuPods()) {
    result.emplace(
        id,
        std::make_tuple(pod.pod_namespace, pod.pod_name, pod.container_name));
  }
  return result;
}

void addAssignment(
    v1::ListPodResourcesResponse& response,
    const std::string& resource,
    std::initializer_list<std::string> ids,
    const std::string& podName = "pod-a",
    const std::string& containerName = "worker",
    const std::string& podNamespace = "test-ns") {
  auto* pod = response.add_pod_resources();
  pod->set_name(podName);
  pod->set_namespace_(podNamespace);
  auto* container = pod->add_containers();
  container->set_name(containerName);
  auto* device = container->add_devices();
  device->set_resource_name(resource);
  for (const auto& id : ids) {
    device->add_device_ids(id);
  }
}

void addDraClaim(
    v1::ListPodResourcesResponse& response,
    const std::string& driver,
    const std::string& pool,
    const std::string& device,
    const std::string& podName = "pod-a") {
  auto* pod = response.add_pod_resources();
  pod->set_name(podName);
  pod->set_namespace_("test-ns");
  auto* container = pod->add_containers();
  container->set_name("worker");
  auto* claim = container->add_dynamic_resources()->add_claim_resources();
  claim->set_driver_name(driver);
  claim->set_pool_name(pool);
  claim->set_device_name(device);
}

class PodResourcesService : public v1::PodResourcesLister::Service {
 public:
  void setResponse(v1::ListPodResourcesResponse response) {
    std::lock_guard<std::mutex> lock(mutex_);
    response_ = std::move(response);
    status_ = grpc::Status::OK;
  }

  void setFailure(grpc::StatusCode code) {
    std::lock_guard<std::mutex> lock(mutex_);
    status_ = grpc::Status(code, "test RPC failure");
  }

  grpc::Status List(
      grpc::ServerContext*,
      const v1::ListPodResourcesRequest*,
      v1::ListPodResourcesResponse* response) override {
    std::lock_guard<std::mutex> lock(mutex_);
    if (status_.ok()) {
      *response = response_;
    }
    return status_;
  }

 private:
  std::mutex mutex_;
  v1::ListPodResourcesResponse response_;
  grpc::Status status_;
};

class PodResourcesClientTest : public ::testing::Test {
 protected:
  void SetUp() override {
    char directory[] = "/tmp/pod-resources-test-XXXXXX";
    const char* created = mkdtemp(directory);
    ASSERT_NE(created, nullptr);
    directory_ = created;
    socketPath_ = directory_ + "/kubelet.sock";
    grpc::ServerBuilder builder;
    builder.AddListeningPort(
        "unix://" + socketPath_, grpc::InsecureServerCredentials());
    builder.RegisterService(&service_);
    server_ = builder.BuildAndStart();
    ASSERT_NE(server_, nullptr);
  }

  void TearDown() override {
    if (server_) {
      server_->Shutdown();
      server_->Wait();
      server_.reset();
    }
    if (!socketPath_.empty()) {
      std::remove(socketPath_.c_str());
    }
    if (!directory_.empty()) {
      rmdir(directory_.c_str());
    }
  }

  std::string directory_;
  std::string socketPath_;
  PodResourcesService service_;
  std::unique_ptr<grpc::Server> server_;
};

TEST_F(PodResourcesClientTest, ConfiguredResourcesIncludeMultipleDeviceTypes) {
  v1::ListPodResourcesResponse response;
  addAssignment(response, "nvidia.com/gpu", {"GPU-nvidia"}, "nvidia-pod");
  addAssignment(
      response,
      "example.com/accelerator",
      {"GPU-custom"},
      "custom-pod",
      "worker");
  addAssignment(response, "rdma/ib", {"GPU-unrelated"});
  addAssignment(response, "devic.es/fuse", {"GPU-unrelated"});
  addAssignment(response, "google.com/tpu", {"TPU-unrelated"});
  service_.setResponse(std::move(response));
  PodResourcesClient client(socketPath_, kConfiguredResources);

  const Owners expected{
      {"GPU-nvidia", {"test-ns", "nvidia-pod", "worker"}},
      {"GPU-custom", {"test-ns", "custom-pod", "worker"}},
  };
  EXPECT_EQ(expected, owners(client));
}

TEST_F(PodResourcesClientTest, GpuFlagDefaultRetainsNvidiaOnlyFiltering) {
  v1::ListPodResourcesResponse response;
  addAssignment(response, "nvidia.com/gpu", {"GPU-a"});
  addAssignment(response, "example.com/accelerator", {"GPU-b"});
  service_.setResponse(std::move(response));
  PodResourcesClient client(socketPath_, FLAGS_pod_resources_gpu_resource);

  const Owners expected{{"GPU-a", {"test-ns", "pod-a", "worker"}}};
  EXPECT_EQ(expected, owners(client));
}

TEST_F(PodResourcesClientTest, ExplicitSingleResourceOverridesGpuDefaults) {
  v1::ListPodResourcesResponse response;
  addAssignment(response, "nvidia.com/gpu", {"GPU-a"});
  addAssignment(response, "example.com/accelerator", {"GPU-b"});
  service_.setResponse(std::move(response));
  PodResourcesClient client(socketPath_, "example.com/accelerator");

  const Owners expected{{"GPU-b", {"test-ns", "pod-a", "worker"}}};
  EXPECT_EQ(expected, owners(client));
}

TEST_F(PodResourcesClientTest, TpuSingleResourceAndDeviceIdsRemainSupported) {
  v1::ListPodResourcesResponse response;
  addAssignment(response, "google.com/tpu", {"123456789-0", "123456789-1"});
  addAssignment(response, "nvidia.com/gpu", {"GPU-a"});
  service_.setResponse(std::move(response));
  PodResourcesClient client(socketPath_, FLAGS_pod_resources_tpu_resource);

  const Owners expected{
      {"123456789-0", {"test-ns", "pod-a", "worker"}},
      {"123456789-1", {"test-ns", "pod-a", "worker"}},
  };
  EXPECT_EQ(expected, owners(client));
}

TEST_F(PodResourcesClientTest, TrimsAndDeduplicatesConfiguredResources) {
  v1::ListPodResourcesResponse response;
  addAssignment(response, "example.com/gpu", {"GPU-a"});
  addAssignment(response, "nvidia.com/gpu", {"GPU-b"});
  addAssignment(response, "example.com/gpu-extra", {"GPU-c"});
  service_.setResponse(std::move(response));
  PodResourcesClient client(
      socketPath_,
      " , example.com/gpu,\t nvidia.com/gpu\r\n,example.com/gpu, ");

  const Owners expected{
      {"GPU-a", {"test-ns", "pod-a", "worker"}},
      {"GPU-b", {"test-ns", "pod-a", "worker"}},
  };
  EXPECT_EQ(expected, owners(client));
}

TEST_F(PodResourcesClientTest, EmptyAllowlistMatchesNoResources) {
  v1::ListPodResourcesResponse response;
  addAssignment(response, "nvidia.com/gpu", {"GPU-a"});
  addAssignment(response, "", {"GPU-b"});
  service_.setResponse(std::move(response));
  PodResourcesClient client(socketPath_, " ,\t, ");

  EXPECT_EQ(Owners{}, owners(client));
}

TEST_F(PodResourcesClientTest, IgnoresEmptyDeviceIdsAndIncompleteOwners) {
  v1::ListPodResourcesResponse response;
  addAssignment(response, "nvidia.com/gpu", {"", "GPU-a"});
  addAssignment(response, "nvidia.com/gpu", {});
  addAssignment(response, "nvidia.com/gpu", {"GPU-no-pod"}, "");
  addAssignment(response, "nvidia.com/gpu", {"GPU-no-container"}, "pod-a", "");
  addAssignment(
      response, "nvidia.com/gpu", {"GPU-no-namespace"}, "pod-a", "worker", "");
  service_.setResponse(std::move(response));
  PodResourcesClient client(socketPath_);

  const Owners expected{{"GPU-a", {"test-ns", "pod-a", "worker"}}};
  EXPECT_EQ(expected, owners(client));
}

TEST_F(PodResourcesClientTest, IgnoredClaimsDoNotInvalidateValidOwners) {
  v1::ListPodResourcesResponse response;
  addAssignment(response, "nvidia.com/gpu", {"GPU-a"}, "pod-a");
  addAssignment(response, "rdma/ib", {"GPU-a"}, "unrelated-pod");
  addAssignment(response, "nvidia.com/gpu", {"GPU-a"}, "");
  service_.setResponse(std::move(response));
  PodResourcesClient client(socketPath_);

  const Owners expected{{"GPU-a", {"test-ns", "pod-a", "worker"}}};
  EXPECT_EQ(expected, owners(client));
}

TEST_F(PodResourcesClientTest, RepeatedSameOwnerAcrossResourcesIsNotAmbiguous) {
  v1::ListPodResourcesResponse response;
  addAssignment(response, "nvidia.com/gpu", {"GPU-a", "GPU-a"});
  addAssignment(response, "example.com/accelerator", {"GPU-a"});
  service_.setResponse(std::move(response));
  PodResourcesClient client(socketPath_, kConfiguredResources);

  const Owners expected{{"GPU-a", {"test-ns", "pod-a", "worker"}}};
  EXPECT_EQ(expected, owners(client));
}

TEST_F(PodResourcesClientTest, DifferentPodOwnersRemainAmbiguousAfterRepeats) {
  v1::ListPodResourcesResponse response;
  addAssignment(response, "nvidia.com/gpu", {"GPU-shared"}, "pod-a");
  addAssignment(response, "example.com/accelerator", {"GPU-shared"}, "pod-b");
  addAssignment(response, "nvidia.com/gpu", {"GPU-shared"}, "pod-a");
  addAssignment(response, "nvidia.com/gpu", {"GPU-unique"}, "pod-c");
  service_.setResponse(std::move(response));
  PodResourcesClient client(socketPath_, kConfiguredResources);

  const Owners expected{{"GPU-unique", {"test-ns", "pod-c", "worker"}}};
  EXPECT_EQ(expected, owners(client));
}

TEST_F(PodResourcesClientTest, DifferentContainerOwnersAreAmbiguous) {
  v1::ListPodResourcesResponse response;
  addAssignment(response, "nvidia.com/gpu", {"GPU-a"}, "pod-a", "worker-a");
  addAssignment(response, "nvidia.com/gpu", {"GPU-a"}, "pod-a", "worker-b");
  service_.setResponse(std::move(response));
  PodResourcesClient client(socketPath_);

  EXPECT_EQ(Owners{}, owners(client));
}

TEST_F(PodResourcesClientTest, DifferentNamespaceOwnersAreAmbiguous) {
  v1::ListPodResourcesResponse response;
  addAssignment(
      response, "nvidia.com/gpu", {"GPU-a"}, "pod-a", "worker", "namespace-a");
  addAssignment(
      response, "nvidia.com/gpu", {"GPU-a"}, "pod-a", "worker", "namespace-b");
  service_.setResponse(std::move(response));
  PodResourcesClient client(socketPath_);

  EXPECT_EQ(Owners{}, owners(client));
}

TEST_F(PodResourcesClientTest, AmbiguityDoesNotSurviveTheNextListReply) {
  v1::ListPodResourcesResponse response;
  addAssignment(response, "nvidia.com/gpu", {"GPU-a"}, "pod-a");
  addAssignment(response, "example.com/accelerator", {"GPU-a"}, "pod-b");
  service_.setResponse(std::move(response));
  PodResourcesClient client(socketPath_, kConfiguredResources);
  EXPECT_EQ(Owners{}, owners(client));

  v1::ListPodResourcesResponse next;
  addAssignment(next, "nvidia.com/gpu", {"GPU-a"}, "pod-c");
  service_.setResponse(std::move(next));

  const Owners expected{{"GPU-a", {"test-ns", "pod-c", "worker"}}};
  EXPECT_EQ(expected, owners(client));
}

TEST_F(PodResourcesClientTest, FailedRpcDoesNotReturnStaleOwnersAndCanRecover) {
  v1::ListPodResourcesResponse response;
  addAssignment(response, "nvidia.com/gpu", {"GPU-a"});
  service_.setResponse(std::move(response));
  PodResourcesClient client(socketPath_, kConfiguredResources);
  const Owners initial{{"GPU-a", {"test-ns", "pod-a", "worker"}}};
  ASSERT_EQ(initial, owners(client));

  service_.setFailure(grpc::StatusCode::UNAVAILABLE);
  EXPECT_EQ(Owners{}, owners(client));

  v1::ListPodResourcesResponse next;
  addAssignment(next, "example.com/accelerator", {"GPU-b"}, "pod-b");
  service_.setResponse(std::move(next));
  const Owners expected{{"GPU-b", {"test-ns", "pod-b", "worker"}}};
  EXPECT_EQ(expected, owners(client));

  service_.setResponse({});
  EXPECT_EQ(Owners{}, owners(client));
}

TEST(FindGpuPodTest, MatchesGpuUuidDeviceId) {
  const std::unordered_map<std::string, PodInfo> gpuPods{
      {"GPU-a", {"test-ns", "pod-a", "worker"}},
  };

  const auto* pod = findGpuPod(gpuPods, "GPU-a", 3);

  ASSERT_NE(pod, nullptr);
  EXPECT_EQ("pod-a", pod->pod_name);
}

TEST(FindGpuPodTest, MatchesDeviceNodeNameByMinorNumber) {
  const std::unordered_map<std::string, PodInfo> gpuPods{
      {"nvidia2", {"test-ns", "pod-a", "worker"}},
      {"nvidia3", {"test-ns", "pod-b", "worker"}},
  };

  const auto* pod = findGpuPod(gpuPods, "GPU-not-advertised", 3);

  ASSERT_NE(pod, nullptr);
  EXPECT_EQ("pod-b", pod->pod_name);
}

TEST(FindGpuPodTest, NoMatchWithoutAdvertisedUuidOrMinorNumber) {
  const std::unordered_map<std::string, PodInfo> gpuPods{
      {"nvidia0", {"test-ns", "pod-a", "worker"}},
  };

  EXPECT_EQ(nullptr, findGpuPod(gpuPods, "GPU-a", std::nullopt));
  EXPECT_EQ(nullptr, findGpuPod(gpuPods, "", 1));
}

TEST_F(PodResourcesClientTest, DeviceNameAssignmentsJoinByMinorNumber) {
  v1::ListPodResourcesResponse response;
  addAssignment(response, "nvidia.com/gpu", {"nvidia0", "nvidia1"}, "pod-a");
  service_.setResponse(std::move(response));
  PodResourcesClient client(socketPath_);

  const auto gpuPods = client.listGpuPods();
  const auto* pod = findGpuPod(gpuPods, "GPU-uuid-of-minor-1", 1);

  ASSERT_NE(pod, nullptr);
  EXPECT_EQ("pod-a", pod->pod_name);
}

TEST_F(PodResourcesClientTest, CollectsDraClaimsFromConfiguredDriver) {
  v1::ListPodResourcesResponse response;
  addDraClaim(response, "gpu.nvidia.com", "node-a", "gpu-0", "pod-a");
  addDraClaim(response, "example.com/nic", "node-a", "nic-0", "pod-b");
  addAssignment(response, "nvidia.com/gpu", {"GPU-b"}, "pod-c");
  service_.setResponse(std::move(response));
  PodResourcesClient client(socketPath_, "nvidia.com/gpu", "gpu.nvidia.com");

  const auto assignments = client.listGpuAssignments();

  ASSERT_EQ(1, assignments.byDraDevice.size());
  EXPECT_EQ("pod-a", assignments.byDraDevice.at({"node-a", "gpu-0"}).pod_name);
  const Owners expectedDevicePlugin{{"GPU-b", {"test-ns", "pod-c", "worker"}}};
  EXPECT_EQ(expectedDevicePlugin, owners(client));
}

TEST_F(PodResourcesClientTest, DraClaimSharedByContainersOfOnePodIsAttributed) {
  v1::ListPodResourcesResponse response;
  auto* pod = response.add_pod_resources();
  pod->set_name("pod-a");
  pod->set_namespace_("test-ns");
  for (const auto* name : {"server", "sidecar"}) {
    auto* container = pod->add_containers();
    container->set_name(name);
    auto* claim = container->add_dynamic_resources()->add_claim_resources();
    claim->set_driver_name("gpu.nvidia.com");
    claim->set_pool_name("node-a");
    claim->set_device_name("gpu-0");
  }
  addDraClaim(response, "gpu.nvidia.com", "node-a", "gpu-1", "pod-b");
  addDraClaim(response, "gpu.nvidia.com", "node-a", "gpu-1", "pod-c");
  service_.setResponse(std::move(response));
  PodResourcesClient client(socketPath_, "nvidia.com/gpu", "gpu.nvidia.com");

  const auto assignments = client.listGpuAssignments();

  ASSERT_EQ(1, assignments.byDraDevice.size());
  const auto& owner = assignments.byDraDevice.at({"node-a", "gpu-0"});
  EXPECT_EQ("pod-a", owner.pod_name);
  EXPECT_EQ("server", owner.container_name);
}

TEST_F(PodResourcesClientTest, DraClaimsIgnoredWithoutConfiguredDriver) {
  v1::ListPodResourcesResponse response;
  addDraClaim(response, "gpu.nvidia.com", "node-a", "gpu-0");
  service_.setResponse(std::move(response));
  PodResourcesClient client(socketPath_);

  EXPECT_TRUE(client.listGpuAssignments().byDraDevice.empty());
}

} // namespace
} // namespace dynolog::k8s
