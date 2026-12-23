/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

// The secure world (TrustZone peripheral authentication) for the A5xx zap-shader tests: records every call in order with its arguments and the
// metadata it was given, and answers as the test says.
//
// Assumptions of this model: a call answers what the test set for it; nothing is verified (the real secure world checks the signature).
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxZap.hpp"

namespace drivertest {

class FakeAdrenoA5xxSecureWorld final : public hardware::adreno_a5xx::IAdrenoA5xxSecureWorld {
 public:
  using PasStatus = hardware::adreno_a5xx::PasStatus;
  bool available = true;
  PasStatus init_result = PasStatus::Ok, mem_result = PasStatus::Ok, auth_result = PasStatus::Ok, resume_result = PasStatus::Ok;
  std::vector<std::string> calls;
  std::vector<uint8_t> metadata;

  bool pas_available() override { return available; }
  PasStatus init_image(uint32_t pas_id, ConstByteView data) override {
    calls.push_back("init " + std::to_string(pas_id) + " " + std::to_string(data.size()));
    metadata.assign(data.begin(), data.end());
    return init_result;
  }
  PasStatus mem_setup(uint32_t pas_id, uint64_t physical, uint64_t bytes) override {
    char text[96];
    snprintf(text, sizeof text, "mem %u 0x%llx 0x%llx", pas_id, (unsigned long long)physical, (unsigned long long)bytes);
    calls.push_back(text);
    return mem_result;
  }
  PasStatus auth_and_reset(uint32_t pas_id) override {
    calls.push_back("auth " + std::to_string(pas_id));
    return auth_result;
  }
  PasStatus set_remote_state(uint32_t state, uint32_t pas_id) override {
    calls.push_back("resume " + std::to_string(state) + " " + std::to_string(pas_id));
    return resume_result;
  }
};

}  // namespace drivertest
