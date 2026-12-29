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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiUapi.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiFb.hpp"

namespace hardware::nv_fermi {

namespace mf = nv_memfifo;

namespace {

void add(NvFermiClassList& list, uint16_t cls) {
  if (cls == 0 || list.count >= kNvfMaxClasses) return;
  list.classes[list.count++] = cls;
}

}  // namespace

NvFermiClassList nvf_channel_classes(const NvFermiChip& chip, const NvFermiEnginesUp& up) {
  NvFermiClassList list;
  add(list, kNvfClassChannel);
  if (up.gr) {
    const NvFermiClasses& c = chip.classes;
    add(list, c.twod);
    add(list, c.m2mf);
    for (uint8_t i = 0; i < c.three_d_count && i < 3; ++i) add(list, c.three_d[i]);
    for (uint8_t i = 0; i < c.compute_count && i < 2; ++i) add(list, c.compute[i]);
  }
  if ((up.copy & kNvfCopyEngine0) != 0 && chip.has_copy_engine(0)) add(list, kNvfClassCopy0);
  if ((up.copy & kNvfCopyEngine1) != 0 && chip.has_copy_engine(1)) add(list, kNvfClassCopy1);
  if ((up.video & 1u) != 0) add(list, kNvfClassMsvld);
  if ((up.video & 2u) != 0) add(list, kNvfClassMspdec);
  if ((up.video & 4u) != 0) add(list, kNvfClassMsppp);
  return list;
}

mf::NvMemFifoErrno NvFermiUapiDevice::getparam(uint64_t param, uint64_t* value) {
  if (!device_.running()) [[unlikely]] return mf::NvMemFifoErrno::Enodev;
  mf::NvMemFifoChip chip;
  if (!nvf_memfifo_chip(device_.chip(), &chip)) [[unlikely]] return mf::NvMemFifoErrno::Enodev;
  lost_ = false;
  uint64_t out = 0;
  const mf::NvMemFifoErrno error = mf::nvmf_uapi_getparam(chip, *this, param, &out);
  if (lost_) [[unlikely]] return mf::NvMemFifoErrno::Enodev;
  if (error != mf::NvMemFifoErrno::Ok) [[unlikely]] return error;
  *value = out;
  return mf::NvMemFifoErrno::Ok;
}

namespace {

mf::NvMemFifoErrno zbc_errno(NvFermiStatus status) {
  switch (status) {
    case NvFermiStatus::Ok: return mf::NvMemFifoErrno::Ok;
    case NvFermiStatus::BadArgument: return mf::NvMemFifoErrno::Einval;
    case NvFermiStatus::NoSpace: return mf::NvMemFifoErrno::Enospc;
    default: return mf::NvMemFifoErrno::Enodev;   // Unsupported: no PGRAPH to hold the table
  }
}

}  // namespace

mf::NvMemFifoErrno NvFermiUapiDevice::zbc_color(uint8_t format, const uint32_t (&ds)[4], const uint32_t (&l2)[4], uint8_t* index) {
  return zbc_errno(device_.zbc_color(format, ds, l2, index));
}

mf::NvMemFifoErrno NvFermiUapiDevice::zbc_depth(uint8_t format, uint32_t ds, uint32_t l2, uint8_t* index) {
  return zbc_errno(device_.zbc_depth(format, ds, l2, index));
}

uint64_t NvFermiUapiDevice::gpu_time_ns() {
  uint64_t now = 0;
  const NvFermiStatus status = device_.gpu_time_ns(&now);
  if (status != NvFermiStatus::Ok) [[unlikely]] {
    lost_ = true;   // NoDevice, Timeout (a high word that never settles is a GPU in trouble) or a device that stopped
    return 0;
  }
  return now;
}

Optional<uint64_t> NvFermiUapiDevice::graph_units() {
  NvFermiGrTopology topology;
  const NvFermiStatus status = device_.gr_topology(&topology);
  if (status != NvFermiStatus::Ok) [[unlikely]] {
    lost_ = status != NvFermiStatus::DeviceError;
    return Optional<uint64_t>();
  }
  return Optional<uint64_t>(topology.graph_units());
}

}  // namespace hardware::nv_fermi
