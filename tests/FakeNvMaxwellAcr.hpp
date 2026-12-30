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

// The ACR falcons of a Maxwell / Pascal discrete board (FakeNvMaxwellBoard), written from docs/Hardware/Nvidia/MaxwellPascal.md 5.5, 8.3-8.8
// and the Falcon unit's document, not from the unit's code: the PMU (GM200..GP100: the HS falcon; GP102..GP108: the unload falcon) and,
// on GP102..GP108, SEC2 at the PTOP base 0x087000 with its reset bit 22, both the Falcon unit's model (tests/FakeNvFalcon.hpp, read only),
// the SEC2 RTOS (tests/FakeNvFalconRtos.hpp, read only), the memory controller's WPR query (0x100cd4) and VRAM as the driver wrote it
// through the PRAMIN window.
//
// VRAM: what the driver wrote through the PRAMIN window (FakeNvMaxwellBoard::pramin_vram()). The log must not be cleared between the
// writes and the HS run that reads them.
//
// The HS firmware (the callback of a CPU start), as the document describes the HS ACR:
//   H1. It finds its data through the boot-loader descriptor at DMEM 0 (u64 data_dma_base at 0x40), a virtual address in the space of
//       the instance block the falcon is bound to (8.7 step 2: bits 27:0 address >> 12, bits 29:28 target, VRAM required): the PDB word
//       at +0x200 / +0x204 and the page walk of 9.1 / 9.2 (FakeNvMaxwellWalk.hpp). A marker byte at data + 0x2f0 tells the load image
//       from the unload image (tests/FakeNvMaxwellFirmware.hpp).
//   H2. The load image protects the region of its flcn_acr_desc (v0: start / end >> 8 at 0x210 / 0x214; v1: 0x220 / 0x224, shadow at
//       0x238) and reports it through 0x100cd4 (2: start >> 8, 3: (end - 0x20000) >> 8). It reads the WPR image where the driver put it
//       (v0: the WPR start; v1: the shadow half) and checks the header list (the first falcon ID, then a 0xffffffff terminator within
//       the 11 headers), then halts with `load_mailbox` (0: success).
//   H3. The unload image halts with the chip's success value (GM200 / GP100: 0; GP102..GP108: 0x1d) unless `unload_mailbox` says other.
//   H4. On GP102..GP108 the next CPU start of SEC2 after a successful load runs the RTOS: the init message, then BOOTSTRAP_FALCON
//       commands answered with `bootstrap_error`, and UNLOAD answered by halting SEC2.
//   H5. The RTOS, not the driver, routes its interrupts: at its start it sets IRQDEST bits 4 (halt) and 6 (SWGEN0), so that a halt and
//       its messages reach the host's interrupt.
#pragma once
#include <stdint.h>
#include <string.h>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include "FakeNvFalcon.hpp"
#include "FakeNvFalconRtos.hpp"
#include "FakeNvMaxwellBoard.hpp"
#include "FakeNvMaxwellFirmware.hpp"
#include "FakeNvMaxwellWalk.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconChip.hpp"

namespace nvmtest {

class FakeNvMaxwellAcr {
 public:
  static constexpr uint32_t kSec2Base = 0x087000, kSec2Reset = 22, kPmuBase = 0x10a000;

