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

// Host tests only: a model of the PowerVR Rogue firmware as the host sees it, written from docs/Hardware/Imagination/PowerVrRogue.md (sections 6, 8, 9,
// 14 and 15) and its structure tables, not from the driver. It reaches memory the way the firmware processor does: a firmware address is turned into a
// heap offset by the processor's rule of section 6, then into a physical address by walking the GPU page tables from the catalogue (META, RISC-V) or
// the MIPS firmware page table; every access is checked against the DMA arena. It finds its structures from the config area at the top of the heap
// (OS init at + 64 KiB, system init at + 128 KiB), exactly where the firmware looks.
//
// What it does: boot() checks what section 8 says the host fills in and sets sysinit.firmware_started; process_kccb() executes kernel CCB commands
// from read_offset to write_offset (MMUCACHE writes the sync value, POW writes the power-sync word and pow_state, CLEANUP may answer CLEANUP_BUSY, every
// command bumps osdata.kccb_cmds_executed and sets its return slot); push_fwccb() writes a firmware CCB command and raises the firmware interrupt; the
// interrupt and safety-event registers behave as section 14 describes. A write of MTS_SCHEDULE runs process_kccb() when `auto_run` is set.
// KICK and COMBINED_GEOM_FRAG_KICK (section 10) make it run that common context's client CCB from its read offset to the kicked write offset: PADDING
// skipped (it must reach the end of the ring), FENCE / FENCE_PR wait until every UFO word has reached its value (a queue that waits stops there and
// is tried again whenever another queue moves), a job command is recorded in jobs() (at most `job_budget` of them start: a job held back stops its
// queue until run_queues() is called with budget again), UPDATE writes its UFOs and raises the firmware interrupt (the completion interrupt).
//
// Assumptions of this model (the document leaves them open):
// - META_SP_MSLVIRQSTATUS: a bit written 0 is cleared, a bit written 1 keeps its state (section 14, inferred by the document; hardware-test item 3).
// - IRQ_OS0_EVENT_CLEAR, MIPS_WRAPPER_IRQ_CLEAR, EVENT_CLEAR, SAFETY_EVENT_CLEAR and FAULT_FW_CLEAR clear the status bits written 1.
// - The firmware reads the KCCB's write offset and the host's command bytes as they are in memory once MTS_SCHEDULE is written.
// - A POW request is answered at once (power-sync word 1) with pow_state FORCED_IDLE, OFF or ON (cancel), unless `refuse_pow` is set.
// - A booted firmware with nothing to do reports pow_state IDLE (ON while `busy` is set); a cancelled forced idle goes back to the same.
// - After attach_to_start() the firmware boots when the start sequence of section 7 releases it: SOFT_RESET written 0 (META only with META_BOOT
//   MODE_EN: master boot), on RISC-V FWCORE_BOOT written 1. It then finds its page catalogue in BIF_CAT_BASE0 (META, RISC-V) or its page-table pages
//   in the MIPS boot data behind remap window 2, as the hardware does. SOFT_RESET written non-zero holds the core in reset (it stops running).
// - The kernel and firmware CCB offsets are 0 at the first boot; at a later boot (after a power cycle or a soft reset, when the objects keep their
//   contents) the kernel CCB must be empty (read offset = write offset).
// Every rule the driver breaks is a line in violations().
#pragma once
#include <stdint.h>
#include <string.h>
#include <map>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFwif.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueRegisters.hpp"

