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

// The A8xx unit's registration (AdrenoA8xxRegistration.cpp; docs/Hardware/Qualcomm/AdrenoA8xx.md sections 1, 4 and 7).
//
// The GPU needs SoC services that DriverServices does not carry: the GMU's memory on its own SMMU stream, the GPU's context bank in the Adreno
// SMMU, cmd-db, the secure world, the LLCC, the OPP tables and the speed-bin fuse, the UBWC values of the SoC and the zap-shader node. A SoC
// support unit provides them through IAdrenoA8xxSoc, installed with set_adreno_a8xx_soc() before the registry binds (an integration request in the
// status file). Without a provider the instance's start() fails with a status that says so; it never pretends to run.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxResources.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Compiler.hpp"

namespace hardware::adreno_a8xx {

// What the SoC gives one GPU. The registration fills in the parts it owns itself (the nodes, the resource control) after bind() returns.
struct SocBinding {
  GmuSoc soc;                                    // memory, command_db (required), secure, llcc, domains, interconnect, OPPs, supported_hw, mmu500
  driver::IRegisterSpace* smmu_bank = nullptr;   // the GPU's context bank (required)
  UbwcPlatform ubwc;
  ZapNode zap;
  uint32_t ias = 48;
  bool coherent_walk = false;
  PreemptConfig preempt;
};

class IAdrenoA8xxSoc {
 public:
  // The services for the GPU behind `gpu` (with its collected resources). False: this SoC has none for it (the start fails, naming it).
  [[nodiscard]] virtual bool bind(const driver::PlatformDevice& gpu, const Resources& resources, SocBinding* out) = 0;
  // The GPU stopped: what bind() handed out is no longer used.
  virtual void unbind(const driver::PlatformDevice& gpu) = 0;

 protected:
  IAdrenoA8xxSoc() = default;
  ~IAdrenoA8xxSoc() = default;
};

// Installs (or with nullptr removes) the SoC provider. Called by the SoC support unit before the registry binds the GPU, and not while an
// instance starts or stops.
void set_adreno_a8xx_soc(IAdrenoA8xxSoc* soc);

void register_adreno_a8xx(driver::DriverRegistry& registry);

// The Ir3 shader backend for an A8xx chip id (with the slice nibble, as AdrenoA8xxDevice::chip_id() gives it); empty when the Ir3 table does
// not list the chip or it is not an A8xx.
UniquePointer<adreno_ir3::AdrenoIr3ShaderBackend> make_a8xx_shader_backend(allocators::IAllocator& allocator, uint32_t chip_id);

// The device behind an instance this unit's factory made (its state() says whether it runs: Off before start() and after stop()).
AdrenoA8xxDevice* adreno_a8xx_device(driver::IDriverInstance& instance);

}  // namespace hardware::adreno_a8xx
