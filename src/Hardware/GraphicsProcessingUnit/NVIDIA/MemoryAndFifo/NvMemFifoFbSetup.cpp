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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoFbSetup.hpp"

namespace hardware::nv_memfifo {

namespace {

using A = NvMemFifoAperture;
using G = NvMemFifoGeneration;
using W = NvMemFifoWait;

constexpr uint32_t kNv50FlushPage = 0x100c08;
constexpr uint32_t kGf100FlushPage = 0x100c10;
constexpr uint32_t kGh100FlushPageLo = 0x100a34;
constexpr uint32_t kGh100FlushPageHi = 0x100a38;
constexpr uint32_t kGb100HshubFlushLo = 0x870e50;
constexpr uint32_t kGb100HshubFlushHi = 0x870e54;
constexpr uint32_t kGb100HshubEgFlushLo = 0x8706c0;
constexpr uint32_t kGb100HshubEgFlushHi = 0x8706c4;
constexpr uint32_t kFbhubFlushLo = 0x8a1d58;
constexpr uint32_t kFbhubFlushHi = 0x8a1d5c;

constexpr uint32_t kMmuCtrl = 0x100c80;
constexpr uint32_t kRemapper = 0x100c14;
constexpr uint32_t kRemapperEnable = 1u << 18;
constexpr uint32_t kDebugCtrl = 0x100cc4;
constexpr uint32_t kDebugWrite = 0x100cc8;
constexpr uint32_t kDebugRead = 0x100ccc;
constexpr uint32_t kHsmmuCtrl = 0x1fac80;
constexpr uint32_t kHsmmuDebugCtrl = 0x1facc4;
constexpr uint32_t kHsmmuDebugWrite = 0x1facc8;
constexpr uint32_t kHsmmuDebugRead = 0x1faccc;
constexpr uint32_t kDebugPageSizeMask = 3u << 17;

constexpr uint32_t kVprGp102 = 0x100cd0;
constexpr uint32_t kVprTu102 = 0x1fa80c;
constexpr uint32_t kVprScrubRequired = 1u << 4;

constexpr uint64_t kBit40 = uint64_t{1} << 40;
constexpr uint64_t kBit60 = uint64_t{1} << 60;

}  // namespace

NvMemFifoWait nvmf_set_flush_page(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, uint64_t address) {
  if (!chip.known() || !chip.at_least(G::Nv50)) [[unlikely]] return W::Unsupported;
  if ((address & 0xff) != 0) [[unlikely]] return W::BadArgument;
  switch (chip.generation) {
    case G::Nv50:
    case G::G84:
      if (address >= kBit40) [[unlikely]] return W::BadArgument;
      bar0.write32(kNv50FlushPage, static_cast<uint32_t>(address >> 8));
      return W::Ok;
    case G::Hopper: {
      if (address >= kBit60) [[unlikely]] return W::BadArgument;
      const uint64_t value = address >> 8;
      bar0.write32(kGh100FlushPageLo, static_cast<uint32_t>(value));
      bar0.write32(kGh100FlushPageHi, static_cast<uint32_t>(value >> 32) & 0xfffff);
      return W::Ok;
    }
    case G::Blackwell:
      if (chip.chipset < 0x1b0) {
        // GB10x: both HSHUB0 pairs take the full address.
        bar0.write32(kGb100HshubFlushLo, static_cast<uint32_t>(address));
        bar0.write32(kGb100HshubFlushHi, static_cast<uint32_t>(address >> 32));
        bar0.write32(kGb100HshubEgFlushLo, static_cast<uint32_t>(address));
        bar0.write32(kGb100HshubEgFlushHi, static_cast<uint32_t>(address >> 32));
      } else {
        bar0.write32(kFbhubFlushLo, static_cast<uint32_t>(address));
        bar0.write32(kFbhubFlushHi, static_cast<uint32_t>(address >> 32));
      }
      return W::Ok;
    default:
      // GF100-AD10x: ADR_39_08.
      if (address >= kBit40) [[unlikely]] return W::BadArgument;
      bar0.write32(kGf100FlushPage, static_cast<uint32_t>(address >> 8));
      return W::Ok;
  }
}

Optional<uint32_t> nvmf_debug_buffer_word(const NvMemFifoDebugBuffer& buffer) {
  if ((buffer.address & 0xfff) != 0 || buffer.address >= (uint64_t{1} << 44)) [[unlikely]] return {};
  uint32_t aperture = 0;
  switch (buffer.aperture) {
    case A::Vram: aperture = 0; break;
    case A::Peer: aperture = 1; break;
    case A::SystemCoherent: aperture = 2; break;
    case A::SystemNonCoherent: aperture = 3; break;
  }
  return (static_cast<uint32_t>(buffer.address >> 12) << 4) | (uint32_t{buffer.volatile_} << 2) | aperture;
}

NvMemFifoWait nvmf_mmu_setup(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, const NvMemFifoMmuSetup& setup) {
  if (!chip.known() || !chip.at_least(G::Fermi) || chip.gsp_only) [[unlikely]] return W::Unsupported;
  const bool gm200 = chip.big_page_per_instance;
  const bool gp100 = chip.at_least(G::Pascal);

  // Check everything before the first write.
  uint32_t big_mask = 1, big_value = 0;
  if (gm200) {
    big_mask = 0x1801;
    big_value = setup.big_page == NvMemFifoBigPage::Size64K ? 0x1001u : setup.big_page == NvMemFifoBigPage::PerInstance ? 0x1800u : 0u;
  } else {
    if (setup.big_page == NvMemFifoBigPage::PerInstance) [[unlikely]] return W::BadArgument;
    big_value = setup.big_page == NvMemFifoBigPage::Size64K ? 1u : 0u;
  }
  Optional<uint32_t> write_word, read_word;
  if (gm200) {
    write_word = nvmf_debug_buffer_word(setup.debug_write);
    read_word = nvmf_debug_buffer_word(setup.debug_read);
    if (!write_word.has_value() || !read_word.has_value() || setup.debug_bytes < 0x1000) [[unlikely]] return W::BadArgument;
  }

  bar0.update32(kMmuCtrl, big_mask, big_value);
  if (gm200) {
    bar0.write32(kDebugWrite, write_word.value());
    bar0.write32(kDebugRead, read_word.value());
    const uint64_t units = setup.debug_bytes >> 16;
    const uint32_t size_field = units < 2 ? static_cast<uint32_t>(units) : 2u;
    bar0.update32(kDebugCtrl, kDebugPageSizeMask, size_field << 17);
  }
  if (gp100) {
    bar0.clear_bits32(kRemapper, kRemapperEnable);
    // The high-speed hub's MMU takes the four values unchanged.
    bar0.write32(kHsmmuCtrl, bar0.read32(kMmuCtrl));
    bar0.write32(kHsmmuDebugCtrl, bar0.read32(kDebugCtrl));
    bar0.write32(kHsmmuDebugWrite, bar0.read32(kDebugWrite));
    bar0.write32(kHsmmuDebugRead, bar0.read32(kDebugRead));
  }
  return W::Ok;
}

NvMemFifoVpr nvmf_vpr_check(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0) {
  if (!chip.known() || chip.tegra) return NvMemFifoVpr::NotPresent;
  if (chip.gsp_only) return NvMemFifoVpr::GspOwned;
  if (chip.at_least(G::Turing)) {
    return (bar0.read32(kVprTu102) & kVprScrubRequired) ? NvMemFifoVpr::ScrubRequired : NvMemFifoVpr::Clear;
  }
  if ((chip.generation == G::Pascal && chip.chipset >= 0x132) || chip.generation == G::Volta) {
    bar0.write32(kVprGp102, 2);
    return (bar0.read32(kVprGp102) & kVprScrubRequired) ? NvMemFifoVpr::ScrubRequired : NvMemFifoVpr::Clear;
  }
  return NvMemFifoVpr::NotPresent;
}

}  // namespace hardware::nv_memfifo
