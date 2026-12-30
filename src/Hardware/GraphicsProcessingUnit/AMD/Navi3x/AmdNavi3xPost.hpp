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

// POSTing a GC 11 GPU (AmdgpuCore.md 7.4, 7.5; AtomBios.md 6.1, 7.4 to 7.6) through the AtomBios unit's interpreter over the video BIOS of
// AmdNavi3xVbios:
//
//   - AmdNavi3xAtomHost: what the interpreter reaches on the GPU (AtomBios.md 6.1): registers by dword index through AmdCoreMmio (past the
//     register window through the PCIE pair), the GPU's own PCI configuration space through the PCI bus (1, 2 or 4 bytes inside one dword;
//     a narrow write is a read-modify-write of its dword with the write-one-to-clear status half of the command dword written as 0, so no
//     status bit is cleared by accident), and no PLL or MC space (amdgpu has neither accessor on any chip: the interpreter counts such
//     accesses);
//   - AmdNavi3xPost: the interpreter built on first use with the FB scratch size of AtomBios.md 7.5 (plan_scratch), and
//       post_after_reset()  rule 4 of AmdgpuCore.md 7.5: ASIC_Init unconditionally, memflag 0, the engine-hung flag cleared after it
//                           (amd_atom::post_after_reset); the PSP bootloader wait comes before it, from the reset itself;
//       post_if_needed()    rule 5: BIOS_SCRATCH_7 bit 9 clear means "not posted": the PSP bootloader awaited (the GC 11 paragraph),
//                           then ASIC_Init (amd_atom::post_on_resume, which makes the test and the call).
//
// Threads: the calls come from device start and the reset path, one at a time.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomInterpreter.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPost.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xReset.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xVbios.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_navi3x {

inline constexpr uint32_t kPciConfigBytes = 4096;   // PCI Express extended configuration space

class AmdNavi3xAtomHost final : public amd_atom::IAmdAtomHost {
 public:
  // `bus` may be null: configuration accesses then fail (and are counted by the interpreter).
  AmdNavi3xAtomHost(amd_core::AmdCoreMmio& mmio, const IPciBus* bus, PciAddress address) : mmio_(mmio), bus_(bus), address_(address) {}

  uint32_t read_register(uint32_t index) override { return mmio_.read(index); }
  void write_register(uint32_t index, uint32_t value) override { mmio_.write(index, value); }
  bool read_pll(uint8_t, uint32_t*) override { return false; }
  bool write_pll(uint8_t, uint32_t) override { return false; }
  bool read_mc(uint8_t, uint32_t*) override { return false; }
  bool write_mc(uint8_t, uint32_t) override { return false; }
  bool read_config(uint32_t offset, uint8_t bytes, uint32_t* value) override;
  bool write_config(uint32_t offset, uint8_t bytes, uint32_t value) override;

 private:
  amd_core::AmdCoreMmio& mmio_;
  const IPciBus* bus_;
  PciAddress address_;
};

enum class PostStatus : uint8_t {
  kNotRun,
  kPosted,
  kNotNeeded,     // post_if_needed: BIOS_SCRATCH_7 says the GPU is posted
  kNoImage,       // no video BIOS
  kNoMemory,      // the interpreter's scratch or workspace
  kBadImage,      // plan_scratch refused the image
  kBootloader,    // the PSP bootloader did not become ready
  kFailed,        // ASIC_Init failed (result().run says where)
};
const char* post_status_name(PostStatus status);

class AmdNavi3xPost final : public IAsicPost {
 public:
  // `vbios` may be null (no image: every post fails with kNoImage). All references outlive this object.
  AmdNavi3xPost(const AmdNavi3xVbios* vbios, amd_core::AmdCoreMmio& mmio, const IPciBus* bus, PciAddress address, IResetHost& reset_host,
                driver::ITimeSource& time, allocators::IAllocator& allocator)
      : vbios_(vbios), host_(mmio, bus, address), reset_host_(reset_host), time_(time), allocator_(allocator) {}
  AmdNavi3xPost(const AmdNavi3xPost&) = delete;
  AmdNavi3xPost& operator=(const AmdNavi3xPost&) = delete;

  [[nodiscard]] bool post_after_reset() override;
  // True when the GPU is posted afterwards (it was, or ASIC_Init made it so).
  [[nodiscard]] bool post_if_needed();

  PostStatus status() const { return status_; }
  const amd_atom::AtomPostResult& result() const { return result_; }
  uint32_t posts() const { return posts_; }

 private:
  [[nodiscard]] bool ready_interpreter();
  [[nodiscard]] bool finish(const amd_atom::AtomPostResult& result);

  const AmdNavi3xVbios* vbios_;
  AmdNavi3xAtomHost host_;
  IResetHost& reset_host_;
  driver::ITimeSource& time_;
  allocators::IAllocator& allocator_;
  UniquePointer<amd_atom::AmdAtomInterpreter> interpreter_;
  amd_atom::AtomPostPlan plan_;
  amd_atom::AtomPostResult result_;
  PostStatus status_ = PostStatus::kNotRun;
  uint32_t posts_ = 0;
};

}  // namespace hardware::amd_navi3x
