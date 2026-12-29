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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerUapi.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerTimer.hpp"

namespace hardware::nv_kepler {

namespace mf = nv_memfifo;

mf::NvMemFifoErrno NvKeplerUapiDevice::getparam(uint64_t param, uint64_t* value) {
  if (!device_.running()) [[unlikely]] return mf::NvMemFifoErrno::Enodev;
  mf::NvMemFifoChip chip;
  if (!mf::nvmf_describe_chip(device_.chip().chipset, &chip)) [[unlikely]] return mf::NvMemFifoErrno::Enodev;
  time_lost_ = false;
  uint64_t out = 0;
  const mf::NvMemFifoErrno error = mf::nvmf_uapi_getparam(chip, *this, param, &out);
  if (error != mf::NvMemFifoErrno::Ok) [[unlikely]] return error;
  if (time_lost_) [[unlikely]] return mf::NvMemFifoErrno::Enodev;
  *value = out;
  return mf::NvMemFifoErrno::Ok;
}

uint64_t NvKeplerUapiDevice::gpu_time_ns() {
  const Optional<uint64_t> now = device_.gpu_time_ns();
  time_lost_ = !now.has_value();
  return now.has_value() ? now.value() : 0;
}

Optional<uint64_t> NvKeplerUapiDevice::graph_units() {
  const NvKeplerGrTopology& t = device_.topology();
  if (t.gpcs == 0) [[unlikely]] return Optional<uint64_t>();
  return Optional<uint64_t>(uint64_t{t.gpcs} | uint64_t{t.tpc_total} << 8 | uint64_t{t.rops} << 32);
}

}  // namespace hardware::nv_kepler
