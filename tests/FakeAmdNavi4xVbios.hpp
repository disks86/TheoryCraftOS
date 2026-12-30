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

// Host tests only: a Navi 4x video BIOS and the parts of the card the mode-1 reset touches (docs/Hardware/AMD/Navi4x.md 7.1, 15.4, 18
// step 2; AtomBios.md 3.1, 7.5, 7.6; FirmwarePspSmu.md 6.2, 15.9).
//
// - make_navi4x_vbios(): an atomfirmware image (ROM header format revision 2) built with the AtomBios test builder: firmware_info 3.1
//   with boot clocks and the BIOS_SCRATCH base kNavi4xScratchBase, and ASIC_Init 2.1 whose code sets ATOM_S7_ASIC_INIT_COMPLETE in
//   BIOS_SCRATCH_7 (the post AtomBios.md 7.6 asks for).
// - arm_navi4x_mode1(): the PSP bootloader ready (C2PMSG_35 bit 31) and, when the PMFW gets debug message 2 (the mailbox resolved the
//   way FirmwarePspSmu describes it for MP1 14.0.3), the security OS stopped (C2PMSG_81 = 0) as a real mode-1 reset does.
#pragma once
#include <stdint.h>
#include <vector>
#include "FakeAmdAtomImage.hpp"
#include "FakeAmdNavi4xGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xVbios.hpp"

