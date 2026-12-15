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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvBar.hpp"

namespace hardware {
namespace nv {

namespace {

// ---- Registers (BAR0), checked against nouveau in Linux 7.2. ----
//   Fermi..Volta   0x001704 BAR1 instance: bit 31 valid, bits 29:28 target (VRAM 0), 27:0 address >> 12 (gf100_bar_bar1_init)
//                  0x001714 BAR2 instance, same layout (bit 30: "bar2_halve", not used) (gf100_bar_bar2_init)
//                  0x001710 bind status: bits 1:0 BAR1 busy, 3:2 BAR2 busy (gm107_bar_bar1_wait, gm107_bar_bar2_wait: from GM107 on)
//   Fermi, Kepler  no status: two write flushes after each bind instead (gf100_bar_bar1_wait)
//   Turing, GA10x  0xb80f40 BAR1 instance, 0xb80f48 BAR2 instance, 0xb80f50 bind status (tu102_bar_*; every Ampere uses tu102_bar)
//   all (G84+)     0x070000 = 1 flushes the BAR write path; bit 1 reads 1 while it runs, 2 s (g84_bar_flush)
constexpr uint32_t kGfBar1Inst = 0x001704, kGfBar2Inst = 0x001714, kGfBarStatus = 0x001710;
constexpr uint32_t kTuBar1Inst = 0xb80f40, kTuBar2Inst = 0xb80f48, kTuBarStatus = 0xb80f50;
constexpr uint32_t kBarFlush = 0x070000;

}  // namespace

NvBar::NvBar(INvRegisters& regs, const Chip& chip, INvMemory& tables, NvTlb& tlb, INvLock& bar1_lock, INvLock& bar2_lock, NvTimeouts timeouts)
    : regs_(regs), chip_(chip), tables_(tables), flush_lock_(bar1_lock), timeouts_(timeouts), bar1_(tables, chip, bar1_lock, &tlb), bar2_(tables, chip, bar2_lock, &tlb) {}

NvBar::~NvBar() {
  tables_.release(bar1_inst_);
  tables_.release(bar2_inst_);
}

bool NvBar::poll_clear(uint32_t offset, uint32_t mask) {
  for (uint32_t i = 0; i <= timeouts_.register_us; ++i) {
    if (!(regs_.read32(offset) & mask)) return true;
    regs_.delay_us(1);
  }
  return false;
}

BarStatus NvBar::init(uint64_t bar1_bytes, uint64_t bar2_bytes, uint64_t keep_linear_bytes) {
  if (chip_.family < Family::Fermi || chip_.family > Family::Ampere) [[unlikely]] return BarStatus::Unsupported;
  if (ready_ || bar1_bytes < (1u << 20) || bar2_bytes < (1u << 20) || (bar1_bytes & (bar1_bytes - 1)) || (bar2_bytes & (bar2_bytes - 1))) [[unlikely]]
    return BarStatus::BadSize;
  keep_linear_bytes = (keep_linear_bytes + 0xFFFF) & ~uint64_t{0xFFFF};
  if (keep_linear_bytes >= bar1_bytes) [[unlikely]] return BarStatus::BadSize;

  bar2_inst_ = tables_.allocate(MemoryTarget::Vram, 0x1000, 0x1000);
  bar1_inst_ = tables_.allocate(MemoryTarget::Vram, 0x1000, 0x1000);
  if (!bar1_inst_.valid() || !bar2_inst_.valid()) [[unlikely]] return BarStatus::NoMemory;
  if (!bar2_.init(0, bar2_bytes, true) || !bar1_.init(keep_linear_bytes ? keep_linear_bytes : 0, bar1_bytes, true)) [[unlikely]] return BarStatus::NoMemory;
  if (keep_linear_bytes) {
    GpuMemory linear;
    linear.gpu_address = 0;
    linear.bytes = keep_linear_bytes;
    linear.target = MemoryTarget::Vram;
    if (!bar1_.map(0, linear, 0, keep_linear_bytes)) [[unlikely]] return BarStatus::NoMemory;
  }
  if (!bar2_.join(bar2_inst_) || !bar1_.join(bar1_inst_)) [[unlikely]] return BarStatus::NoMemory;
  if (!flush_writes()) [[unlikely]] return BarStatus::Timeout;   // (the tables must be in VRAM before the GPU is told where they are)

  const bool turing = chip_.family >= Family::Turing;
  if (!bind(turing ? kTuBar2Inst : kGfBar2Inst, bar2_inst_, 0x0000000C) || !bind(turing ? kTuBar1Inst : kGfBar1Inst, bar1_inst_, 0x00000003)) [[unlikely]] {
    fini();
    return BarStatus::Timeout;
  }
  ready_ = true;
  return BarStatus::Ok;
}

bool NvBar::bind(uint32_t instance_register, const GpuMemory& instance, uint32_t busy_mask) {
  programmed_ = true;
  regs_.write32(instance_register, 0x80000000u | static_cast<uint32_t>(instance.gpu_address >> 12));
  if (chip_.family < Family::Maxwell) return flush_writes() && flush_writes();
  return poll_clear(chip_.family >= Family::Turing ? kTuBarStatus : kGfBarStatus, busy_mask);
}

void NvBar::fini() {
  if (!programmed_) return;
  const bool turing = chip_.family >= Family::Turing;
  regs_.mask(turing ? kTuBar1Inst : kGfBar1Inst, 0x80000000u, 0);
  regs_.mask(turing ? kTuBar2Inst : kGfBar2Inst, 0x80000000u, 0);
  programmed_ = false;
  ready_ = false;
}

bool NvBar::flush_writes() {
  NvLockGuard guard(flush_lock_);
  regs_.write32(kBarFlush, 1);
  return poll_clear(kBarFlush, 2);
}

}  // namespace nv
}  // namespace hardware
