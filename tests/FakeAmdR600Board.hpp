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

// A made-up R600/R700 board for the host tests of the sequence driver (docs/Hardware/AMD/R600R700.md 7.1, 7.2, 7.7): the register
// model of BAR 2 with a posted card's memory configuration, VRAM behind BAR 0, the made-up CP (FakeAmdR600Cp) and DMA engine
// (FakeAmdR600Dma) reaching memory as the GPU does, and the microcode images of the chip.
//
// Assumptions of this model (from the document, not from hardware):
// - GPU addresses: the VRAM range starts at MC_VM_FB_LOCATION's start (16 MiB units, 7.4 step 7); the GTT range is VM context 0
//   (VM_CONTEXT0_PAGE_TABLE_START/BASE_ADDR in 4 KiB units, 9.3); a GTT page translates through the 64-bit entry in VRAM: valid bit 0,
//   the page address in bits 39:12 (a bus address, which in these tests is the host pointer of DmaArena memory below 4 GiB). An entry
//   without the valid bit is a fault (the CP or DMA model counts a bad address).
// - The CP learns its ring from the CP_RB_BASE write (256-byte units) and its write-back page from CP_RB_RPTR_ADDR(_HI); the DMA engine
//   its ring from DMA_RB_BASE. The ring sizes are the sequence's (7.1 step 8).
// - The VM flush request answers "done" at once; SRBM_STATUS, GRBM_STATUS and DMA_STATUS_REG read idle; the PLLs and the RLC need no answer.
// - There is no IH ring model: a fence interrupt (EOP, ring interrupt, DMA trap) runs the sequence driver's thread half directly,
//   as the deferred work would.
#pragma once
#include <stdint.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdR600Cp.hpp"
#include "FakeAmdR600Dma.hpp"
#include "FakeAmdR600Vram.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Asic.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeAmdR600Board final : public hardware::amd_r600::IAmdR600Board, public hardware::amd_r600::IAmdR600PciControl {
 public:
  static constexpr uint64_t kVramBytes = 64ull << 20;

  explicit FakeAmdR600Board(const hardware::amd_r600::AmdR600Chip& c, bool posted = true)
      : chip(c), mmio(bar, chip, time), cp(bar), dma(bar, c.r7xx()) {
    using namespace hardware::amd_r600;
    if (posted) poke_memory();
    bar.poke(r6::kDmaStatusReg, r6::kDmaStatusReg_DmaIdle.mask());   // the DMA engine reads idle
    bar.define(r6::kVmContext0RequestResponse).on_write([this](uint64_t) { bar.poke(r6::kVmContext0RequestResponse, 1u << 4); });
    bar.define(r6::kCpRbBase).on_write([this](uint64_t v) {
      cp.set_ring(reinterpret_cast<uint32_t*>(resolve(v << 8, 4)), static_cast<uint32_t>(kGfxRingBytes / 4));
    });
    bar.define(r6::kCpRbRptrAddrHi).on_write([this](uint64_t hi) {
      const uint64_t page = (bar.peek(r6::kCpRbRptrAddr) & ~uint64_t{0xFFF}) | (hi & 0xFF) << 32;
      cp.set_writeback(resolve(page, 4096));
    });
    bar.define(r6::kDmaRbBase).on_write([this](uint64_t v) {
      dma.set_ring(reinterpret_cast<uint32_t*>(resolve(v << 8, 4)), static_cast<uint32_t>(kDmaRingBytes / 4));
    });
    cp.resolve = [this](uint64_t a, uint64_t n) { return resolve(a, n); };
    dma.resolve = [this](uint64_t a, uint64_t n) { return resolve(a, n); };
    cp.on_eop = [this] { if (asic) (void)asic->service(); };
    dma.on_trap = [this] { if (asic) (void)asic->service(); };
    make_firmware();
  }

  // A card the firmware posted: 64 MiB, one 64-bit channel.
  void poke_memory() {
    using namespace hardware::amd_r600;
    bar.poke(r6::kConfigMemsize, kVramBytes);
    if (chip.r7xx()) {
      bar.poke(r7::kMcArbRamcfg, 1u << 8);
    } else {
      bar.poke(r6::kRamcfg, 1u << 7);
    }
    bar.poke(r6::kChmap, 1u << 12);
  }

  hardware::amd_r600::AmdR600AsicConfig config() {
    hardware::amd_r600::AmdR600AsicConfig c;
    c.vram = &vram;
    c.bar0_bytes = kVramBytes;
    c.gtt_bytes = 64ull << 20;
    c.firmware = &source;
    c.board = this;
    c.pci = this;
    return c;
  }

  // GPU address -> host memory, as the GPU reaches it (see the assumptions above). Null for an address nothing backs.
  uint8_t* resolve(uint64_t address, uint64_t bytes) {
    using namespace hardware::amd_r600;
    const AmdR600GenerationRegisters& regs = generation_registers(chip.generation());
    const uint64_t vram_start = (bar.peek(regs.mc_fb_location) & 0xFFFF) << 24;
    if (address >= vram_start && address - vram_start < kVramBytes && bytes <= kVramBytes - (address - vram_start)) {
      return vram.data() + (address - vram_start);
    }
    const uint64_t gtt_start = bar.peek(regs.vm_context0_table_start) << 12;
    const uint64_t gtt_end = (bar.peek(regs.vm_context0_table_end) << 12) | 0xFFF;
    const uint64_t table = bar.peek(regs.vm_context0_table_base) << 12;
    if (gtt_start == 0 || address < gtt_start || address > gtt_end || table < vram_start) return nullptr;
    const uint64_t entry = vram.peek64(table - vram_start + (address - gtt_start) / 4096 * 8);
    if ((entry & 1) == 0 || (address & 0xFFF) + bytes > 4096) return nullptr;
    ++gtt_hits;
    return reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(entry & 0xFFFFFFFFFF000ull)) + (address & 0xFFF);
  }

  // --- IAmdR600Board
  bool post() override {
    ++posts;
    if (!post_works) return false;
    poke_memory();
    return true;
  }
  // --- IAmdR600PciControl
  bool config_write32(uint32_t offset, uint32_t value) override {
    config_writes.push_back({offset, value});
    if (offset == hardware::amd_r600::kPciResetOffset && value == hardware::amd_r600::kPciResetValue && on_pci_reset) on_pci_reset();
    return true;
  }
  void set_bus_master(bool on) override { bus_master.push_back(on); }

  FakeDriverTime time;
  RegisterModel bar{"bar2", 0x10000};
  FakeAmdR600Vram vram{kVramBytes};
  DmaArena arena{64ull << 20};
  hardware::amd_r600::AmdR600Chip chip;
  hardware::amd_r600::AmdR600Mmio mmio;
  FakeAmdR600Cp cp;
  FakeAmdR600Dma dma;
  hardware::amd_r600::AmdR600Asic* asic = nullptr;   // the driver the fence interrupts go to
  bool post_works = true;
  uint32_t posts = 0;
  uint64_t gtt_hits = 0;
  std::vector<RegisterModel::Write> config_writes;
  std::vector<bool> bus_master;
  std::function<void()> on_pci_reset;

  // The microcode set of the chip (8.1 sizes), each image a recognisable pattern; drop or resize one to test the failures.
  std::vector<std::pair<std::string, std::vector<uint8_t>>> files;
  void make_firmware() {
    const hardware::amd_r600::AmdR600FirmwareNames names = chip.firmware_names();
    const hardware::amd_r600::AmdR600FirmwareSizes sizes = chip.firmware_sizes();
    files.clear();
    auto add = [this](const char* name, uint32_t bytes, uint8_t seed) {
      std::vector<uint8_t> image(bytes);
      for (uint32_t i = 0; i < bytes; ++i) image[i] = static_cast<uint8_t>(seed + i * 7);
      files.push_back({name, image});
    };
    add(names.pfp, sizes.pfp_bytes, 1);
    add(names.me, sizes.me_bytes, 2);
    add(names.rlc, sizes.rlc_bytes, 3);
    refresh_source();
  }
  void refresh_source() {
    images.clear();
    for (const auto& f : files) {
      images.push_back({StringView(f.first.c_str()),
                        ConstByteView(f.second.data(), f.second.size())});
    }
    source = hardware::driver::MemoryFirmwareSource(ArrayView<const hardware::driver::MemoryFirmwareSource::Image>(images.data(), images.size()));
  }
  std::vector<hardware::driver::MemoryFirmwareSource::Image> images;
  hardware::driver::MemoryFirmwareSource source{ArrayView<const hardware::driver::MemoryFirmwareSource::Image>()};
};

}  // namespace drivertest
