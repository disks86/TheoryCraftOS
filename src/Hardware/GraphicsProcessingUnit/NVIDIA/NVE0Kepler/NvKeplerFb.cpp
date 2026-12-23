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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerFb.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoFbSetup.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerFifo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerPower.hpp"

namespace hardware::nv_kepler {

namespace {

namespace mf = nv_memfifo;

NvKeplerStatus from_wait(mf::NvMemFifoWait wait) {
  switch (wait) {
    case mf::NvMemFifoWait::Ok: return NvKeplerStatus::Ok;
    case mf::NvMemFifoWait::Timeout: return NvKeplerStatus::Timeout;
    case mf::NvMemFifoWait::BadArgument: return NvKeplerStatus::BadArgument;
    case mf::NvMemFifoWait::Unsupported: return NvKeplerStatus::Unsupported;
    case mf::NvMemFifoWait::NoDevice: return NvKeplerStatus::DeviceLost;
  }
  return NvKeplerStatus::BadState;
}

}  // namespace

NvKeplerStatus nvk_vram_detect(driver::IRegisterSpace& bar0, const NvKeplerChip& chip, mf::NvMemFifoVram* out) {
  if (out == nullptr) [[unlikely]] return NvKeplerStatus::BadArgument;
  mf::NvMemFifoChip memfifo;
  const NvKeplerStatus described = nvk_memfifo_chip(chip, &memfifo);
  if (described != NvKeplerStatus::Ok) [[unlikely]] return described;
  mf::NvMemFifoVram vram;
  switch (mf::nvmf_detect_vram(memfifo, bar0, mf::NvMemFifoVramInputs{}, &vram)) {
    case mf::NvMemFifoVramStatus::Ok: break;
    case mf::NvMemFifoVramStatus::Dead: [[unlikely]] return NvKeplerStatus::DeviceLost;
    default: [[unlikely]] return NvKeplerStatus::BadState;
  }
  *out = vram;
  return NvKeplerStatus::Ok;
}

NvKeplerStatus nvk_fb_init(driver::IRegisterSpace& bar0, const NvKeplerChip& chip, const NvKeplerFbConfig& config) {
  mf::NvMemFifoChip memfifo;
  const NvKeplerStatus described = nvk_memfifo_chip(chip, &memfifo);
  if (described != NvKeplerStatus::Ok) [[unlikely]] return described;
  if ((config.flush_page & 0xff) != 0 || (config.flush_page >> 40) != 0) [[unlikely]] return NvKeplerStatus::BadArgument;
  const NvKeplerStatus flush = from_wait(mf::nvmf_set_flush_page(memfifo, bar0, config.flush_page));
  if (flush != NvKeplerStatus::Ok) [[unlikely]] return flush;
  if (config.clock_gating) nvk_fb_blcg(bar0, chip);
  mf::NvMemFifoMmuSetup setup;
  setup.big_page = config.big_page_64k ? mf::NvMemFifoBigPage::Size64K : mf::NvMemFifoBigPage::Size128K;
  return from_wait(mf::nvmf_mmu_setup(memfifo, bar0, setup));
}

NvKeplerStatus nvk_bar_bind(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvKeplerChip& chip, const mf::NvMemFifoGf100Bar& bar) {
  mf::NvMemFifoChip memfifo;
  const NvKeplerStatus described = nvk_memfifo_chip(chip, &memfifo);
  if (described != NvKeplerStatus::Ok) [[unlikely]] return described;
  if (bar.bar != 1 && bar.bar != 2) [[unlikely]] return NvKeplerStatus::BadArgument;
  return from_wait(mf::nvmf_gf100_bar_bind(memfifo, bar0, time, bar));
}

NvKeplerStatus nvk_bar_unbind(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvKeplerChip& chip, uint32_t bar) {
  mf::NvMemFifoChip memfifo;
  const NvKeplerStatus described = nvk_memfifo_chip(chip, &memfifo);
  if (described != NvKeplerStatus::Ok) [[unlikely]] return described;
  if (bar != 1 && bar != 2) [[unlikely]] return NvKeplerStatus::BadArgument;
  return from_wait(mf::nvmf_gf100_bar_unbind(memfifo, bar0, time, bar));
}

}  // namespace hardware::nv_kepler
