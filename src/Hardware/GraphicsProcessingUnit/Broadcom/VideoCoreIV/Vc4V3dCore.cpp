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

#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dCore.hpp"

namespace hardware::vc4_v3d {

void Vc4V3dCore::set_up_after_power_up() { v3d_.write32(reg::kVpmbase, 0); }

void Vc4V3dCore::clear_binner_overflow() {
  v3d_.write32(reg::kBpoa, 0);
  v3d_.write32(reg::kBpos, 0);
}

void Vc4V3dCore::enable_interrupts(bool outomem) {
  const uint32_t mask = interrupt_mask(outomem);
  v3d_.write32(reg::kIntctl, mask);
  v3d_.write32(reg::kIntdis, ~mask);
  v3d_.write32(reg::kIntena, mask);
}

void Vc4V3dCore::disable_interrupts() {
  v3d_.write32(reg::kIntdis, 0xffffffff);
  v3d_.write32(reg::kIntctl, 0xffffffff);
}

void Vc4V3dCore::enable_out_of_memory() { v3d_.write32(reg::kIntena, reg::kIntOutomem); }

uint32_t Vc4V3dCore::acknowledge(bool* dead) {
  const uint32_t status = v3d_.read32(reg::kIntctl);
  const bool gone = status == 0xffffffff;
  if (dead) *dead = gone;
  if (gone) [[unlikely]] return 0;
  if (status == 0) return 0;   // not this block's (or already taken): nothing to clear
  v3d_.write32(reg::kIntctl, status);
  if (status & reg::kIntOutomem) v3d_.write32(reg::kIntdis, reg::kIntOutomem);
  return status & kHandledInterrupts;
}

void Vc4V3dCore::supply_overflow(uint32_t bus_address, uint32_t bytes) {
  v3d_.write32(reg::kBpoa, bus_address);
  v3d_.write32(reg::kBpos, bytes);
  v3d_.write32(reg::kIntctl, reg::kIntOutomem);
  v3d_.write32(reg::kIntena, reg::kIntOutomem);
}

bool Vc4V3dCore::out_of_memory_asserted() {
  const uint32_t status = v3d_.read32(reg::kIntctl);
  return status != 0xffffffff && (status & reg::kIntOutomem) != 0;
}

void Vc4V3dCore::start_thread(ControlThread thread, uint32_t start, uint32_t end) {
  const uint32_t n = static_cast<uint32_t>(thread);
  v3d_.write32(reg::kL2cactl, reg::kL2cactl_L2cclr.mask());
  v3d_.write32(reg::kSlcactl, thread == ControlThread::Bin ? kClearAllSliceCaches : kClearTextureCaches);
  v3d_.write32(reg::ct_ca(n), start);
  v3d_.write32(reg::ct_ea(n), end);
}

void Vc4V3dCore::clear_shader_caches() { v3d_.write32(reg::kSlcactl, kClearShaderCaches); }

void Vc4V3dCore::capture_hang_state(HangRegisters* out) {
  out->ct0ca = v3d_.read32(reg::kCt0Ca);
  out->ct0ea = v3d_.read32(reg::kCt0Ea);
  out->ct1ca = v3d_.read32(reg::kCt1Ca);
  out->ct1ea = v3d_.read32(reg::kCt1Ea);
  out->ct0cs = v3d_.read32(reg::kCt0Cs);
  out->ct1cs = v3d_.read32(reg::kCt1Cs);
  out->ct0ra0 = v3d_.read32(reg::kCt0Ra0);
  out->ct1ra0 = v3d_.read32(reg::kCt1Ra0);
  out->bpca = v3d_.read32(reg::kBpca);
  out->bpcs = v3d_.read32(reg::kBpcs);
  out->bpoa = v3d_.read32(reg::kBpoa);
  out->bpos = v3d_.read32(reg::kBpos);
  out->vpmbase = v3d_.read32(reg::kVpmbase);
  out->dbge = v3d_.read32(reg::kDbge);
  out->fdbgo = v3d_.read32(reg::kFdbgo);
  out->fdbgb = v3d_.read32(reg::kFdbgb);
  out->fdbgr = v3d_.read32(reg::kFdbgr);
  out->fdbgs = v3d_.read32(reg::kFdbgs);
  out->errstat = v3d_.read32(reg::kErrstat);
}

bool Vc4V3dCore::start_counters(ArrayView<const uint8_t> events) {
  if (counters_ != 0 || events.empty() || events.size() > reg::kPerformanceCounters) [[unlikely]] return false;
  for (const uint8_t event : events)
    if (event >= kPerfEvents) [[unlikely]] return false;
  const uint32_t count = static_cast<uint32_t>(events.size());
  const uint32_t mask = count == 32 ? 0xffffffff : (1u << count) - 1;
  for (uint32_t i = 0; i < count; ++i) v3d_.write32(reg::pctrs(i), events[i]);
  v3d_.write32(reg::kPctrc, mask);
  v3d_.write32(reg::kPctre, reg::kPctre_Enable | mask);
  counters_ = count;
  return true;
}

bool Vc4V3dCore::stop_counters(ArrayView<uint64_t> totals) {
  if (counters_ == 0 || totals.size() != counters_) [[unlikely]] return false;
  for (uint32_t i = 0; i < counters_; ++i) totals[i] += v3d_.read32(reg::pctr(i));
  v3d_.write32(reg::kPctre, 0);
  counters_ = 0;
  return true;
}

}  // namespace hardware::vc4_v3d
