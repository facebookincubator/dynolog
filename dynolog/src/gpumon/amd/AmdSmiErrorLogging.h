/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#pragma once

#include <gflags/gflags.h>
#include <string>

#include "amd_smi/amdsmi.h" // @manual=fbsource//third-party/rocm:amd_smi-lazy

DECLARE_bool(amdsmi_verbose_errors);

namespace dynolog::gpumon::detail {

using AmdSmiStatusDecoder = amdsmi_status_t (*)(amdsmi_status_t, const char**);

bool checkAmdSmiStatus(
    amdsmi_status_t status,
    const char* apiName,
    AmdSmiStatusDecoder decoder = nullptr);
void logAmdSmiDiagnostic(const char* operation, const std::string& message);

} // namespace dynolog::gpumon::detail
