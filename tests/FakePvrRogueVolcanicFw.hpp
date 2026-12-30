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

// Host tests only: a model of a PowerVR Volcanic firmware as the host sees it, written from docs/Hardware/Imagination/PowerVrRogue.Volcanic.md (sections 8,
// 9, 14 and 15) and the offsets typed below from PowerVrRogue.VolcanicFirmwareInterface.md, not from the driver's generated header. It reaches memory as
// the firmware processor does: a firmware address becomes a heap offset by the processor's rule (META: (address & ~0xE0000000) - 0x10000000; RISC-V:
// regions 4 (uncached) and 12 (cached) of section 8), then a physical address by walking the page tables from the catalogue, with the Volcanic entry
// layout (no SLC-bypass bit; on MH_PARITY cores bit 63 the parity of virtual ^ physical, the DDK's rule).
//
// boot() checks what section 8 says the host fills in, then sets bFirmwareStarted, fills the compatibility block, writes the boot stage to SCRATCH14
// and reports IDLE. process_kccb() runs the 1024-slot kernel CCB of 112-byte commands (MMUCACHE writes its sync value; POW answers through the power-sync
// word and SYSDATA.ePowState; NUM_UNITS_CHANGE must come while FORCED_IDLE); push_fwccb() writes a firmware CCB command, counts an interrupt in OSDATA and
// raises IRQ_OS0_EVENT_STATUS. power_lost() forgets what the running firmware held (the objects in memory stay, as the document says they do across a
// power cycle); at a later boot the CCB offsets need not be 0, but the kernel CCB must be empty.
//
// Assumptions (the document leaves them open): IRQ_OS0_EVENT_CLEAR clears the SOURCE bits written 1; EVENT_CLEAR and FAULT_FW_CLEAR clear the bits
// written 1; a POW request is answered at once.
#pragma once
#include <stdint.h>
#include <string.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "RegisterModel.hpp"

namespace pvrtest {

class FakePvrRogueVolcanicFw {
 public:
  // Offsets of the companion (default DDK build), typed here so that the model does not share the driver's tables.
  struct Layout {
    // OSINIT
    uint32_t os_kccb_ctl = 0x0, os_kccb = 0x4, os_kccb_rtn = 0x8, os_fwccb_ctl = 0xC, os_fwccb = 0x10, os_hwr = 0x1C, os_osdata = 0x24;
    uint32_t os_checks = 0x28, os_gpu_util = 0x78;
    // SYSINIT
    uint32_t sys_fault = 0x0, sys_pds = 0x8, sys_usc = 0x10, sys_fbcdc = 0x18, sys_fbcdc_large = 0x20, sys_texture = 0x28, sys_pds_indirect = 0x30;
    uint32_t sys_runtime_cfg = 0x90, sys_tracebuf = 0x94, sys_sysdata = 0x98, sys_regcfg = 0x9C, sys_started = 0xB8, sys_marker = 0x140;
    // SYSDATA / OSDATA (two-thread layout; one-thread differs only after the poll arrays and in OSDATA after the interrupt counts)
    uint32_t pow_state = 0x8;
    uint32_t irq_count = 0x230, kccb_executed = 0x238, power_sync = 0x23C;   // two threads
    uint32_t tracebuf_spaces = 0x8, tracebuf_space_bytes = 424, tracebuf_size = 0x358;
  };

  FakePvrRogueVolcanicFw(bool riscv, uint32_t threads, bool parity, drivertest::RegisterModel& regs, drivertest::DmaArena& arena)
      : riscv_(riscv), threads_(threads), parity_(parity), regs_(regs), arena_(arena) {
    if (threads == 1) {
      layout_.irq_count = 0x230;
      layout_.kccb_executed = 0x234;
      layout_.power_sync = 0x238;
      layout_.tracebuf_size = 0x1B0;
    }
    regs_.define(kIrqOs0Status).on_read([this](uint64_t) { return uint64_t{irq_source_}; });
    regs_.define(kIrqOs0Clear).on_write([this](uint64_t v) { irq_source_ &= ~static_cast<uint32_t>(v & 3); ++irq_clears; });
    regs_.define(kEventStatus).on_read([this](uint64_t) { return uint64_t{event_status_}; });
    regs_.define(kEventClear).on_write([this](uint64_t v) { event_status_ &= ~static_cast<uint32_t>(v); });
    regs_.define(kScratch14).on_read([this](uint64_t) { return uint64_t{boot_stage}; });
    regs_.define(kMtsSchedule).on_write([this](uint64_t v) {
      ++kicks_;
      if (v != 0) violation("MTS_SCHEDULE written with " + std::to_string(v) + ", not 0");
      if (auto_run) process_kccb();
    });
  }

