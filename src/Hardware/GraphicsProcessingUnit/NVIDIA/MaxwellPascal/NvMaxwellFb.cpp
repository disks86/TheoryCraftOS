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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellFb.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellMemFifo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellPoll.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellRegisters.hpp"

namespace hardware::nv_maxwell {
namespace {

using nv_memfifo::NvMemFifoAperture;
using nv_memfifo::NvMemFifoVramStatus;

constexpr uint64_t kBit40 = uint64_t{1} << 40;

bool is_gm107(const NvMaxwellChip& chip) { return chip.id == NvMaxwellChipId::Gm107 || chip.id == NvMaxwellChipId::Gm108; }

// A debug buffer the chip can reach: never peer memory, never VRAM on Tegra (no VRAM).
bool debug_buffer_usable(const NvMaxwellChip& chip, const nv_memfifo::NvMemFifoDebugBuffer& buffer) {
  if (buffer.aperture == NvMemFifoAperture::Peer) return false;
  return !(chip.tegra && buffer.aperture == NvMemFifoAperture::Vram);
}

}  // namespace

NvMaxwellStatus nvmaxwell_fb_detect(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, NvMaxwellFbInfo* out) {
  if (!out) [[unlikely]] return NvMaxwellStatus::BadArgument;
  *out = NvMaxwellFbInfo{};
  if (chip.tegra) return NvMaxwellStatus::Ok;   // GM20B, GP10B: no VRAM (4)

  nv_memfifo::NvMemFifoChip mf;
  const NvMaxwellStatus described = nvmaxwell_memfifo_chip(chip, &mf);
  if (described != NvMaxwellStatus::Ok) [[unlikely]] return described;

  if (chip.id == NvMaxwellChipId::Gp106) {
    const NvMaxwellStatus scrub = nvmaxwell_poll(bar0, time, kFbNisoScrubStatus, 1u << 0, 1u << 0, kNvMaxwellPollTimeoutUs, kFbScrubIntervalUs);
    if (scrub != NvMaxwellStatus::Ok) [[unlikely]] return scrub;
    out->scrub_waited = true;
  }

  NvMaxwellReadWatch watch(bar0);
  const NvMemFifoVramStatus status = nv_memfifo::nvmf_detect_vram(mf, watch, nv_memfifo::NvMemFifoVramInputs{}, &out->vram);
  // A PRI error read as a size would be taken for data: report it before anything MemoryAndFifo concluded from it.
  if (watch.bad_read() != NvMaxwellStatus::Ok) [[unlikely]] return watch.bad_read();
  switch (status) {
    case NvMemFifoVramStatus::Ok: break;
    case NvMemFifoVramStatus::Dead: return NvMaxwellStatus::DeviceLost;
    case NvMemFifoVramStatus::BadValue: return NvMaxwellStatus::BadArgument;
    case NvMemFifoVramStatus::UnknownChip:
    case NvMemFifoVramStatus::NoVram:
    case NvMemFifoVramStatus::NeedHostBridge: return NvMaxwellStatus::Unsupported;
  }
  if (out->vram.heap_count == 0) [[unlikely]] return NvMaxwellStatus::BadArgument;
  out->has_vram = true;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_fb_mixed_density(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, const NvMaxwellFbInfo& fb) {
  if (chip.tegra || !fb.has_vram || !fb.vram.mixed) return NvMaxwellStatus::Ok;
  return nvmaxwell_update(bar0, reg::kFbActiveLtcs, reg::kFbMixedMemDensity, reg::kFbMixedMemDensity);
}

NvMaxwellStatus nvmaxwell_gp100_ram_scripts(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, const nv_vbios::NvVbiosRom& rom,
                                            uint32_t rammap_table, nv_vbios::INvVbiosScriptCall& scripts) {
  if (chip.id != NvMaxwellChipId::Gp100) [[unlikely]] return NvMaxwellStatus::Unsupported;
  using T = nv_vbios::NvVbiosTableStatus;
  nv_vbios::NvVbiosRammapHeader header;
  const T parsed = nv_vbios::parse_rammap(rom, rammap_table, &header);
  if (parsed == T::Absent) [[unlikely]] return NvMaxwellStatus::NoFirmware;
  if (parsed != T::Ok || !header.has_scripts) [[unlikely]] return NvMaxwellStatus::BadFirmware;
  if (header.script_count > kRamScriptsMax || header.script_list == 0) [[unlikely]] return NvMaxwellStatus::BadFirmware;

  uint32_t address[kRamScriptsMax] = {};
  for (uint32_t i = 0; i < header.script_count; ++i) {
    if (!rom.rd32(uint64_t{header.script_list} + 4u * i, &address[i]) || address[i] == 0) [[unlikely]] return NvMaxwellStatus::BadFirmware;
  }

  const uint32_t delay = bar0.read32(kFbpaBroadcastFbioDelay);
  const NvMaxwellStatus read = nvmaxwell_check_read(delay);
  if (read != NvMaxwellStatus::Ok) [[unlikely]] return read;
  const uint32_t old = delay & kFbioDelayWriteSetMask;
  for (uint32_t i = 0; i < header.script_count; ++i) {
    if (i == (old >> 4)) continue;   // the active set is left alone
    bar0.update32(kFbpaBroadcastFbioDelay, kFbioDelayWriteSetMask, i << 4);
    if (!scripts.run_script_at(address[i])) [[unlikely]] {
      bar0.update32(kFbpaBroadcastFbioDelay, kFbioDelayWriteSetMask, old);
      return NvMaxwellStatus::FirmwareError;
    }
  }
  bar0.update32(kFbpaBroadcastFbioDelay, kFbioDelayWriteSetMask, old);
  bar0.update32(kFbpaBroadcast0584, (1u << 28) | (1u << 24), 0);
  bar0.write32(kFbGp100RamInit, 0xffffffffu);
  bar0.set_bits32(kFbpaBroadcast0160, 1u << 4);
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_fb_mmu_init(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, const NvMaxwellMmuSetup& setup) {
  const bool gm107 = is_gm107(chip);
  // Everything is checked before the first write.
  if ((setup.flush_page & 0xff) != 0 || setup.flush_page >= kBit40) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (gm107 && setup.big_page == NvMaxwellBigPage::PerSpace) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (chip.is_pascal() && setup.big_page != NvMaxwellBigPage::PerSpace) [[unlikely]] return NvMaxwellStatus::BadArgument;
  Optional<uint32_t> write_word, read_word;
  if (!gm107) {
    if (setup.debug_bytes < 0x1000 || (setup.debug_bytes & 0xfff) != 0) [[unlikely]] return NvMaxwellStatus::BadArgument;
    if (!debug_buffer_usable(chip, setup.debug_write) || !debug_buffer_usable(chip, setup.debug_read)) [[unlikely]]
      return NvMaxwellStatus::BadArgument;
    write_word = nv_memfifo::nvmf_debug_buffer_word(setup.debug_write);
    read_word = nv_memfifo::nvmf_debug_buffer_word(setup.debug_read);
    if (!write_word.has_value() || !read_word.has_value()) [[unlikely]] return NvMaxwellStatus::BadArgument;
  }
  uint32_t big_mask = kMmuCtrlBigPage64k, big_value = 0;
  if (gm107) {
    big_value = setup.big_page == NvMaxwellBigPage::Global64K ? kMmuCtrlBigPage64k : 0u;
  } else if (setup.big_page == NvMaxwellBigPage::PerSpace) {
    big_mask = kMmuCtrlPerSpace;   // bit 0 unchanged (9.1)
    big_value = kMmuCtrlPerSpace;
  } else {
    big_mask = kMmuCtrlGm200BigPageMask;
    big_value = setup.big_page == NvMaxwellBigPage::Global64K ? 0x1001u : 0u;
  }

  // Step 4: the flush page.
  bar0.write32(kFbFlushPage, static_cast<uint32_t>(setup.flush_page >> 8));
  // Step 5: GM200+ debug buffers.
  if (!gm107) {
    bar0.write32(kFbMmuDebugWrite, write_word.value());
    bar0.write32(kFbMmuDebugRead, read_word.value());
    const uint64_t units = setup.debug_bytes >> 16;
    const uint32_t field = units < 2 ? static_cast<uint32_t>(units) : 2u;
    const NvMaxwellStatus debug = nvmaxwell_update(bar0, kFbMmuDebugCtrl, kFbMmuDebugSizeMask, field << 17);
    if (debug != NvMaxwellStatus::Ok) [[unlikely]] return debug;
  }
  // Step 6: Pascal, address remapper off.
  if (chip.is_pascal()) {
    const NvMaxwellStatus remap = nvmaxwell_update(bar0, kFbRemapper, kFbRemapperEnable, 0);
    if (remap != NvMaxwellStatus::Ok) [[unlikely]] return remap;
  }
  // Step 7: big page mode.
  const NvMaxwellStatus big = nvmaxwell_update(bar0, reg::kFbMmuCtrl, big_mask, big_value);
  if (big != NvMaxwellStatus::Ok) [[unlikely]] return big;
  // Step 8: GP100, the NVLink high-speed hub MMU takes the same four values.
  if (chip.id == NvMaxwellChipId::Gp100) {
    constexpr uint32_t kFrom[4] = {reg::kFbMmuCtrl, kFbMmuDebugCtrl, kFbMmuDebugWrite, kFbMmuDebugRead};
    constexpr uint32_t kTo[4] = {kFbHsmmuCtrl, kFbHsmmuDebugCtrl, kFbHsmmuDebugWrite, kFbHsmmuDebugRead};
    for (uint32_t i = 0; i < 4; ++i) {
      const uint32_t value = bar0.read32(kFrom[i]);
      const NvMaxwellStatus read = nvmaxwell_check_read(value);
      if (read != NvMaxwellStatus::Ok) [[unlikely]] return read;
      bar0.write32(kTo[i], value);
    }
  }
  return NvMaxwellStatus::Ok;
}

Optional<uint32_t> nvmaxwell_gm107_debug_word(const NvMaxwellChip& chip, const nv_memfifo::NvMemFifoDebugBuffer& buffer) {
  if (!is_gm107(chip) || buffer.aperture != NvMemFifoAperture::Vram) [[unlikely]] return {};
  if ((buffer.address & 0xfff) != 0 || buffer.address >= kBit40) [[unlikely]] return {};
  return static_cast<uint32_t>(buffer.address >> 8);
}

}  // namespace hardware::nv_maxwell