namespace drivertest {

inline constexpr uint32_t kNavi4xScratchBase = 0x5C9;   // BIOS_SCRATCH_0 (dword), a place no Navi 4x register of the fake uses

inline std::vector<uint8_t> navi4x_le_words(std::initializer_list<uint32_t> values) {
  std::vector<uint8_t> out;
  for (uint32_t v : values) out.insert(out.end(), {uint8_t(v), uint8_t(v >> 8), uint8_t(v >> 16), uint8_t(v >> 24)});
  return out;
}

// firmware_info 3.1: +4 revision, +8 boot engine clock, +0xC boot memory clock, +0x10 capability, +0x14 parser entry, +0x18 scratch base.
inline std::vector<uint8_t> navi4x_firmware_info(uint32_t scratch_base) {
  std::vector<uint8_t> body = navi4x_le_words({0x00010203, 250000, 125000, 0, 0, scratch_base});
  body.resize(72 - 4, 0);
  return body;
}

// The image. `atomfirmware` false keeps the legacy ROM header revision 1; `with_firmware_info` / `with_asic_init` leave tables out.
inline std::vector<uint8_t> make_navi4x_vbios(bool atomfirmware = true, bool with_firmware_info = true, bool with_asic_init = true) {
  using namespace amdatomtest;
  namespace atom = hardware::amd_atom;
  ImageBuilder b;
  if (atomfirmware) b.bytes()[ImageBuilder::kRomHeader + 2] = 2;
  if (with_firmware_info) b.data(atom::data::kFirmwareInfo, navi4x_firmware_info(kNavi4xScratchBase), 3, 1);
  // OR BIOS_SCRATCH_7 (0x5D0), 0x200: ASIC_INIT_COMPLETE.
  const uint32_t s7 = kNavi4xScratchBase + 7;
  if (with_asic_init) {
    b.command(atom::command::kASIC_Init, {kOr + kDReg, attr(kSImm, 1, 0), uint8_t(s7), uint8_t(s7 >> 8), 0x00, 0x02, kEot}, 0, 72, 2, 1);
  }
  return b.build();
}

// The debug mailbox of MP1 14.0.3 as the unit resolves it, for a model that watches the message register.
inline bool navi4x_debug_mailbox(navi4x::AmdNavi4xMmio& mmio, hardware::amd_fw::ResolvedMailbox* out) {
  hardware::amd_fw::SmuTraits traits;
  if (!hardware::amd_fw::smu_traits(hardware::amd_fw::Chip::Other, hardware::amd_fw::IpVersion{14, 0, 3}, false, &traits)) return false;
  navi4x::AmdNavi4xRegisterFwDevice device(mmio, navi4x::fw_segments(mmio.bases()), 0);
  return hardware::amd_fw::resolve_mailbox(device, traits.debug, out);
}

// The PSP bootloader reads ready; debug message 2 stops the security OS. False when the mailbox cannot be resolved.
inline bool arm_navi4x_mode1(FakeNavi4xGpu& gpu) {
  gpu.regs.poke(gpu.at(navi4x::reg::kMpaspSmnC2pmsg35), 0x80000000u);
  hardware::amd_fw::ResolvedMailbox debug;
  if (!navi4x_debug_mailbox(gpu.mmio, &debug)) return false;
  const uint64_t c2p81 = gpu.at(navi4x::reg::kMpaspSmnC2pmsg81);
  gpu.regs.define(debug.message).on_write([&gpu, c2p81](uint64_t value) {
    if (value == hardware::amd_fw::kDebugMessageMode1Reset) gpu.regs.poke(c2p81, 0);
  });
  return true;
}

// The board tables read_vbios_board_facts() takes (AtomBios.md 9.2, 9.3, 15.1): firmware_info 3.1 with `capability`, smu_info 4.0 with
// boot clocks (SOCCLK 1200 MHz, FCLK 1800, VCLK0 1100, DCLK0 1000, DCEFCLK 900, in 10 kHz units), and umc_info 4.0 (GDDR6, 16 channels of
// 16 bits) whose umc_config / umc_config1 give the ECC bits.
inline constexpr uint32_t kNavi4xFwCapSramEcc = 1u << 9, kNavi4xFwCapDynamicBootCfg = 1u << 17;
inline std::vector<uint8_t> make_navi4x_board_vbios(uint32_t capability, bool ecc_capable, bool ecc_default_on, bool with_smu_info = true,
                                                     bool with_umc_info = true) {
  using namespace amdatomtest;
  namespace atom = hardware::amd_atom;
  ImageBuilder b;
  b.bytes()[ImageBuilder::kRomHeader + 2] = 2;
  b.data(atom::data::kFirmwareInfo, [&] {
    std::vector<uint8_t> body = navi4x_le_words({0x00010203, 250000, 125000, capability, 0, kNavi4xScratchBase});
    body.resize(72 - 4, 0);
    return body;
  }(), 3, 1);
  auto put32 = [](std::vector<uint8_t>& body, uint32_t offset, uint32_t value) {
    for (uint32_t i = 0; i < 4; ++i) body[offset - 4 + i] = uint8_t(value >> (8 * i));
  };
  if (with_smu_info) {
    std::vector<uint8_t> smu(288 - 4, 0);
    put32(smu, 0x28, 120000);   // bootup_socclk_10khz
    put32(smu, 0x38, 90000);    // bootup_dcefclk_10khz
    put32(smu, 0x48, 180000);   // bootup_fclk_10khz
    put32(smu, 0xC4, 100000);   // bootup_dclk0_10khz
    put32(smu, 0xC8, 110000);   // bootup_vclk0_10khz
    b.data(atom::data::ksmu_info, smu, 4, 0);
  }
  if (with_umc_info) {
    std::vector<uint8_t> umc(84 - 4, 0);
    umc[0x1A - 4] = 0x70;                                   // GDDR6
    umc[0x1B - 4] = ecc_default_on ? 0x2 : 0;               // UMC_CONFIG__DEFAULT_MEM_ECC_ENABLE
    put32(umc, 0x34, ecc_capable ? 0x10000u : 0u);          // UMC_CONFIG1__ENABLE_ECC_CAPABLE
    umc[0x40 - 4] = 16;
    umc[0x41 - 4] = 4;
    b.data(atom::data::kumc_info, umc, 4, 0);
  }
  return b.build();
}

}  // namespace drivertest