  static constexpr uint32_t kIrqOs0Status = 0x0BD0, kIrqOs0Clear = 0x0BE0, kEventStatus = 0x0130, kEventClear = 0x0138, kScratch14 = 0x0870,
                            kMtsSchedule = 0x0B00;

  void set_catalogue(uint64_t catalogue) { catalogue_ = catalogue; }

  // --- Switches.
  bool auto_run = true;
  bool stalled = false;
  bool bindless = false;               // the core has BINDLESS_IMAGE_AND_TEXTURE_STATE (SYSINIT FBCDC / texture bases expected)
  uint32_t all_spu = 1;                // (1 << NUM_SPU) - 1
  uint32_t boot_stage = 0;             // SCRATCH14
  uint32_t cleanup_busy = 0;
  bool skip_power_sync = false;
  uint32_t refuse_force_idle = 0;      // the next n FORCE_IDLE requests are answered with the state unchanged (busy)
  bool refuse_off = false;             // OFF_REQ answered with the state unchanged
  // What boot() writes to the compatibility block.
  uint32_t fw_ddk_version = (26u << 16) | 1, fw_ddk_build = 0, fw_build_options = 1u << 4;
  uint64_t fw_bvnc = 0;
  bool fill_compat = true;

  // --- What it saw.
  struct Command {
    uint32_t type;
    std::vector<uint8_t> bytes;
    uint32_t u32(uint32_t payload_offset) const { uint32_t v; memcpy(&v, bytes.data() + 8 + payload_offset, 4); return v; }
    uint64_t u64(uint32_t payload_offset) const { uint64_t v; memcpy(&v, bytes.data() + 8 + payload_offset, 8); return v; }
    uint8_t u8(uint32_t payload_offset) const { return bytes[8 + payload_offset]; }
  };
  std::vector<Command> commands;
  std::vector<uint32_t> mmu_flushes;
  std::vector<std::pair<uint32_t, uint32_t>> unit_changes;   // {SPU mask, RAC mask}
  uint32_t irq_clears = 0;
  const std::vector<std::string>& violations() const { return violations_; }
  uint32_t kicks() const { return kicks_; }
  bool booted() const { return booted_; }
  uint32_t boots() const { return boots_; }
  // The core's power was cut, or the processor was held in reset again.
  void power_lost() {
    booted_ = false;
    irq_source_ = event_status_ = 0;
  }
  uint32_t pow() { return sysdata_ ? fw_read32(sysdata_, layout_.pow_state) : 0; }

