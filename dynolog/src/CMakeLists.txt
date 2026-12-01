# Copyright (c) Meta Platforms, Inc. and affiliates.
#
# This source code is licensed under the MIT license found in the
# LICENSE file in the root directory of this source tree.

cmake_minimum_required(VERSION 3.16)
add_definitions(-DDYNOLOG_VERSION=${DYNOLOG_VERSION} -DDYNOLOG_GIT_REV=${DYNOLOG_GIT_REV})

message("Use Prometheus = ${USE_PROMETHEUS}")
message("Use OTLP = ${USE_OTLP}")
message("Use ODS Graph API = ${USE_ODS_GRAPH_API}")
message("Use K8s pod-resources = ${USE_K8S_PODRESOURCES}")
message("Use TPU = ${USE_TPU}")
message("Use AMD GPU = ${USE_AMD_GPU}")

# our build script will first create a src/ dir where all source code will exist
file(GLOB dynolog_src "*.h" "*.cpp")

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
add_compile_options("-Wall")
# Remove main and the daemon entry point from library; they have their own
# targets below.
list(REMOVE_ITEM dynolog_src
  "${CMAKE_CURRENT_SOURCE_DIR}/Main.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/Daemon.cpp")
add_library(dynolog_lib ${dynolog_src})

if(USE_ODS_GRAPH_API)
  target_compile_options(dynolog_lib PUBLIC "-DUSE_GRAPH_ENDPOINT")
endif()

if(USE_PROMETHEUS)
  find_package(prometheus-cpp CONFIG REQUIRED)
  add_definitions(-DUSE_PROMETHEUS)
  target_link_libraries(dynolog_lib PRIVATE prometheus-cpp::pull)
endif()

if(USE_OTEL)
  target_compile_definitions(dynolog_lib PUBLIC USE_OTEL)
  target_link_libraries(dynolog_lib PUBLIC
    opentelemetry_api
    opentelemetry_sdk
    opentelemetry_exporter_otlp_http_log
    opentelemetry_logs)
endif()

if(USE_OTLP)
  target_compile_definitions(dynolog_lib PUBLIC USE_OTLP)
  target_link_libraries(dynolog_lib PUBLIC otlp_proto)
  target_link_libraries(dynolog_lib PUBLIC CURL::libcurl)
endif()

target_link_libraries(dynolog_lib PUBLIC Monitor)
target_link_libraries(dynolog_lib PUBLIC BuiltinMetrics)
target_link_libraries(dynolog_lib PUBLIC metric_frame)

add_subdirectory(rpc)

add_subdirectory(ipcfabric)
target_link_libraries(dynolog_lib PUBLIC dynolog_ipcfabric_lib)

# depends on ipcfabric
add_subdirectory(tracing)
target_link_libraries(dynolog_lib PUBLIC dynolog_ipcmonitor_lib)

# K8s platform-discovery libs (no-op unless USE_K8S_PODRESOURCES=ON).
# Must be added BEFORE gpumon so dynolog_dcgm_lib can link dynolog_k8s_lib.
add_subdirectory(k8s)

add_subdirectory(gpumon)
target_link_libraries(dynolog_lib PUBLIC dynolog_dcgm_lib "-ldl")

if(USE_AMD_GPU)
  target_compile_definitions(dynolog_lib PUBLIC USE_AMD_GPU)
  target_link_libraries(dynolog_lib PUBLIC dynolog_amd_gpu_monitor_lib)
endif()

if(USE_TPU)
  add_subdirectory(tpumon)
  target_compile_definitions(dynolog_lib PUBLIC USE_TPU)
  target_link_libraries(dynolog_lib PRIVATE dynolog_tpu_lib)
endif()

add_subdirectory(rdmamon)
target_link_libraries(dynolog_lib PUBLIC dynolog_rdmamon_lib)

add_subdirectory(metric_frame)

# The daemon entry point is a library so that builds with their own main()
# can call runDynolog() with extra monitors (see Daemon.h).
add_library(dynolog_daemon Daemon.cpp)
target_link_libraries(dynolog_daemon PUBLIC dynolog_lib dynolog_rpc_lib)

add_executable(dynolog Main.cpp)
target_link_libraries(dynolog PRIVATE dynolog_daemon)