  explicit FakeNvMaxwellAcr(FakeNvMaxwellBoard& board) : board_(board), bar0_(board.bar0) {
    using namespace hardware::nv_falcon;
    v1_ = board.chipset >= 0x132;
    expected_unload_ = v1_ ? 0x1d : 0;
    unload_mailbox = expected_unload_;
    NvFalconChip fchip;
    if (!nv_falcon_chip(board.chipset, &fchip)) violations_.push_back("no falcon chip for the board");
    NvFalconConfig pmu_config;
    if (nv_falcon_config(fchip, NvFalconEngine::Pmu, NvFalconEngineSpec{}, &pmu_config) != NvFalconStatus::Ok)
      violations_.push_back("no PMU configuration");
    pmu = std::make_unique<drivertest::FakeNvFalcon>(board.gpu, options(pmu_config));
    if (v1_) {
      NvFalconEngineSpec spec;
      spec.ptop_base = kSec2Base;
      spec.enable_mask = 1u << kSec2Reset;
      NvFalconConfig sec2_config;
      if (nv_falcon_config(fchip, NvFalconEngine::Sec2, spec, &sec2_config) != NvFalconStatus::Ok)
        violations_.push_back("no SEC2 configuration");
      sec2 = std::make_unique<drivertest::FakeNvFalcon>(board.gpu, options(sec2_config));
      drivertest::FakeNvFalconRtos::Options f;
      f.kind = drivertest::FakeNvFalconRtos::Kind::Sec2;
      f.base = kSec2Base;
      // SEC2's queue registers (Falcon.Registers.md): command head / tail 0xa00 / 0xa04, message 0xa30 / 0xa34, stride 8.
      f.command_head = 0xa00, f.command_tail = 0xa04, f.command_stride = 8;
      f.message_head = 0xa30, f.message_tail = 0xa34, f.message_stride = 8;
      f.command = {0x1000, 0x100, 0};
      f.command_low = {0x1100, 0x80, 1};
      f.message = {0x1800, 0x100, 0};
      rtos = std::make_unique<drivertest::FakeNvFalconRtos>(board.gpu, *sec2, f);
      rtos_start_ = sec2->on_start;
      rtos->on_command = [this](const std::vector<uint8_t>& cmd) { return answer(cmd); };
      sec2->on_start = [this](drivertest::FakeNvFalcon& falcon) {
        if (rtos_next_) {
          rtos_next_ = false;
          ++rtos_starts;
          // H5: the RTOS routes its halt and SWGEN0 (IRQSTAT bits 4 and 6) to the host through IRQDEST (0x01c).
          bar0_.write(kSec2Base + 0x01c, 4, bar0_.peek(kSec2Base + 0x01c) | 0x50);
          rtos_start_(falcon);
          return;
        }
        run_hs(falcon);
      };
      pmu->on_start = [this](drivertest::FakeNvFalcon& falcon) { run_hs(falcon); };   // the unload runs on the PMU (8.6 step 6)
      // 8.7 step 2: the GP102..GP108 PMU reports its bind status at 0x0dc bits 14:12; the Falcon unit's model keeps it behind ICD
      // (0x200 = 0x30e, then 0x20c), so the board shows it at 0x0dc too.
      bar0_.define(kPmuBase + 0x0dc).on_read([this](uint64_t) -> uint64_t {
        bar0_.write(kPmuBase + 0x200, 4, 0x30e);
        return bar0_.read(kPmuBase + 0x20c, 4) & 0x7000;
      });
    } else {
      pmu->on_start = [this](drivertest::FakeNvFalcon& falcon) { run_hs(falcon); };
    }
    // 5.5 / 8.5: the memory controller's WPR query.
    bar0_.define(0x100cd4).on_write([this](uint64_t v) {
      if (v == 2) bar0_.poke(0x100cd4, static_cast<uint32_t>(wpr_start >> 8) | 2);
      if (v == 3) bar0_.poke(0x100cd4, static_cast<uint32_t>((wpr_end > 0x20000 ? wpr_end - 0x20000 : 0) >> 8) | 3);
    });
  }
  FakeNvMaxwellAcr(const FakeNvMaxwellAcr&) = delete;
  FakeNvMaxwellAcr& operator=(const FakeNvMaxwellAcr&) = delete;

  // VRAM [address, address + bytes) as the PRAMIN writes in the log left it (bytes never written read 0).
  std::vector<uint8_t> vram(uint64_t address, uint64_t bytes) const {
    const std::map<uint64_t, std::vector<uint8_t>> pages = vram_pages();
    std::vector<uint8_t> out(bytes, 0);
    for (uint64_t i = 0; i < bytes; ++i) {
      const auto it = pages.find((address + i) & ~uint64_t{0xfff});
      if (it != pages.end()) out[i] = it->second[(address + i) & 0xfff];
    }
    return out;
  }

  // Knobs.
  uint32_t load_mailbox = 0;        // H2: what the load image halts with
  uint32_t unload_mailbox = 0;      // H3
  uint64_t skew = 0;                // the protected region starts this much above the descriptor's start
  uint32_t bootstrap_error = 0;     // H4

  // What the firmware saw.
  uint32_t loads = 0, unloads = 0, rtos_starts = 0;
  uint64_t wpr_start = 0, wpr_end = 0, shadow = 0;
  uint64_t instance = 0;            // the instance block of the last HS run
  bool image_in_place = false;
  uint32_t first_falcon = 0xffffffffu;
  std::vector<std::vector<uint8_t>> bootstraps;
  uint32_t unload_commands = 0;

  std::unique_ptr<drivertest::FakeNvFalcon> pmu, sec2;
  std::unique_ptr<drivertest::FakeNvFalconRtos> rtos;

  std::vector<std::string> violations() const {
    std::vector<std::string> all = violations_;
    for (const drivertest::FakeNvFalcon* f : {pmu.get(), sec2.get()}) {
      if (!f) continue;
      for (const std::string& v : f->violations()) all.push_back(v);
    }
    return all;
  }