  // --- Memory as the firmware sees it.
  uint64_t heap_offset(uint32_t fw) {
    if (riscv_) {
      const uint32_t region = fw >> 28;
      if (region != 4 && region != 12) violation("RISC-V firmware address in region " + std::to_string(region) + ", not 4 or 12");
      return fw & 0x0FFFFFFFu;
    }
    return uint64_t(fw & ~0xE0000000u) - 0x10000000u;
  }
  uint8_t* at_offset(uint64_t off, uint64_t bytes) {
    if (off >= kHeapSize || bytes > kHeapSize - off) return fail("heap offset outside the heap");
    const uint64_t va = 0xE1C0000000ull + off;
    const uint32_t pce = load32(catalogue_ + ((va >> 30) & 0x3FF) * 4);
    if ((pce & 1) == 0) return fail("firmware PC entry not valid");
    const uint64_t pde = load64((uint64_t(pce >> 4) << 12) + ((va >> 21) & 0x1FF) * 8);
    if ((pde & 1) == 0) return fail("firmware PD entry not valid");
    const uint64_t pte = load64((pde & 0xFF'FFFF'F000ull) + ((va >> 12) & 0x1FF) * 8);
    if ((pte & 1) == 0) return fail("firmware PT entry not valid");
    if ((pte & (1ull << 62)) == 0) violation("firmware page without PM/META protect");
    if (pte & (1ull << 3)) violation("Volcanic page-table entry with bit 3 (Rogue's SLC bypass) set");
    const uint64_t page = pte & 0xFF'FFFF'F000ull;
    if (parity_) {
      const uint64_t want = static_cast<uint64_t>(__builtin_popcountll((va & ~0xFFFull) ^ page) & 1);
      if ((pte >> 63) != want) violation("PT_PARITY wrong");
    } else if (pte >> 63) {
      violation("PT_PARITY set on a core without MH_PARITY");
    }
    const uint64_t physical = page | (va & 0xFFF);
    if ((physical & 0xFFF) + bytes > 4096) {
      uint8_t* first = reinterpret_cast<uint8_t*>(physical);
      const uint64_t next = (off | 0xFFF) + 1;
      uint8_t* rest = at_offset(next, bytes - (next - off));
      if (rest == nullptr) return nullptr;
      if (rest != first + (next - off)) return fail("firmware object not contiguous");
      return first;
    }
    if (!arena_.device_range_ok(physical, bytes)) return fail("firmware access outside live device memory");
    return reinterpret_cast<uint8_t*>(physical);
  }
  uint8_t* at_fw(uint32_t fw, uint64_t bytes) {
    if (fw == 0) return fail("firmware address 0");
    if (riscv_ && (fw >> 28) != 4) violation("interface object given a cached RISC-V address");
    if (!riscv_ && (fw & 0xE0000000u) != 0xE0000000u) violation("interface object given a cached META address");
    return at_offset(heap_offset(fw), bytes);
  }
  uint32_t fw_read32(uint32_t fw, uint32_t at = 0) {
    uint8_t* p = at_fw(fw + at, 4);
    return p ? load32(reinterpret_cast<uint64_t>(p)) : 0;
  }
  void fw_write32(uint32_t fw, uint32_t at, uint32_t v) {
    uint8_t* p = at_fw(fw + at, 4);
    if (p) memcpy(p, &v, 4);
  }
  uint8_t* osinit() { return at_offset(kConfig + 64 * 1024, 128); }
  uint8_t* sysinit() { return at_offset(kConfig + 128 * 1024, 544); }
  uint32_t osinit32(uint32_t at) { uint8_t* p = osinit(); return p ? load32(reinterpret_cast<uint64_t>(p) + at) : 0; }
  uint32_t sysinit32(uint32_t at) { uint8_t* p = sysinit(); return p ? load32(reinterpret_cast<uint64_t>(p) + at) : 0; }
  uint64_t sysinit64(uint32_t at) { uint8_t* p = sysinit(); return p ? load64(reinterpret_cast<uint64_t>(p) + at) : 0; }

