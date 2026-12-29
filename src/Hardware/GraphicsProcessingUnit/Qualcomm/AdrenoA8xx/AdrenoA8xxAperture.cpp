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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxAperture.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuAccess.hpp"

namespace hardware::adreno_a8xx {

bool AdrenoA8xxAperture::set_slice_mask(uint32_t mask) {
  if (mask == 0 || mask > 0xffu) [[unlikely]] return false;
  kernel::ScopedMutex guard(lock_);
  slice_mask_ = mask;
  first_slice_ = adreno_a8xx::first_slice(mask);
  return true;
}

void AdrenoA8xxAperture::power_lost() {
  kernel::ScopedMutex guard(lock_);
  cached_ = kUnknown;
}

void AdrenoA8xxAperture::set(uint32_t value) {
  if (cached_ == value) return;
  gpu_.write32(uint64_t{reg::gpu::kCpApertureCntlHost} * 4, value);
  cached_ = value;
  ++writes_;
  // The selected copy must not be touched before the selection has landed.
  adreno_gmu::device_write_barrier();
}

AdrenoA8xxAperture::Scope::Scope(AdrenoA8xxAperture& aperture) : a_(aperture) { a_.lock_.lock(); }

AdrenoA8xxAperture::Scope::~Scope() {
  clear();
  a_.lock_.unlock();
}

void AdrenoA8xxAperture::Scope::select(Pipe pipe) { a_.set(aperture_value(pipe, 0, false)); }

void AdrenoA8xxAperture::Scope::select_for_read(Pipe pipe) { a_.set(aperture_value(pipe, a_.first_slice_, false)); }

bool AdrenoA8xxAperture::Scope::select_slice(Pipe pipe, uint32_t slice) {
  if (slice >= 8 || (a_.slice_mask_ & (1u << slice)) == 0) [[unlikely]] return false;
  a_.set(aperture_value(pipe, slice, true));
  return true;
}

void AdrenoA8xxAperture::Scope::select_cluster(Pipe pipe, uint32_t cluster, uint32_t context) {
  a_.set(aperture_value(pipe, 0, false, cluster, context));
}

bool AdrenoA8xxAperture::Scope::select_slice_cluster(Pipe pipe, uint32_t slice, uint32_t cluster, uint32_t context) {
  if (slice >= 8 || (a_.slice_mask_ & (1u << slice)) == 0) [[unlikely]] return false;
  a_.set(aperture_value(pipe, slice, true, cluster, context));
  return true;
}

void AdrenoA8xxAperture::Scope::clear() { a_.set(aperture_value(Pipe::None, a_.first_slice_, false)); }

}  // namespace hardware::adreno_a8xx