 private:
  static drivertest::FakeNvFalcon::Options options(const hardware::nv_falcon::NvFalconConfig& config) {
    drivertest::FakeNvFalcon::Options o;
    o.base = config.base;
    o.falcon2 = config.falcon2;
    o.pmc_mask = config.pmc_enable;
    o.engine_reset = config.engine_reset;
    o.fbif = config.fbif;
    o.pmu_bind = config.pmu_bind;
    o.icd_state = config.bind_state == hardware::nv_falcon::NvFalconBindState::Icd;
    o.imem_bytes = 0x8000;
    o.dmem_bytes = 0x4000;
    o.emem_bytes = config.emem ? 0x2000 : 0;
    o.debug_register = config.debug_register;
    return o;
  }
  static uint32_t le32(const uint8_t* b) { uint32_t v; memcpy(&v, b, 4); return v; }
  static uint64_t le64(const uint8_t* b) { uint64_t v; memcpy(&v, b, 8); return v; }

  std::map<uint64_t, std::vector<uint8_t>> vram_pages() const { return board_.pramin_vram(); }

  // H1-H3.
  void run_hs(drivertest::FakeNvFalcon& f) {
    const std::vector<uint8_t> d = f.dmem(0, 0x48);
    const uint64_t data_va = le64(d.data() + 0x40);
    const uint32_t bound = f.bound_instance();
    if ((bound & (1u << 30)) == 0 || ((bound >> 28) & 3) != 0) {
      violations_.push_back("HS run without a VRAM instance block bound");
      f.halt(0xdead);
      return;
    }
    instance = uint64_t{bound & 0x0fffffffu} << 12;
    std::map<uint64_t, std::vector<uint8_t>> pages = vram_pages();
    const FakeNvMaxwellWalker walker(bar0_, board_.chipset >= 0x130, [this, &pages](bool vram, uint64_t address, uint64_t bytes) -> uint8_t* {
      if (!vram) return board_.sysmem(address, bytes);
      const auto it = pages.find(address & ~uint64_t{0xfff});
      if (it == pages.end() || (address & 0xfff) + bytes > 0x1000) return nullptr;
      return it->second.data() + (address & 0xfff);
    });
    const auto inst = pages.find(instance);
    if (inst == pages.end()) {
      violations_.push_back("HS run: the instance block was never written");
      f.halt(0xdead);
      return;
    }
    const uint64_t pdb = le64(inst->second.data() + 0x200);
    uint8_t data[0x300];
    if (!walker.read(pdb, data_va, data, sizeof(data))) {
      violations_.push_back("HS run: the data of the HS image is not mapped in the ACR space");
      f.halt(0xdead);
      return;
    }
    if (data[0x2f0] == nvmfw::kMarkUnload) {
      ++unloads;
      f.halt(unload_mailbox);
      return;
    }
    if (data[0x2f0] != nvmfw::kMarkLoad) {
      violations_.push_back("HS run: neither the load nor the unload image");
      f.halt(0xdead);
      return;
    }
    ++loads;
    const uint32_t at = v1_ ? 0x220 : 0x210;
    wpr_start = (uint64_t{le32(data + at)} << 8) + skew;
    wpr_end = uint64_t{le32(data + at + 4)} << 8;
    shadow = v1_ ? uint64_t{le32(data + 0x238)} << 8 : 0;
    // The image: the WPR header list (v0 20-byte headers, v1 24-byte headers) ends with 0xffffffff within its 11 entries.
    const uint64_t image = v1_ ? shadow : wpr_start - skew;
    const auto first = pages.find(image);
    image_in_place = false;
    first_falcon = 0xffffffffu;
    if (first != pages.end()) {
      const uint32_t stride = v1_ ? 24 : 20;
      first_falcon = le32(first->second.data());
      for (uint32_t i = 0; i < 11 && !image_in_place; ++i) image_in_place = le32(first->second.data() + stride * i) == 0xffffffffu;
    }
    rtos_next_ = v1_ && load_mailbox == 0;
    f.halt(load_mailbox);
  }

  // H4: the RTOS's ACR unit.
  std::vector<uint8_t> answer(const std::vector<uint8_t>& cmd) {
    if (cmd.empty()) return {};
    if (cmd[0] == 0x06) {   // UNLOAD
      ++unload_commands;
      sec2->halt(0);
      return {0x06, 8, 0, 0, 0, 0, 0, 0};
    }
    if (cmd.size() >= 16 && cmd[0] == 0x08 && cmd[4] == 0) {   // BOOTSTRAP_FALCON
      bootstraps.push_back(cmd);
      std::vector<uint8_t> r(16, 0);
      r[0] = 0x08;
      r[8] = static_cast<uint8_t>(bootstrap_error);
      for (int i = 0; i < 4; ++i) r[12 + i] = cmd[12 + i];
      return r;
    }
    return {};
  }

  FakeNvMaxwellBoard& board_;
  drivertest::RegisterModel& bar0_;
  bool v1_ = false;
  bool rtos_next_ = false;
  uint32_t expected_unload_ = 0;
  std::function<void(drivertest::FakeNvFalcon&)> rtos_start_;
  std::vector<std::string> violations_;
};

}  // namespace nvmtest