  bool boot() {
    const size_t before = violations_.size();
    const Layout& l = layout_;
    if (sysinit32(l.sys_marker) != 1) violation("SYSINIT ui32MarkerVal is not 1");
    if (sysinit64(l.sys_pds) != 0xDA00000000ull) violation("sPDSExecBase");
    if (sysinit64(l.sys_usc) != 0xE000000000ull) violation("sUSCExecBase");
    if (sysinit64(l.sys_pds_indirect) != 0xED00000000ull) violation("sPDSIndirectHeapBase");
    if (sysinit64(l.sys_fbcdc) != (bindless ? 0xEC00000000ull : 0)) violation("sFBCDCStateTableBase");
    if (sysinit64(l.sys_fbcdc_large) != (bindless ? 0xEC40000000ull : 0)) violation("sFBCDCLargeStateTableBase");
    if (sysinit64(l.sys_texture) != (bindless ? 0xF000000000ull : 0)) violation("sTextureHeapBase");
    const uint64_t fault = sysinit64(l.sys_fault);
    if (!arena_.device_range_ok(fault, 4096)) violation("fault page not in device memory");
    if (osinit32(l.os_checks) != 3 || osinit32(l.os_checks + 0x10) != 3) violation("compatibility-check layout version is not 3");
    kccb_ctl_ = osinit32(l.os_kccb_ctl);
    kccb_ = osinit32(l.os_kccb);
    rtn_ = osinit32(l.os_kccb_rtn);
    fwccb_ctl_ = osinit32(l.os_fwccb_ctl);
    fwccb_ = osinit32(l.os_fwccb);
    osdata_ = osinit32(l.os_osdata);
    sysdata_ = sysinit32(l.sys_sysdata);
    if (osinit32(l.os_hwr) == 0 || !at_fw(osinit32(l.os_hwr), 2464)) violation("HWR info buffer");
    if (osinit32(l.os_gpu_util) == 0 || !at_fw(osinit32(l.os_gpu_util), 10256)) violation("GPU utilisation block");
    if (!at_fw(kccb_, 1024 * 112) || !at_fw(rtn_, 1024 * 4) || !at_fw(fwccb_, 32 * 112)) violation("CCB objects too small");
    check_ccb(kccb_ctl_, 1024, "KCCB");
    check_ccb(fwccb_ctl_, 32, "FWCCB");
    if (boots_ != 0 && fw_read32(kccb_ctl_, 0) != fw_read32(kccb_ctl_, 4)) violation("KCCB not empty at a later boot");
    if (fw_read32(osdata_, l.power_sync) == 0) violation("OSDATA sPowerSync is 0");
    const uint32_t runtime = sysinit32(l.sys_runtime_cfg);
    const uint32_t units = fw_read32(runtime, 0x14);
    if (units == 0 || (units & ~all_spu) != 0) violation("RUNTIME_CFG ui32PowUnitsState is not a non-zero subset of the SPUs");
    const uint32_t trace = sysinit32(l.sys_tracebuf);
    if (fw_read32(trace, l.tracebuf_size) == 0) violation("trace buffer size 0");
    for (uint32_t t = 0; t < threads_; ++t) {
      const uint32_t buffer = fw_read32(trace, l.tracebuf_spaces + t * l.tracebuf_space_bytes + 8);
      if (buffer == 0 || !at_fw(buffer, fw_read32(trace, l.tracebuf_size) * 4)) violation("trace buffer of thread " + std::to_string(t));
    }
    if (sysinit32(l.sys_regcfg) == 0 || !at_fw(sysinit32(l.sys_regcfg), 12296)) violation("register-configuration lists");
    if (violations_.size() != before) return false;
    uint8_t* sys = sysinit();
    sys[l.sys_started] = 1;
    if (fill_compat) {
      uint8_t* os = osinit();
      memcpy(os + l.os_checks + 0x18, &fw_bvnc, 8);              // sFWBVNC.ui64BVNC
      memcpy(os + l.os_checks + 0x20, &fw_ddk_version, 4);
      memcpy(os + l.os_checks + 0x24, &fw_ddk_build, 4);
      memcpy(os + l.os_checks + 0x28, &fw_build_options, 4);
      os[l.os_checks + 0x38] = 1;                                 // bUpdated
    }
    fw_write32(sysdata_, l.pow_state, 3);   // IDLE
    boot_stage = 13;                        // FW_BOOT_INIT_DONE
    booted_ = true;
    ++boots_;
    return true;
  }

  void process_kccb() {
    if (!booted_ || stalled) return;
    const uint32_t mask = 1023;
    for (uint32_t guard = 0; guard < 2048; ++guard) {
      const uint32_t read = fw_read32(kccb_ctl_, 4);
      const uint32_t write = fw_read32(kccb_ctl_, 0);
      if (read == write) return;
      if (read > mask || write > mask) return violation("KCCB offset outside the ring");
      uint8_t* slot = at_fw(kccb_ + read * 112, 112);
      if (!slot) return;
      Command command{load32(reinterpret_cast<uint64_t>(slot)), std::vector<uint8_t>(slot, slot + 112)};
      if ((command.type & 0xFFFF0000u) != 0x2ABC0000u) violation("KCCB command without the 0x2ABC magic");
      if (fw_read32(rtn_, read * 4) != 0) violation("KCCB return slot not zeroed before the command was published");
      uint32_t rtn = 1;
      execute(command, &rtn);
      commands.push_back(std::move(command));
      fw_write32(rtn_, read * 4, rtn);
      fw_write32(kccb_ctl_, 4, (read + 1) & mask);
      fw_write32(osdata_, layout_.kccb_executed, fw_read32(osdata_, layout_.kccb_executed) + 1);
    }
  }

  // A firmware CCB command; thread `thread` counts the interrupt it raises. False if the ring is full.
  bool push_fwccb(uint32_t type, const std::vector<uint8_t>& payload = {}, uint32_t thread = 0) {
    const uint32_t read = fw_read32(fwccb_ctl_, 4);
    const uint32_t write = fw_read32(fwccb_ctl_, 0);
    if (((write + 1) & 31) == read) return false;
    uint8_t* slot = at_fw(fwccb_ + write * 112, 112);
    if (!slot) return false;
    memset(slot, 0, 112);
    memcpy(slot, &type, 4);
    if (!payload.empty()) memcpy(slot + 8, payload.data(), payload.size() < 104 ? payload.size() : 104);
    fw_write32(fwccb_ctl_, 0, (write + 1) & 31);
    raise_interrupt(thread);
    return true;
  }
  void raise_interrupt(uint32_t thread = 0) {
    fw_write32(osdata_, layout_.irq_count + thread * 4, fw_read32(osdata_, layout_.irq_count + thread * 4) + 1);
    irq_source_ |= 1;
  }
  void raise_safety(uint32_t bits) { event_status_ |= bits; }
  uint32_t fwccb_read_offset() { return fw_read32(fwccb_ctl_, 4); }

