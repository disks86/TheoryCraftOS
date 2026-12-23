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

// Host tests only: a whole GPU running GSP-RM, for the tests of NvGspDevice (the unit's library interface). Written from
// docs/Hardware/Nvidia/GspRm.md sections 1.2, 4, 7 to 8.8, 10, 14 and 15 (structure offsets from GspRm.R535Structures.md and
// GspRm.R570Structures.md through the generated NvGspLayouts.hpp); it calls nothing of the unit.
//
// What it models:
// - BAR0 at rest: BOOT_42, the GFW boot progress (booter chips), the VRAM size registers, the display fuse, the FSP secure-boot scratch
//   register (FSP chips), the falcons' HWCFG2.
// - FWSEC on the GSP falcon (FakeNvGspFalcon): when the falcon starts it finds the DMEM image (through the generic bootloader's DMEM
//   descriptor on Turing and GA100, at DMEMPhysBase on GA10x and AD10x), walks the application interface table to the DMEM mapper and runs
//   its command: FRTS sets WPR2 from the region in the command input and the FRTS result; SB sets the SB result.
// - The heavy-secure ucodes on SEC2, told apart by the tag at the start of their DMEM image (tests/FakeNvGspFiles.hpp): the scrubber
//   advances the scrub hand-off register; booter_load reads GspFwWprMeta through SEC2 MAILBOX0/1, checks it, takes the libos argument page
//   from GSP MAILBOX0/1 and starts GSP-RM (below); booter_unload takes WPR2 down.
// - FSP chips: the COT message (FakeNvGspFsp) names GSP_FMC_BOOT_PARAMS; the model checks the FMC copy and the parameters, then releases
//   the lockdown and starts GSP-RM from the WPR metadata and the libos page they name.
// - GSP-RM: started, it follows the libos page to the RM arguments, the RM arguments to the shared queues, checks the command queue (as
//   FakeNvGspQueue does) and initialises its message queue, sets RISC-V active, and from then on answers RPCs every 50 us of driver
//   waiting (FakeNvGspRm): the two boot RPCs, then (optionally) a CPU-sequencer program and INIT_DONE; GET_GSP_STATIC_INFO with FB regions
//   that end below the non-WPR heap the WPR metadata gives (or, on FMC chips, the layout it chose itself and reports in
//   fwWprLayoutOffset); the 570.144 GPC/TPC/memory-system controls; the interrupt table; GSP_RM_ALLOC / FREE of any object; and
//   UNLOADING_GUEST_DRIVER, after which it reports "processor suspended" in GSP MAILBOX0 (booter chips) or halts the RISC-V core (FMC
//   chips).
//
// Every knob below makes one step fail as the document says the hardware or firmware would.
#pragma once
#include <stdint.h>
#include <string.h>
#include <memory>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNvGspFalcon.hpp"
#include "FakeNvGspFiles.hpp"
#include "FakeNvGspFsp.hpp"
#include "FakeNvGspQueue.hpp"
#include "FakeNvGspRm.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspLayouts.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeNvGspGpu {
 public:
  using Bytes = std::vector<uint8_t>;

  static constexpr uint32_t kGsp = 0x110000, kGsp2 = 0x111000, kSec2 = 0x840000, kSec22 = 0x841000;
  static constexpr uint32_t kFrtsResult = 0x001438, kSbResult = 0x001454, kWpr2Lo = 0x1fa824, kWpr2Hi = 0x1fa828, kScrubHandoff = 0x1180fc;
  static constexpr uint32_t kStaticInfo = 65, kUnloading = 47, kSetSystemInfo = 72, kSetRegistry = 73;
  static constexpr uint32_t kInitDone = 0x1001, kRunCpuSequencer = 0x1002, kPostEvent = 0x1003, kRcTriggered = 0x1004;
  static constexpr uint32_t kInternalClient = 0xc1e00001, kInternalDevice = 0xde000002, kInternalSubdevice = 0x5d000003;
  static constexpr uint64_t kMiB = 1ull << 20;
  // FWSEC of tests/FakeNvGspImages.hpp: the interface table at DMEM 0x20; on GA10x and AD10x the DMEM image is loaded at DMEMPhysBase 0x100.
  static constexpr uint32_t kFwsecIfTable = 0x20, kFwsecDmemPhysBase = 0x100;
  // A sequencer REG_WRITE the model sends before INIT_DONE (8.10), on a scratch register nothing else touches.
  static constexpr uint32_t kSequencerScratch = 0x00ab0000, kSequencerValue = 0x5e0c0de;

  // `family` as in 1.1: 0 TU10x, 1 TU11x, 2 GA100, 3 GA10x, 4 AD10x, 5 GH100, 6 GB10x, 7 GB20x. `r570`: the version the host boots.
  FakeNvGspGpu(uint16_t chip_id, int family, bool r570, uint64_t vram_mib = 8192)
      : chip_id_(chip_id), family_(family), r570_(r570), vram_mib_(vram_mib), gsp_(bar0, kGsp), sec2_(bar0, kSec2), fsp_(bar0) {
    bar0.poke(0xa00, uint32_t{chip_id} << 20);
    if (booter()) {
      bar0.poke(0x118128, 1);      // GROUP_05 readable
      bar0.poke(0x118234, 0xff);   // GFW boot completed
    }
    if (family_ <= 2) {
      // NV_PFB_PRI_MMU_LOCAL_MEMORY_RANGE: magnitude << scale MiB.
      uint32_t scale = 0;
      uint64_t magnitude = vram_mib;
      while (magnitude > 63) {
        magnitude >>= 1;
        ++scale;
      }
      bar0.poke(0x100ce0, static_cast<uint32_t>(magnitude << 4 | scale));
    } else {
      bar0.poke(0x1183a4, static_cast<uint32_t>(vram_mib));
    }
    if (ga102()) {
      bar0.define(kGsp + 0x0f4).reset_value((1u << 31) | (1u << 10));
      bar0.define(kSec2 + 0x0f4).reset_value(1u << 31);
      bar0.poke(0x8241c4, 0x2);   // GSP fuse for FWSEC's ucode ID 3: version 2
    }
    if (!booter()) bar0.poke(family_ == 7 ? 0xad00bc : 0x0200bc, 0xff);   // FSP secure boot done (8.8): GB20x, else GH100 and GB10x
    // RISC-V BCR_CTRL (GA102 and later): selecting the falcon core (bit 4 clear) completes at once and reads back valid (bit 0).
    for (uint32_t base2 : {kGsp2, kSec22}) {
      bar0.define(base2 + 0x668).on_write([this, base2](uint64_t v) {
        if ((v & 0x10) == 0) bar0.poke(base2 + 0x668, v | 1);
      });
    }
    gsp_.on_start = [this](FakeNvGspFalcon& falcon) { run_fwsec(falcon); };
    sec2_.on_start = [this](FakeNvGspFalcon& falcon) { run_sec2(falcon); };
    fsp_.handler = [this](const Bytes& message) { return cot(message); };
  }
  FakeNvGspGpu(const FakeNvGspGpu&) = delete;
  FakeNvGspGpu& operator=(const FakeNvGspGpu&) = delete;
  ~FakeNvGspGpu() { alive_ = false; }

  RegisterModel bar0{"bar0", 16u << 20};
  FakeDriverTime time;

  // --- knobs
  uint32_t frts_error = 0;          // FWSEC-FRTS result (SW_SCRATCH(0x0e) 31:16)
  bool frts_no_wpr2 = false;        // FWSEC-FRTS halts without creating WPR2
  uint32_t sb_error = 0;            // FWSEC-SB result
  uint32_t booter_error = 0;        // booter_load's SEC2 MAILBOX0
  bool never_active = false;        // GSP-RM never reports RISC-V active
  bool no_init_done = false;        // GSP-RM starts but never sends INIT_DONE
  bool send_sequencer = true;       // a CPU-sequencer program before INIT_DONE
  uint32_t static_info_status = 0;  // rpc_result of GET_GSP_STATIC_INFO
  bool no_usable_region = false;    // the static info lists no usable FB region
  uint32_t alloc_status_class = ~0u; // GSP_RM_ALLOC of this class fails with RM status 0x1f
  uint32_t unload_reply_result = 0; // rpc_result of UNLOADING_GUEST_DRIVER
  bool no_processor_suspended = false;
  bool booter_unload_keeps_wpr2 = false;
  uint32_t fsp_error = 0;           // FSP's errorCode for the COT message
  bool fmc_never_released = false;  // the lockdown stays
  bool fmc_never_halts = false;     // FMC chips: the RISC-V core keeps running after the unload

  // --- what happened
  std::vector<std::string> events;       // "fwsec frts", "scrubber", "booter_load", "rm started", "init done", "fwsec sb", "booter_unload", ...
  std::vector<std::string> violations;   // what the host did against the document
  std::vector<FakeNvGspRm::Command> commands() const { return rm_ ? rm_->log : std::vector<FakeNvGspRm::Command>(); }
  bool rm_running() const { return rm_running_; }
  uint64_t frts_offset() const { return frts_offset_; }
  uint64_t non_wpr_heap_offset() const { return non_wpr_heap_offset_; }
  uint64_t wpr_meta_address() const { return wpr_meta_address_; }
  std::vector<uint32_t> allocated_classes, freed_objects;
  std::vector<uint32_t> others;   // the functions of the other RPCs, in order
  FakeNvGspFalcon& gsp_falcon() { return gsp_; }
  FakeNvGspFalcon& sec2_falcon() { return sec2_; }
  FakeNvGspFsp& fsp() { return fsp_; }
  bool wpr2_up() const { return bar0.peek(kWpr2Hi) != 0; }

  // Posts an event from GSP-RM (function 0x1000 and up). False when RM is not running or the queue is full.
  bool event(uint32_t function, const Bytes& payload) { return rm_running_ && rm_ && rm_->event(function, payload); }

  // The FMC layout the model chooses on FMC chips (8.5.3): the non-WPR heap 64 MiB below the end of VRAM, FRTS 28 MiB below it.
  uint64_t fmc_non_wpr_heap_offset() const { return vram_mib_ * kMiB - 64 * kMiB; }
  uint64_t fmc_frts_offset() const { return vram_mib_ * kMiB - 28 * kMiB; }

 private:
  bool booter() const { return family_ <= 4; }
  bool ga102() const { return family_ >= 3; }
  bool generic_bootloader() const { return family_ <= 2; }

  static uint32_t r32(const uint8_t* p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
  }
  static uint64_t r64(const uint8_t* p) {
    uint64_t v;
    memcpy(&v, p, 8);
    return v;
  }
  // Host memory by bus address: in host tests the bus address is the pointer (tests/DmaArena.hpp).
  static const uint8_t* host(uint64_t bus) { return reinterpret_cast<const uint8_t*>(bus); }
  static uint8_t* host_writable(uint64_t bus) { return reinterpret_cast<uint8_t*>(bus); }
  void violation(const std::string& text) { violations.push_back(text); }

  // --- FWSEC (8.2.3)

  void run_fwsec(FakeNvGspFalcon& falcon) {
    const uint8_t* data = nullptr;
    if (generic_bootloader()) {
      // The generic bootloader's DMEM descriptor: ctx_dma 4 at 0x20, data_dma_base at 0x40.
      if (falcon.dmem32(0x20) != 4) {
        violation("FWSEC: BL DMEM descriptor ctx_dma not 4");
        return;
      }
      data = host(falcon.dmem64(0x40));
    } else {
      data = falcon.dmem().data() + kFwsecDmemPhysBase;
    }
    const uint8_t* table = data + kFwsecIfTable;
    if (table[0] != 1) {
      violation("FWSEC: interface table version");
      return;
    }
    uint32_t mapper = 0;
    for (uint32_t i = 0; i < table[3]; ++i) {
      const uint8_t* entry = table + table[1] + i * table[2];
      if (r32(entry) == 4) mapper = r32(entry + 4);
    }
    if (mapper == 0) {
      violation("FWSEC: no DMEMMAPPER");
      return;
    }
    const uint32_t command = r32(data + mapper + 0x2c);
    const uint8_t* input = data + r32(data + mapper + 0x08);
    if (command == 0x15) {
      events.push_back("fwsec frts");
      bar0.poke(kFrtsResult, frts_error << 16);
      const uint64_t address = uint64_t{r32(input + 0x20)} << 12, bytes = uint64_t{r32(input + 0x24)} << 12;
      if (r32(input + 0x28) != 2) violation("FWSEC-FRTS: region type not 2 (FB)");
      if (bytes != kMiB) violation("FWSEC-FRTS: region size not 1 MiB");
      if (frts_error == 0 && !frts_no_wpr2) {
        frts_offset_ = address;
        bar0.poke(kWpr2Lo, static_cast<uint32_t>(address >> 12) << 4);
        bar0.poke(kWpr2Hi, static_cast<uint32_t>((address + bytes) >> 12) << 4);
      }
    } else if (command == 0x19) {
      events.push_back("fwsec sb");
      bar0.poke(kSbResult, sb_error);
    } else {
      violation("FWSEC: unknown command " + std::to_string(command));
    }
  }

  // --- SEC2: the scrubber, booter_load, booter_unload (8.3, 7.2 step 5, 15.1 step 4)

  void run_sec2(FakeNvGspFalcon& falcon) {
    const uint32_t tag = falcon.dmem32(0);
    if (tag == NvGspFiles::kTagScrubber) {
      events.push_back("scrubber");
      bar0.poke(kScrubHandoff, 3u << 29);
      return;
    }
    if (tag == NvGspFiles::kTagBooterUnload) {
      events.push_back("booter_unload");
      if (rm_running_) violation("booter_unload while GSP-RM runs");
      if (!booter_unload_keeps_wpr2) {
        bar0.poke(kWpr2Lo, 0);
        bar0.poke(kWpr2Hi, 0);
      }
      falcon.set(0x040, 0);
      return;
    }
    if (tag != NvGspFiles::kTagBooterLoad) {
      violation("SEC2 started with an unknown ucode");
      return;
    }
    events.push_back("booter_load");
    if (booter_error != 0) {
      falcon.set(0x040, booter_error);
      return;
    }
    if (ga102() && bar0.peek(kGsp2 + 0x668) != 0x111) violation("GSP not switched to RISC-V before booter_load");
    const uint64_t meta = uint64_t{falcon.reg(0x044)} << 32 | falcon.reg(0x040);
    const uint64_t libos = uint64_t{gsp_.reg(0x044)} << 32 | gsp_.reg(0x040);
    falcon.set(0x040, 0);
    const uint8_t* wpr = host(meta);
    if (r64(wpr) == 0xdc3aae21371a60b3ull) {
      // A cold boot: FWSEC-FRTS made WPR2 (not on GA100); the booter extends it over the whole GSP-RM region (on GA100 it creates it).
      if (family_ != 2 && !wpr2_up()) violation("booter_load before FWSEC-FRTS made WPR2");
      wpr2_lo_ = static_cast<uint32_t>(r64(wpr + 0x70) >> 12) << 4;
      wpr2_hi_ = static_cast<uint32_t>(r64(wpr + 0xa8) >> 12) << 4;
    } else if (wpr2_up()) {
      violation("resume booter_load with WPR2 still up");
    }
    // On resume the booter restores WPR2 (and FRTS) from the S/R buffer.
    bar0.poke(kWpr2Lo, wpr2_lo_);
    bar0.poke(kWpr2Hi, wpr2_hi_);
    start_rm(meta, libos);
  }

  // --- FSP (8.8, 7.3)

  Bytes cot(const Bytes& message) {
    if (message.size() != 868 || FakeNvGspFsp::get(message, 4) != 0x1410de7eu) {
      violation("FSP: not a COT message of 868 bytes");
      return FakeNvGspFsp::response(0x14, 1);
    }
    const uint8_t* payload = message.data() + 8;
    const uint16_t version = static_cast<uint16_t>(payload[0] | payload[1] << 8);
    if (version != (family_ == 5 ? 1 : 2)) violation("FSP: COT version");
    // The FMC copy holds the image (tests/FakeNvGspFiles.hpp fmc_image).
    const Bytes image = NvGspFiles::fmc_image();
    if (memcmp(host(r64(payload + 4)), image.data(), image.size()) != 0) violation("FSP: gspFmcSysmemOffset does not hold the FMC image");
    if (memcmp(payload + 0x24, NvGspFiles::fmc_hash().data(), 48) != 0) violation("FSP: hash384");
    if (fsp_error != 0) return FakeNvGspFsp::response(0x14, fsp_error);
    const uint8_t* params = host(r64(payload + 0x354));
    if (r32(params + 0x0c) != 256 || params[0x24] != 1) violation("FSP: GSP_FMC_BOOT_PARAMS");
    const uint64_t meta = r64(params + 0x10), libos = r64(params + 0x30);
    // FRTS 1 MiB at a cold boot, 0 on resume (8.8.3).
    const bool resume = r64(host(meta)) == 0x8a3bb9e6c6c39d93ull;
    if (r32(payload + 0x20) != (resume ? 0 : kMiB)) violation("FSP: frtsVidmemSize");
    if (!fmc_never_released) {
      // The lockdown is released (HWCFG2 readable, lockdown clear) and MAILBOX0 is 0.
      gsp_.set(0x040, 0);
      gsp_.set(0x044, 0);
      start_rm(meta, libos);
    } else {
      bar0.poke(kGsp + 0x0f4, (1u << 31) | (1u << 13) | (1u << 10));
    }
    return FakeNvGspFsp::response(0x14, 0);
  }

  // --- GSP-RM

  void start_rm(uint64_t meta_address, uint64_t libos_address) {
    const uint8_t* meta = host(meta_address);
    if (r64(meta) == 0x8a3bb9e6c6c39d93ull) {
      resume_rm(meta, libos_address);
      return;
    }
    wpr_meta_address_ = meta_address;
    if (r64(meta) != 0xdc3aae21371a60b3ull) {
      violation("GspFwWprMeta magic");
      return;
    }
    if (r64(meta + 0x08) != 1) violation("GspFwWprMeta revision");
    if (r64(meta + 0x10) == 0 || r64(meta + 0x18) == 0) violation("GspFwWprMeta: no radix-3 image");
    if (booter()) {
      non_wpr_heap_offset_ = r64(meta + 0x60);
      if (family_ != 2 && r64(meta + 0x98) != frts_offset_) violation("GspFwWprMeta frtsOffset is not where FWSEC put FRTS");
      if (r64(meta + 0xb0) != vram_mib_ * kMiB) violation("GspFwWprMeta fbSize");
    } else {
      non_wpr_heap_offset_ = fmc_non_wpr_heap_offset();
    }
    libos_address_ = libos_address;
    // The libos argument page: entries of 32 bytes {id8, pa, size, kind, loc}; RMARGS names GSP_ARGUMENTS_CACHED.
    const uint64_t rmargs_id = 0x524d41524753ull;   // "RMARGS"
    const uint8_t* page = host(libos_address);
    uint64_t rm_arguments = 0;
    for (uint32_t i = 0; i < 16; ++i) {
      if (r64(page + i * 32) == rmargs_id) rm_arguments = r64(page + i * 32 + 8);
    }
    if (rm_arguments == 0) {
      violation("libos page has no RMARGS entry");
      return;
    }
    const uint8_t* arguments = host(rm_arguments);
    const uint64_t shared = r64(arguments + 0x00);
    if (r64(arguments + 0x10) != FakeNvGspQueue::kCommand || r64(arguments + 0x18) != FakeNvGspQueue::kStatus) violation("queue offsets in RM arguments");
    queue_ = std::make_unique<FakeNvGspQueue>(host_writable(shared), shared);
    queue_->check_setup(true);
    queue_->init_status_queue();
    rm_ = std::make_unique<FakeNvGspRm>(*queue_);
    rm_->hook = [this](const FakeNvGspRm::Command& command, Bytes& reply, uint32_t& result) { return answer(command, reply, result); };
    if (never_active) return;
    bar0.poke(ga102() ? kGsp2 + 0x388 : kGsp2 + 0x240, ga102() ? 1u << 7 : 1u);
    bar0.poke(kGsp + 0x0f4, ga102() ? (1u << 31) | (1u << 10) : (1u << 10));
    rm_running_ = true;
    booted_ = false;
    interval_us_ = 50;
    events.push_back("rm started");
    arm();
  }

  // GSP-RM looks at its queue every 50 us while it has work, and backs off to every 2 ms while the host sends nothing (so that the long
  // timeouts of the failure tests do not cost a callback per 50 us of driver waiting).
  // Resume (15.3): GspFwSRMeta instead of the WPR metadata; GSP-RM restores itself from the S/R buffer and carries on over the queues it
  // already knows (the host rewrote the RM arguments for resume over the same shared memory), then sends INIT_DONE again.
  void resume_rm(const uint8_t* sr_meta, uint64_t libos_address) {
    if (r64(sr_meta + 0x08) != 2) violation("GspFwSRMeta revision");
    if (!queue_ || !rm_) {
      violation("resume without a cold boot");
      return;
    }
    if (libos_address != libos_address_) violation("resume with another libos page");
    if (never_active) return;
    bar0.poke(ga102() ? kGsp2 + 0x388 : kGsp2 + 0x240, ga102() ? 1u << 7 : 1u);
    gsp_.set(0x040, 0);
    rm_running_ = true;
    interval_us_ = 50;
    events.push_back("rm resumed");
    if (!no_init_done) {
      if (!rm_->event(kInitDone, {})) violation("message queue full");
      events.push_back("init done");
    }
    arm();
  }

  void arm() {
    time.at(interval_us_, [this] {
      if (!alive_ || !rm_running_) return;
      const bool busy = service();
      interval_us_ = busy ? 50 : (interval_us_ * 2 > 2000 ? 2000 : interval_us_ * 2);
      arm();
    });
  }

  bool service() {
    const bool busy = rm_->service() != 0;
    for (const std::string& v : queue_->violations) violation("queue: " + v);
    queue_->violations.clear();
    if (!booted_ && saw_system_info_ && saw_registry_) {
      booted_ = true;
      if (send_sequencer) {
        // GSP_RUN_CPU_SEQUENCER: bufferSize 64, cmdIndex 2, REG_WRITE {addr, value} (8.10).
        Bytes program(0x28, 0);
        put32(program, 0, 64);
        put32(program, 4, 3);
        put32(program, 0x28, 0);
        put32(program, 0x2c, kSequencerScratch);
        put32(program, 0x30, kSequencerValue);
        if (!rm_->event(kRunCpuSequencer, program)) violation("message queue full");
      }
      if (!no_init_done) {
        if (!rm_->event(kInitDone, {})) violation("message queue full");
        events.push_back("init done");
      }
    }
    return busy;
  }

  static void put32(Bytes& b, size_t at, uint32_t v) {
    if (b.size() < at + 4) b.resize(at + 4);
    memcpy(b.data() + at, &v, 4);
  }
  static void put64(Bytes& b, size_t at, uint64_t v) {
    if (b.size() < at + 8) b.resize(at + 8);
    memcpy(b.data() + at, &v, 8);
  }

  bool answer(const FakeNvGspRm::Command& c, Bytes& reply, uint32_t& result) {
    if (c.function == kSetSystemInfo) saw_system_info_ = true;
    if (c.function == kSetRegistry) saw_registry_ = true;
    if (!booted_ && c.function != kSetSystemInfo && c.function != kSetRegistry) violation("RPC " + std::to_string(c.function) + " before INIT_DONE");
    if (c.function == kStaticInfo) {
      result = static_info_status;
      static_info(reply);
      return true;
    }
    if (c.function == kUnloading) {
      result = unload_reply_result;
      unloaded();
      return true;
    }
    if (c.function == FakeNvGspRm::kAlloc) {
      const uint32_t class_id = FakeNvGspRm::get32(c.payload, 12);
      allocated_classes.push_back(class_id);
      if (class_id == alloc_status_class) FakeNvGspRm::put32(reply, 0x10, 0x1f);
      return true;
    }
    if (c.function == FakeNvGspRm::kFree) {
      freed_objects.push_back(FakeNvGspRm::get32(c.payload, 8));
      return true;
    }
    if (c.function == FakeNvGspRm::kControl) {
      control(FakeNvGspRm::get32(c.payload, 8), c.payload, reply);
      return true;
    }
    // ALLOC_MEMORY (the FBSR lists of 15.2) is answered with its fixed part: an echo of a long page list would not fit the ring.
    if (c.function == 4 && reply.size() > 0x38) reply.resize(0x38);
    others.push_back(c.function);
    return true;
  }

  void static_info(Bytes& reply) {
    uint32_t bytes, regions, client, device, subdevice;
    if (r570_) {
      namespace L = hardware::nv_gsp::r570::GspStaticConfigInfo;
      bytes = L::kBytes, regions = L::kFbRegionInfoParams, client = L::kHInternalClient, device = L::kHInternalDevice, subdevice = L::kHInternalSubdevice;
    } else {
      namespace L = hardware::nv_gsp::r535::GspStaticConfigInfo;
      bytes = L::kBytes, regions = L::kFbRegionInfoParams, client = L::kHInternalClient, device = L::kHInternalDevice, subdevice = L::kHInternalSubdevice;
    }
    if (reply.size() != bytes) violation("GET_GSP_STATIC_INFO request of " + std::to_string(reply.size()) + " bytes");
    reply.assign(bytes, 0);
    // One usable region from 0 to 16 MiB below the non-WPR heap, one reserved region above it.
    put32(reply, regions, no_usable_region ? 0 : 2);
    const uint64_t end = non_wpr_heap_offset_ - 16 * kMiB;
    put64(reply, regions + 8, 0);
    put64(reply, regions + 16, end - 1);
    reply[regions + 8 + 0x1d] = 1;   // supportCompressed... (any attribute; only "reserved" and "protected" decide usability)
    put64(reply, regions + 8 + 0x30, end);
    put64(reply, regions + 8 + 0x30 + 8, non_wpr_heap_offset_ - 1);
    put64(reply, regions + 8 + 0x30 + 16, 0x1000);   // reserved
    put32(reply, client, kInternalClient);
    put32(reply, device, kInternalDevice);
    put32(reply, subdevice, kInternalSubdevice);
    if (r570_) {
      namespace L = hardware::nv_gsp::r570::GspStaticConfigInfo;
      namespace F = hardware::nv_gsp::r570::FW_WPR_LAYOUT_OFFSET;
      put64(reply, L::kFwWprLayoutOffset + F::kNonWprHeapOffset, booter() ? non_wpr_heap_offset_ : fmc_non_wpr_heap_offset());
      put64(reply, L::kFwWprLayoutOffset + F::kFrtsOffset, booter() ? frts_offset_ : fmc_frts_offset());
    }
  }

  void control(uint32_t cmd, const Bytes& request, Bytes& reply) {
    if (FakeNvGspRm::get32(request, 0) != kInternalClient || FakeNvGspRm::get32(request, 4) != kInternalSubdevice) {
      // The host's own client is fine too, but post-init must use RM's internal objects (7.5).
      if (!booted_) violation("control before INIT_DONE");
    }
    const size_t at = 24;
    if (cmd == 0x20800137) put32(reply, at, 0x1);                                         // GPC 0
    if (cmd == 0x20800138) put32(reply, at + 4, 0x3);                                     // TPCs 0 and 1
    if (cmd == 0x20800a1c) put64(reply, at + 8, 4 * kMiB);                                // L2 size
    if (cmd == 0x20800a5c) {
      // One entry: the GSP's interrupt (engine 0x31 in 535.113.01, 0x32 in 570.144) at vector 0x81.
      put32(reply, at, 1);
      reply[at + 4] = r570_ ? 0x32 : 0x31;
      reply[at + 5] = 0;
      put32(reply, at + 4 + 8, 0x81);
      put32(reply, at + 4 + 12, 0x181);
    }
  }

  void unloaded() {
    events.push_back("unloading guest driver");
    rm_running_ = false;
    if (no_processor_suspended) return;
    if (booter()) {
      gsp_.set(0x040, 0x80000000u);
    } else {
      gsp_.set(0x040, 0x80000000u);
      if (!fmc_never_halts) bar0.poke(kGsp2 + 0x388, 1u << 4);
    }
  }

  uint16_t chip_id_;
  int family_;
  bool r570_;
  uint64_t vram_mib_;
  FakeNvGspFalcon gsp_, sec2_;
  FakeNvGspFsp fsp_;
  std::unique_ptr<FakeNvGspQueue> queue_;
  std::unique_ptr<FakeNvGspRm> rm_;
  bool alive_ = true, rm_running_ = false, booted_ = false, saw_system_info_ = false, saw_registry_ = false;
  uint64_t frts_offset_ = 0, non_wpr_heap_offset_ = 0, wpr_meta_address_ = 0;
  uint64_t interval_us_ = 50;
  uint64_t libos_address_ = 0;
  uint32_t wpr2_lo_ = 0, wpr2_hi_ = 0;
};

}  // namespace drivertest