namespace pvrtest {

namespace pr = hardware::pvr_rogue;
namespace fw = hardware::pvr_rogue::fwif;

enum class FwProc { Meta, Mips, RiscV };

class FakePvrRogueFwProcessor {
 public:
  // `heap_log2` 25 (META, RISC-V) or 24 (MIPS). The catalogue (META, RISC-V) or the MIPS page-table pages are given once the host has built them.
  FakePvrRogueFwProcessor(FwProc proc, drivertest::RegisterModel& regs, drivertest::DmaArena& arena) : proc_(proc), regs_(regs), arena_(arena) {
    heap_size_ = proc == FwProc::Mips ? (16ull << 20) : (32ull << 20);
    namespace r = hardware::pvr_rogue::reg;
    regs_.define(r::kMetaSpMslvirqstatus).on_read([this](uint64_t) { return uint64_t{meta_irq_}; }).on_write([this](uint64_t v) {
      meta_irq_ &= static_cast<uint32_t>(v);
    });
    regs_.define(r::kIrqOs0EventStatus).on_read([this](uint64_t) { return uint64_t{os0_irq_}; });
    regs_.define(r::kIrqOs0EventClear).on_write([this](uint64_t v) { os0_irq_ &= ~static_cast<uint32_t>(v & 1); });
    regs_.define(r::kMipsWrapperIrqStatus).on_read([this](uint64_t) { return uint64_t{mips_irq_}; });
    regs_.define(r::kMipsWrapperIrqClear).on_write([this](uint64_t v) { mips_irq_ &= ~static_cast<uint32_t>(v & 1); });
    regs_.define(r::kEventStatus).on_read([this](uint64_t) { return uint64_t{event_status_}; });
    regs_.define(r::kEventClear).on_write([this](uint64_t v) { event_status_ &= ~static_cast<uint32_t>(v); });
    regs_.define(r::kSafetyEventStatusRoguexe).on_read([this](uint64_t) { return uint64_t{safety_status_}; });
    regs_.define(r::kSafetyEventClearRoguexe).on_write([this](uint64_t v) {
      safety_status_ &= ~static_cast<uint32_t>(v);
      if (safety_status_ == 0) event_status_ &= ~(1u << 20);
    });
    regs_.define(r::kFaultFwStatus).on_read([this](uint64_t) { return uint64_t{fault_fw_}; });
    regs_.define(r::kFaultFwClear).on_write([this](uint64_t v) { fault_fw_ &= ~static_cast<uint32_t>(v); });
    regs_.define(r::kMtsSchedule).on_write([this](uint64_t v) {
      ++kicks_;
      if (v != 0) violation("MTS_SCHEDULE written with " + std::to_string(v) + ", not 0");
      if (auto_run) process_kccb();
    });
  }

  void set_catalogue(uint64_t catalogue) { catalogue_ = catalogue; }
  void set_mips_pages(std::vector<uint64_t> pages) { mips_pages_ = std::move(pages); }

  // --- Switches.
  bool auto_run = true;          // run the KCCB at every MTS_SCHEDULE write
  bool stalled = false;          // read nothing: the firmware hangs
  uint32_t cleanup_busy = 0;     // answer this many CLEANUP commands with CLEANUP_BUSY
  bool refuse_pow = false;       // POW: pow_state stays ON
  bool refuse_off = false;       // POW OFF_REQ: pow_state stays FORCED_IDLE
  bool busy = false;             // pow_state ON instead of IDLE while nothing is asked of it
  bool never_boot = false;       // the start sequence does not bring the firmware up
  bool hang_survives_power = false;   // `stalled` stays set across a power cut (otherwise a power cycle ends the hang)
  bool skip_power_sync = false;  // POW: never write the power-sync word
  uint32_t extra_return_bits = 0;
  uint32_t job_budget = UINT32_MAX;   // job commands the firmware may still start
  bool completion_irq = true;         // an UPDATE raises the firmware interrupt
  bool slc_poll_failure = false;      // SLCFLUSHINVAL answered with POLL_FAILURE
  bool skip_clock_sync = false;       // CORECLKSPEEDCHANGE: never write the power-sync word

  // --- What it saw.
  struct Command {
    uint32_t type;
    std::vector<uint8_t> bytes;
  };
  std::vector<Command> commands;
  std::vector<uint32_t> mmu_flushes;   // cache_flags of every MMUCACHE
  struct Kick {
    uint32_t context, write_offset, wrap_mask, num_cleanup, cleanup0, cleanup1, cleanup2;
    bool combined;
  };
  std::vector<Kick> kick_commands;
  struct Job {
    uint32_t type, ext_ref, int_ref;
    std::vector<uint8_t> payload;
    uint32_t context;
    std::vector<std::pair<uint32_t, uint32_t>> waited;   // the UFOs of the FENCE / FENCE_PR commands before it
  };
  std::vector<Job> jobs;
  struct Update {
    uint32_t context, addr, value;
  };
  std::vector<Update> updates;
  // The firmware services (PowerVrRogue.FirmwareServices.md).
  struct ZsUpdate {
    bool backing;
    uint32_t prbuffer;
    uint8_t done;
  };
  std::vector<ZsUpdate> zs_updates;
  struct SlcFlush {
    uint32_t context;
    bool inval, dm_context;
    uint64_t address, size;
  };
  std::vector<SlcFlush> slc_flushes;
  std::vector<uint32_t> clock_changes;   // new_clock_speed of every CORECLKSPEEDCHANGE
  bool reg_config_enabled = false;
  uint32_t reg_config_records() { return reg_config_total(); }
  // A record of the register-configuration object as the firmware filled it: {address, mask, value}.
  std::vector<uint64_t> reg_config_record(uint32_t index) {
    const uint32_t obj = sysinit32(fw::RogueFwifSysinit::reg_cfg_fw_addr);
    uint8_t* p = obj ? at_fw(obj + fw::RogueFwifRegCfg::reg_configs.offset + index * 24, 24) : nullptr;
    if (!p) return {};
    return {load64(reinterpret_cast<uint64_t>(p)), load64(reinterpret_cast<uint64_t>(p) + 8), load64(reinterpret_cast<uint64_t>(p) + 16)};
  }
  uint32_t reg_config_count(uint32_t type) {
    const uint32_t obj = sysinit32(fw::RogueFwifSysinit::reg_cfg_fw_addr);
    uint8_t* p = obj && type < 8 ? at_fw(obj + type, 1) : nullptr;
    return p ? *p : 0;
  }
  const std::vector<std::string>& violations() const { return violations_; }
  uint32_t kicks() const { return kicks_; }
  bool booted() const { return booted_; }
  uint32_t boots() const { return boots_; }
  uint32_t host_timeouts() const { return host_timeouts_; }
  uint32_t starts() const { return starts_; }