 private:
  static constexpr uint64_t kHeapSize = 32ull << 20, kConfig = kHeapSize - 192 * 1024;

  void execute(const Command& c, uint32_t* rtn) {
    switch (c.type) {
      case 0x2ABC0066u: {   // MMUCACHE
        const uint32_t flags = c.u32(0);
        if (flags & 0x18) violation("MMUCACHE with Rogue TLB bits on Volcanic");
        mmu_flushes.push_back(flags);
        fw_write32(c.u32(4), 0, c.u32(8));
        break;
      }
      case 0x2ABC0069u:   // CLEANUP
        if (cleanup_busy) {
          --cleanup_busy;
          *rtn |= 2;
        }
        break;
      case 0x2ABC00C8u: {   // POW
        const uint32_t type = c.u32(0);
        uint32_t state = pow();
        if (type == 1) state = refuse_off ? state : 0;                  // OFF_REQ
        else if (type == 2 && c.u32(4) == 1 && refuse_force_idle) --refuse_force_idle;   // FORCE_IDLE refused (busy)
        else if (type == 2 && c.u32(4) == 3) {}                         // HOST_TIMEOUT: the host stopped waiting
        else if (type == 2) state = c.u32(4) == 1 ? 2 : 3;              // FORCE_IDLE / cancel
        else if (type == 3) {                                           // NUM_UNITS_CHANGE
          if (state != 2) violation("NUM_UNITS_CHANGE while not FORCED_IDLE");
          if (c.u32(4) == 0 || (c.u32(4) & ~all_spu)) violation("NUM_UNITS_CHANGE with a bad SPU mask");
          const uint32_t runtime = sysinit32(layout_.sys_runtime_cfg);
          if (fw_read32(runtime, 0x14) != c.u32(4)) violation("RUNTIME_CFG ui32PowUnitsState not stored before NUM_UNITS_CHANGE");
          unit_changes.push_back({c.u32(4), c.u32(8)});
        } else if (type != 4) {
          violation("POW of unknown type " + std::to_string(type));
        }
        fw_write32(sysdata_, layout_.pow_state, state);
        if (!skip_power_sync) fw_write32(fw_read32(osdata_, layout_.power_sync), 0, 1);
        break;
      }
      default: break;
    }
  }
  void check_ccb(uint32_t ctl, uint32_t slots, const char* name) {
    if (ctl == 0) return violation(std::string(name) + " control address 0");
    if (fw_read32(ctl, 8) != slots - 1) violation(std::string(name) + " wrap mask");
    if (boots_ == 0 && (fw_read32(ctl, 0) != 0 || fw_read32(ctl, 4) != 0)) violation(std::string(name) + " offsets not 0 at the first boot");
  }
  static uint32_t load32(uint64_t address) { uint32_t v; memcpy(&v, reinterpret_cast<const void*>(address), 4); return v; }
  static uint64_t load64(uint64_t address) { uint64_t v; memcpy(&v, reinterpret_cast<const void*>(address), 8); return v; }
  uint8_t* fail(const std::string& text) {
    violation(text);
    return nullptr;
  }
  void violation(const std::string& text) { violations_.push_back(text); }

  bool riscv_;
  uint32_t threads_;
  bool parity_;
  drivertest::RegisterModel& regs_;
  drivertest::DmaArena& arena_;
  Layout layout_;
  uint64_t catalogue_ = 0;
  uint32_t kccb_ctl_ = 0, kccb_ = 0, rtn_ = 0, fwccb_ctl_ = 0, fwccb_ = 0, osdata_ = 0, sysdata_ = 0;
  uint32_t irq_source_ = 0, event_status_ = 0;
  uint32_t kicks_ = 0;
  bool booted_ = false;
  uint32_t boots_ = 0;
  std::vector<std::string> violations_;
};

}  // namespace pvrtest