  // Boots when the driver's start sequence releases the core (see the assumptions above).
  void attach_to_start() {
    namespace r = hardware::pvr_rogue::reg;
    regs_.define(r::kSoftReset).width(8).on_write([this](uint64_t v) {
      if (v != 0) {
        booted_ = false;   // held in reset
        return;
      }
      if (proc_ == FwProc::RiscV) return;
      if (proc_ == FwProc::Meta && (regs_.peek(r::kMetaBoot) & 1) == 0) return violation("META released without META_BOOT MODE_EN");
      start_core();
    });
    regs_.define(r::kFwcoreBoot).width(4).on_write([this](uint64_t v) {
      if (proc_ == FwProc::RiscV && v == 1) start_core();
    });
  }
  // The core's power was cut: everything it held is gone.
  void power_lost() {
    booted_ = false;
    forget_queues();
    if (!hang_survives_power) stalled = false;
    meta_irq_ = os0_irq_ = mips_irq_ = event_status_ = safety_status_ = fault_fw_ = 0;
  }

  // --- Memory as the firmware sees it.
  uint64_t heap_offset(uint32_t fw) const {
    switch (proc_) {
      case FwProc::Meta: return uint64_t(fw & ~0xE0000000u) - 0x10000000u;
      case FwProc::RiscV: return fw & 0x0FFFFFFFu;
      case FwProc::Mips: return fw & (heap_size_ - 1);
    }
    return 0;
  }
  bool uncached_address(uint32_t fw) const {
    switch (proc_) {
      case FwProc::Meta: return (fw & 0xE0000000u) == 0xE0000000u;
      case FwProc::RiscV: return (fw >> 28) == 13;
      case FwProc::Mips: return true;
    }
    return true;
  }
  // The host pointer behind a heap offset, or null (with a violation) if the page is not mapped or not in live memory.
  uint8_t* at_offset(uint64_t off, uint64_t bytes, bool expect_uncached = true) {
    if (off >= heap_size_ || bytes > heap_size_ - off) return fail("heap offset outside the heap");
    uint64_t physical = 0;
    if (proc_ == FwProc::Mips) {
      const uint64_t index = off >> 12;
      if (index / 1024 >= mips_pages_.size()) return fail("MIPS page table too short");
      const uint32_t entry = load32(mips_pages_[index / 1024] + (index % 1024) * 4);
      if ((entry & 2) == 0) return fail("MIPS entry not valid");
      const uint32_t policy = (entry >> 3) & 7;
      if (expect_uncached && policy != 2) violation("uncached firmware object mapped with MIPS cache policy " + std::to_string(policy));
      physical = (uint64_t((entry & 0x3FFFFFC0u) >> 6) << 12) | (off & 0xFFF);
    } else {
      const uint64_t va = 0xE1C0000000ull + off;
      const uint32_t pce = load32(catalogue_ + ((va >> 30) & 0x3FF) * 4);
      if ((pce & 1) == 0) return fail("firmware PC entry not valid");
      const uint64_t pde = load64((uint64_t(pce >> 4) << 12) + ((va >> 21) & 0x1FF) * 8);
      if ((pde & 1) == 0) return fail("firmware PD entry not valid");
      const uint64_t pte = load64((pde & 0xFF'FFFF'F000ull) + ((va >> 12) & 0x1FF) * 8);
      if ((pte & 1) == 0) return fail("firmware PT entry not valid");
      if ((pte & (1ull << 62)) == 0) violation("firmware page without PM/META protect");
      if (expect_uncached && (pte & (1ull << 3)) == 0) violation("uncached firmware object without SLC bypass");
      physical = (pte & 0xFF'FFFF'F000ull) | (va & 0xFFF);
    }
    if ((physical & 0xFFF) + bytes > 4096) {
      // Crosses a page: every page must be mapped; the host's objects are contiguous, so check the far end maps on.
      uint8_t* first = reinterpret_cast<uint8_t*>(physical);
      const uint64_t next = (off | 0xFFF) + 1;
      uint8_t* rest = at_offset(next, bytes - (next - off), expect_uncached);
      if (rest == nullptr) return nullptr;
      if (rest != first + (next - off)) return fail("firmware object not contiguous");
      return first;
    }
    if (!arena_.device_range_ok(physical, bytes)) return fail("firmware access outside live device memory");
    return reinterpret_cast<uint8_t*>(physical);
  }
  uint8_t* at_fw(uint32_t fw, uint64_t bytes) {
    if (fw == 0) return fail("firmware address 0");
    if (!uncached_address(fw)) violation("interface object given a cached firmware address");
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

  uint64_t config_area() const { return heap_size_ - 192 * 1024; }
  uint8_t* osinit() { return at_offset(config_area() + 64 * 1024, fw::RogueFwifOsinit::kSize); }
  uint8_t* sysinit() { return at_offset(config_area() + 128 * 1024, fw::RogueFwifSysinit::kSize); }
  uint32_t osinit32(fw::Member m) { uint8_t* p = osinit(); return p ? load32(reinterpret_cast<uint64_t>(p) + m.offset) : 0; }
  uint32_t sysinit32(fw::Member m) { uint8_t* p = sysinit(); return p ? load32(reinterpret_cast<uint64_t>(p) + m.offset) : 0; }
  uint64_t sysinit64(fw::Member m) { uint8_t* p = sysinit(); return p ? load64(reinterpret_cast<uint64_t>(p) + m.offset) : 0; }

  // Section 8: what the host must have set up before the firmware starts; then firmware_started = 1.
  bool boot() {
    const size_t before = violations_.size();
    if (sysinit32(fw::RogueFwifSysinit::marker_val) != 1) violation("sysinit.marker_val is not 1");
    if (sysinit64(fw::RogueFwifSysinit::pds_exec_base) != 0xDA00000000ull) violation("pds_exec_base");
    if (sysinit64(fw::RogueFwifSysinit::usc_exec_base) != 0xE000000000ull) violation("usc_exec_base");
    const uint64_t fault = sysinit64(fw::RogueFwifSysinit::fault_phys_addr);
    if (!arena_.device_range_ok(fault, 4096)) violation("fault page not in device memory");
    else
      for (uint32_t i = 0; i < 1024; ++i)
        if (load32(fault + i * 4) != 0xDEADBEE0u) { violation("fault page pattern"); break; }
    const uint32_t checks = fw::RogueFwifOsinit::rogue_comp_checks.offset;
    if (osinit32({checks + fw::RogueFwifCompchecks::hw_bvnc.offset, 4}) != 3 || osinit32({checks + fw::RogueFwifCompchecks::fw_bvnc.offset, 4}) != 3)
      violation("compatibility-check layout version is not 3");
    kccb_ctl_ = osinit32(fw::RogueFwifOsinit::kernel_ccbctl_fw_addr);
    kccb_ = osinit32(fw::RogueFwifOsinit::kernel_ccb_fw_addr);
    rtn_ = osinit32(fw::RogueFwifOsinit::kernel_ccb_rtn_slots_fw_addr);
    fwccb_ctl_ = osinit32(fw::RogueFwifOsinit::firmware_ccbctl_fw_addr);
    fwccb_ = osinit32(fw::RogueFwifOsinit::firmware_ccb_fw_addr);
    osdata_ = osinit32(fw::RogueFwifOsinit::fw_os_data_fw_addr);
    sysdata_ = sysinit32(fw::RogueFwifSysinit::fw_sys_data_fw_addr);
    check_ccb(kccb_ctl_, 128, "KCCB", boots_ == 0);
    check_ccb(fwccb_ctl_, 32, "FWCCB", boots_ == 0);
    if (fw_read32(osdata_, fw::RogueFwifOsdata::power_sync_fw_addr.offset) == 0) violation("osdata.power_sync_fw_addr is 0");
    if (violations_.size() != before) return false;
    uint8_t* started = sysinit();
    if (started) started[fw::RogueFwifSysinit::firmware_started.offset] = 1;
    fw_write32(sysdata_, fw::RogueFwifSysdata::pow_state.offset, busy ? 1 : 3);
    booted_ = true;
    ++boots_;
    // The lists' enable state lives with the lists: a zeroed object (a hard reset) starts disabled.
    if (sysinit32(fw::RogueFwifSysinit::reg_cfg_fw_addr) != 0 && reg_config_total() == 0) reg_config_enabled = false;
    return true;
  }

  // Executes every KCCB command the host has published.
  void process_kccb() {
    if (!booted_ || stalled) return;
    const uint32_t mask = 127;
    for (uint32_t guard = 0; guard < 256; ++guard) {
      const uint32_t read = fw_read32(kccb_ctl_, fw::RogueFwifCcbCtl::read_offset.offset);
      const uint32_t write = fw_read32(kccb_ctl_, fw::RogueFwifCcbCtl::write_offset.offset);
      if (read == write) return;
      if (read > mask || write > mask) return violation("KCCB offset outside the ring");
      uint8_t* slot = at_fw(kccb_ + read * 88, 88);
      if (!slot) return;
      Command command{load32(reinterpret_cast<uint64_t>(slot)), std::vector<uint8_t>(slot, slot + 88)};
      if ((command.type & 0xFFFF0000u) != 0x2ABC0000u) violation("KCCB command without the 0x2ABC magic");
      if (fw_read32(rtn_, read * 4) != 0) violation("KCCB return slot not zeroed before the command was published");
      uint32_t rtn = 1 | extra_return_bits;
      execute(command, &rtn);
      commands.push_back(std::move(command));
      fw_write32(rtn_, read * 4, rtn);
      fw_write32(kccb_ctl_, fw::RogueFwifCcbCtl::read_offset.offset, (read + 1) & mask);
      fw_write32(osdata_, fw::RogueFwifOsdata::kccb_cmds_executed.offset, fw_read32(osdata_, fw::RogueFwifOsdata::kccb_cmds_executed.offset) + 1);
    }
  }

  // Writes a firmware CCB command and raises the firmware interrupt. False if the ring is full.
  bool push_fwccb(uint32_t type, const std::vector<uint8_t>& payload = {}, bool raise = true) {
    const uint32_t read = fw_read32(fwccb_ctl_, fw::RogueFwifCcbCtl::read_offset.offset);
    const uint32_t write = fw_read32(fwccb_ctl_, fw::RogueFwifCcbCtl::write_offset.offset);
    if (((write + 1) & 31) == read) return false;
    uint8_t* slot = at_fw(fwccb_ + write * 88, 88);
    if (!slot) return false;
    memset(slot, 0, 88);
    memcpy(slot, &type, 4);
    if (!payload.empty()) memcpy(slot + 8, payload.data(), payload.size() < 80 ? payload.size() : 80);
    fw_write32(fwccb_ctl_, fw::RogueFwifCcbCtl::write_offset.offset, (write + 1) & 31);
    if (raise) raise_firmware_irq();
    return true;
  }
  void raise_firmware_irq() {
    switch (proc_) {
      case FwProc::Meta: meta_irq_ |= 1u << 2; break;
      case FwProc::RiscV: os0_irq_ |= 1; break;
      case FwProc::Mips: mips_irq_ |= 1; break;
    }
  }
  bool firmware_irq_raised() const {
    switch (proc_) {
      case FwProc::Meta: return meta_irq_ & (1u << 2);
      case FwProc::RiscV: return os0_irq_ & 1;
      case FwProc::Mips: return mips_irq_ & 1;
    }
    return false;
  }
  uint32_t meta_irq_state() const { return meta_irq_; }
  void set_meta_irq_state(uint32_t v) { meta_irq_ = v; }
  void raise_safety(uint32_t safety_bits, uint32_t fault_fw = 0) {
    safety_status_ |= safety_bits;
    fault_fw_ |= fault_fw;
    event_status_ |= 1u << 20;
  }
  uint32_t safety_status() const { return safety_status_; }
  uint32_t fault_fw() const { return fault_fw_; }
  uint32_t event_status() const { return event_status_; }

  // Runs every kicked client CCB as far as it can go (section 10): until no queue moves any more.
  void run_queues() {
    if (!booted_ || stalled) return;
    for (uint32_t guard = 0; guard < 1024; ++guard) {
      bool moved = false;
      for (auto& [context, woff] : kicked_) moved |= run_queue(context, woff);
      if (!moved) return;
    }
    violation("client CCBs never settle");
  }
  // The read offset the firmware has reached in a common context's CCB.
  uint32_t cccb_read_offset(uint32_t context) {
    return fw_read32(fw_read32(context, fw::RogueFwifFwcommoncontext::ccbctl_fw_addr.offset), fw::RogueFwifCccbCtl::read_offset.offset);
  }
  // A hard reset or a power cut forgets what was kicked.
  void forget_queues() {
    kicked_.clear();
    pending_waits_.clear();
  }

  uint32_t sysdata_fw() const { return sysdata_; }
  uint32_t osdata_fw() const { return osdata_; }

 private:
  static uint32_t load32(uint64_t address) {
    uint32_t v;
    memcpy(&v, reinterpret_cast<const void*>(address), 4);
    return v;
  }
  static uint64_t load64(uint64_t address) {
    uint64_t v;
    memcpy(&v, reinterpret_cast<const void*>(address), 8);
    return v;
  }
  void violation(const std::string& text) { violations_.push_back(text); }
  uint8_t* fail(const std::string& text) {
    violation(text);
    return nullptr;
  }
  void check_ccb(uint32_t ctl, uint32_t slots, const char* name, bool first) {
    if (fw_read32(ctl, fw::RogueFwifCcbCtl::wrap_mask.offset) != slots - 1) violation(std::string(name) + " wrap mask");
    if (fw_read32(ctl, fw::RogueFwifCcbCtl::cmd_size.offset) != 88) violation(std::string(name) + " cmd_size");
    const uint32_t write = fw_read32(ctl, fw::RogueFwifCcbCtl::write_offset.offset), read = fw_read32(ctl, fw::RogueFwifCcbCtl::read_offset.offset);
    if (first && (write != 0 || read != 0)) violation(std::string(name) + " offsets not 0 at the first boot");
    if (!first && slots == 128 && write != read) violation(std::string(name) + " not empty at boot");
  }
  bool run_queue(uint32_t context, uint32_t woff) {
    using Common = fw::RogueFwifFwcommoncontext;
    const uint32_t ctl = fw_read32(context, Common::ccbctl_fw_addr.offset);
    const uint32_t ring = fw_read32(context, Common::ccb_fw_addr.offset);
    if (ctl == 0 || ring == 0) {
      violation("kicked common context without a CCB");
      return false;
    }
    if (fw_read32(ctl, fw::RogueFwifCccbCtl::write_offset.offset) != 0) violation("host stored write_offset in the CCCB control block");
    const uint32_t mask = fw_read32(ctl, fw::RogueFwifCccbCtl::wrap_mask.offset);
    bool moved = false;
    for (uint32_t guard = 0; guard < 4096; ++guard) {
      const uint32_t read = fw_read32(ctl, fw::RogueFwifCccbCtl::read_offset.offset);
      if (read == woff) return moved;
      if (read + 40 > mask + 1) {
        violation("CCCB command header past the end of the ring");
        return moved;
      }
      const uint32_t type = fw_read32(ring, read), size = fw_read32(ring, read + 4);
      const uint32_t ext = fw_read32(ring, read + 8), inr = fw_read32(ring, read + 12);
      if ((type & 0xFFFF0000u) != 0x2ABC0000u) violation("CCCB command without the 0x2ABC magic");
      if (size % 8 != 0) violation("CCCB cmd_size not a multiple of 8");
      if (uint64_t{read} + 40 + size > uint64_t{mask} + 1) {
        violation("CCCB command past the end of the ring");
        return moved;
      }
      for (uint32_t w = 16; w < 40; w += 4)
        if (fw_read32(ring, read + w) != 0) violation("CCCB workload-estimation data not zero");
      const uint32_t next = (read + 40 + size) & mask;
      const uint32_t n = type & 0xFFFFu;
      if (n == 221) {   // PADDING
        if (next != 0) violation("CCCB padding does not reach the end of the ring");
      } else if (n == 212 || n == 215) {   // FENCE, FENCE_PR
        if (size / 8 > 64) violation("more than 64 UFOs in one fence command");
        if (ext != 0 || inr != 0) violation("fence command with a job reference");
        std::vector<std::pair<uint32_t, uint32_t>> ufos;
        for (uint32_t u = 0; u < size / 8; ++u) {
          const uint32_t addr = fw_read32(ring, read + 40 + u * 8), value = fw_read32(ring, read + 44 + u * 8);
          ufos.emplace_back(addr, value);
          if (static_cast<int32_t>(fw_read32(addr) - value) < 0) return moved;   // waits here
        }
        auto& waits = pending_waits_[context];
        waits.insert(waits.end(), ufos.begin(), ufos.end());
      } else if (n == 213) {   // UPDATE
        if (ext != 0 || inr != 0) violation("update command with a job reference");
        for (uint32_t u = 0; u < size / 8; ++u) {
          const uint32_t addr = fw_read32(ring, read + 40 + u * 8), value = fw_read32(ring, read + 44 + u * 8);
          fw_write32(addr, 0, value);
          updates.push_back({context, addr, value});
        }
        if (completion_irq) raise_firmware_irq();
      } else if (type & 0x8000u) {   // a task command
        if (job_budget == 0) return moved;   // held back: the job has not started
        --job_budget;
        Job job{type, ext, inr, {}, context, pending_waits_[context]};
        pending_waits_[context].clear();
        uint8_t* payload = at_fw(ring + read + 40, size ? size : 1);
        if (payload && size) job.payload.assign(payload, payload + size);
        jobs.push_back(std::move(job));
      } else {
        violation("unexpected CCCB command " + std::to_string(n));
      }
      fw_write32(ctl, fw::RogueFwifCccbCtl::read_offset.offset, next);
      moved = true;
    }
    return moved;
  }
  uint32_t reg_config_total() {
    uint32_t n = 0;
    for (uint32_t t = 0; t < 7; ++t) n += reg_config_count(t);
    return n;
  }
  void reg_config(const Command& command) {
    auto p32 = [&](uint32_t at) { uint32_t v; memcpy(&v, command.bytes.data() + 8 + at, 4); return v; };
    const uint32_t obj = sysinit32(fw::RogueFwifSysinit::reg_cfg_fw_addr);
    if (obj == 0) return violation("REGCONFIG without a register-configuration object");
    switch (p32(0)) {
      case 101: {   // ADD
        const uint32_t type = p32(4);
        if (reg_config_enabled) violation("REGCONFIG ADD while the lists are enabled");
        if (type >= 7) return violation("REGCONFIG ADD of type " + std::to_string(type));
        const uint32_t total = reg_config_total();
        if (total >= 512) return violation("REGCONFIG ADD past 512 records");
        for (uint32_t t = type + 1; t < 7; ++t)
          if (reg_config_count(t) != 0) violation("REGCONFIG ADD out of type order");
        uint8_t* rec = at_fw(obj + fw::RogueFwifRegCfg::reg_configs.offset + total * 24, 24);
        if (rec) memcpy(rec, command.bytes.data() + 8 + 8, 24);
        uint8_t* count = at_fw(obj + type, 1);
        if (count) ++*count;
        break;
      }
      case 102: {   // CLEAR
        uint8_t* p = at_fw(obj, fw::RogueFwifRegCfg::kSize);
        if (p) memset(p, 0, fw::RogueFwifRegCfg::kSize);
        break;
      }
      case 103: reg_config_enabled = true; break;
      case 104: reg_config_enabled = false; break;
      default: violation("REGCONFIG command type " + std::to_string(p32(0)));
    }
  }
  void kick(const Command& command, uint32_t base, bool combined) {
    auto p32 = [&](uint32_t at) { uint32_t v; memcpy(&v, command.bytes.data() + 8 + base + at, 4); return v; };
    Kick k{p32(0), p32(4), p32(8), p32(12), p32(16), p32(20), p32(24), combined};
    kick_commands.push_back(k);
    const uint32_t ctl = fw_read32(k.context, fw::RogueFwifFwcommoncontext::ccbctl_fw_addr.offset);
    if (k.wrap_mask != fw_read32(ctl, fw::RogueFwifCccbCtl::wrap_mask.offset)) violation("KICK wrap mask differs from the CCCB's");
    if (k.write_offset > k.wrap_mask || k.write_offset % 8 != 0) violation("KICK write offset outside the ring or unaligned");
    if (k.num_cleanup > 3) violation("KICK with more than 3 cleanup controls");
    kicked_[k.context] = k.write_offset;
  }
  void start_core() {
    namespace r = hardware::pvr_rogue::reg;
    ++starts_;
    if (never_boot) return;
    if (proc_ == FwProc::Mips) {
      // The boot data behind remap window 2 (CONFIG2 bits 39:12), its page-table pages at + 16.
      const uint64_t boot = regs_.peek(r::kMipsAddrRemap2Config2) & 0xFF'FFFF'F000ull;
      if (!arena_.device_range_ok(boot, 64)) return violation("MIPS boot data not in device memory");
      std::vector<uint64_t> pages;
      for (uint32_t i = 0; i < 4; ++i) pages.push_back(load64(boot + 16 + 8 * i));
      mips_pages_ = pages;
    } else {
      catalogue_ = regs_.peek(r::kConstBifCatBaseRepeatBase) & 0xFF'FFFF'F000ull;
    }
    (void)boot();
  }
  void execute(const Command& command, uint32_t* rtn) {
    auto p32 = [&](uint32_t at) { uint32_t v; memcpy(&v, command.bytes.data() + at, 4); return v; };
    switch (command.type) {
      case 0x2ABC0000u | 102: {   // MMUCACHE
        mmu_flushes.push_back(p32(8));
        fw_write32(p32(12), 0, p32(16));
        break;
      }
      case 0x2ABC0000u | 107: {   // POW
        const uint32_t type = p32(8);
        const uint32_t power_sync = fw_read32(osdata_, fw::RogueFwifOsdata::power_sync_fw_addr.offset);
        uint32_t state = 1;   // ON
        if (type == 2 && p32(12) == 1) state = 2;                   // FORCED_IDLE_REQ / FORCE_IDLE
        else if (type == 2 && p32(12) == 2) state = busy ? 1 : 3;   // CANCEL_FORCED_IDLE
        else if (type == 2 && p32(12) == 3) host_timeouts_++;       // HOST_TIMEOUT: no answer
        else if (type == 1) state = refuse_off ? 2 : 0;             // OFF_REQ
        if (type == 2 && p32(12) == 3) break;
        if (!refuse_pow) fw_write32(sysdata_, fw::RogueFwifSysdata::pow_state.offset, state);
        if (!skip_power_sync) fw_write32(power_sync, 0, 1);
        break;
      }
      case 0x2ABC0000u | 101:   // KICK
        kick(command, 0, false);
        run_queues();
        break;
      case 0x2ABC0000u | 117:   // COMBINED_GEOM_FRAG_KICK
        kick(command, 0, true);
        kick(command, 32, true);
        run_queues();
        break;
      case 0x2ABC0000u | 106:   // CLEANUP
        if (cleanup_busy > 0) {
          --cleanup_busy;
          *rtn |= 2;
        }
        break;
      case 0x2ABC0000u | 105: {   // SLCFLUSHINVAL
        uint64_t address, size;
        memcpy(&address, command.bytes.data() + 8 + 16, 8);
        memcpy(&size, command.bytes.data() + 8 + 24, 8);
        slc_flushes.push_back({p32(8), command.bytes[12] != 0, command.bytes[16] != 0, address, size});
        if (slc_poll_failure) *rtn |= 4;
        break;
      }
      case 0x2ABC0000u | 108:   // ZSBUFFER_BACKING_UPDATE
      case 0x2ABC0000u | 109:   // ZSBUFFER_UNBACKING_UPDATE
        zs_updates.push_back({command.type == (0x2ABC0000u | 108), p32(8), command.bytes[12]});
        break;
      case 0x2ABC0000u | 200:   // REGCONFIG
        reg_config(command);
        break;
      case 0x2ABC0000u | 204: {   // CORECLKSPEEDCHANGE (with the power-sync handshake)
        clock_changes.push_back(p32(8));
        const uint32_t power_sync = fw_read32(osdata_, fw::RogueFwifOsdata::power_sync_fw_addr.offset);
        if (!skip_clock_sync) fw_write32(power_sync, 0, 1);
        break;
      }
      default: break;
    }
  }

  FwProc proc_;
  drivertest::RegisterModel& regs_;
  drivertest::DmaArena& arena_;
  uint64_t heap_size_ = 0;
  uint64_t catalogue_ = 0;
  std::vector<uint64_t> mips_pages_;
  std::map<uint32_t, uint32_t> kicked_;   // common context -> the write offset of its last KICK
  std::map<uint32_t, std::vector<std::pair<uint32_t, uint32_t>>> pending_waits_;
  uint32_t kccb_ctl_ = 0, kccb_ = 0, rtn_ = 0, fwccb_ctl_ = 0, fwccb_ = 0, osdata_ = 0, sysdata_ = 0;
  bool booted_ = false;
  uint32_t boots_ = 0, starts_ = 0, host_timeouts_ = 0;
  uint32_t kicks_ = 0;
  uint32_t meta_irq_ = 0, os0_irq_ = 0, mips_irq_ = 0, event_status_ = 0, safety_status_ = 0, fault_fw_ = 0;
  std::vector<std::string> violations_;
};

}  // namespace pvrtest
