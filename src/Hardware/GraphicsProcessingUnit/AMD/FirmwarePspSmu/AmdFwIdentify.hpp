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

// Which firmware protocol a chip speaks and what its firmware files are called (docs/Hardware/AMD/FirmwarePspSmu.md sections 1.2, 1.3, 5.1,
// 5.2, 7.1, 8.1 and 16). Pure functions over the IP versions (from IP discovery, or fixed by the chip type on Vega and Raven), the chip and its
// PCI device and revision: no register is touched here.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSwsmuMaps.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/StringView.hpp"

namespace hardware::amd_fw {

struct IpVersion {
  uint8_t major = 0, minor = 0, revision = 0;
  constexpr bool is(uint8_t a, uint8_t b, uint8_t c) const { return major == a && minor == b && revision == c; }
  constexpr uint32_t packed() const { return (uint32_t{major} << 16) | (uint32_t{minor} << 8) | revision; }
  constexpr bool operator==(const IpVersion&) const = default;
};
constexpr IpVersion ip(uint8_t major, uint8_t minor, uint8_t revision) { return IpVersion{major, minor, revision}; }

// The chips whose firmware is chosen by name rather than by IP version (everything before IP discovery, and the few that share an IP version
// with another chip: Vega 20 and Arcturus are both MP1 11.0.2; Raven, Raven 2 and Picasso share MP0 10.0.x). Later chips are Other.
enum class Chip : uint8_t {
  Other,
  Tahiti, Pitcairn, Verde, Oland, Hainan,              // SI
  Bonaire, Hawaii,                                     // CI dGPU
  Kaveri, Kabini, Mullins,                             // CI APU
  Topaz, Tonga, Fiji, Polaris10, Polaris11, Polaris12, VegaM,   // VI dGPU
  Carrizo, Stoney,                                     // VI APU
  Vega10, Vega12, Vega20, Raven, Raven2, Picasso, Arcturus, Renoir, GreenSardine, CyanSkillfish, CyanSkillfish2,
};

struct DeviceId {
  uint16_t device = 0;
  uint8_t revision = 0;
};

// ------------------------------------------------------------------------------------------------------------------------------------------ PSP

// The PSP driver variant per MP0 version (1.2).
enum class PspVariant : uint8_t { V3_1, V10, V11, V11_0_8, V12, V13, V13_0_4, V14, V15_0_0, V15_0_3, V15_0_8 };

// Bootloader stages, in the order 7.2 step 3 runs them.
enum class BootStage : uint8_t { Kdb, Spl, SysDrv, SocDrv, IntfDrv, DbgDrv, RasDrv, IpKeyMgr, SpdmDrv, Sos, Count };
inline constexpr uint32_t kBootStageCount = static_cast<uint32_t>(BootStage::Count);
constexpr uint16_t stage_bit(BootStage stage) { return static_cast<uint16_t>(1u << static_cast<uint32_t>(stage)); }

struct PspTraits {
  PspVariant variant = PspVariant::V3_1;
  bool rlc_autoload = false;        // RLC autoload through the PSP (1.2)
  bool boot_time_tmr = false;       // the boot firmware set up the TMR (1.2)
  bool centralised_pmfw = false;    // load the SMU image before SETUP_TMR (7.2 step 8; bare metal only)
  uint16_t stages = 0;              // stage_bit() of every bootloader stage the variant runs (6.2)
  // The bootloader-ready wait of 6.2 step 3: (C2PMSG_35 & mask) == 0x80000000, `retries` basic waits of 100 000 x 1 us.
  uint32_t ready_mask = 0x80000000u;
  uint16_t ready_retries = 1;
  bool wait_c2pmsg33_first = false; // 13.0.6 class: C2PMSG_33 bit 31 first (mask 0xFFFFFFFF, 3000 retries)
  bool sos_version_register = false;// C2PMSG_58 holds the sOS version (v13 and later)
  bool mode1_through_psp = false;   // mode-1 reset by C2PMSG_64 = MODE1_RST (v3.1, v11, v12)
  bool spl_sends_kdb = false;       // v13 / v13.0.4 mainline behaviour: the SPL command carries the KDB image (7.2 step 3)
  bool fixed_stage_commands = false;// v12: SYS = 0x10000, sOS = 0x20000 fixed
};
// False: an MP0 version the document does not list.
[[nodiscard]] bool psp_traits(IpVersion mp0, PspTraits* out);

// The C2PMSG words and the PSP interrupt registers the driver uses (5.1).
enum class PspReg : uint8_t {
  C2p33, C2p35, C2p36, C2p58, C2p63, C2p64, C2p67, C2p69, C2p70, C2p71, C2p73, C2p81, C2p92, C2p101, C2p102, C2p103, C2p115, C2p116, C2p127,
  IhSwInt, IhSwIntCtrl, Count,
};
inline constexpr uint32_t kPspRegCount = static_cast<uint32_t>(PspReg::Count);

struct PspRegisterMap {
  RegisterName names[kPspRegCount] = {};
  bool present[kPspRegCount] = {};
  bool has(PspReg reg) const { return present[static_cast<uint32_t>(reg)]; }
  RegisterName name(PspReg reg) const { return names[static_cast<uint32_t>(reg)]; }
};
// Where each register is for this MP0 version, bare metal or SR-IOV VF. False for an unknown version.
[[nodiscard]] bool psp_registers(IpVersion mp0, bool sriov, PspRegisterMap* out);

// ------------------------------------------------------------------------------------------------------------------------------------------ SMU

enum class SmuFamily : uint8_t {
  Si,           // SI SMC (SouthernSeaIslands document)
  Smu7Ci,       // CI dGPU, SMC 7.0
  Smu7Fusion,   // Kaveri, Kabini, Mullins (15.3.3)
  Smu71,        // VI dGPU (Topaz .. VegaM), SMC 7.1
  Smu8,         // Carrizo, Stoney
  Powerplay9,   // Vega 10 / Vega 12 (smu9_smumgr)
  Powerplay10,  // Raven family (smu10_smumgr)
  Powerplay11,  // Vega 20 (vega20_smumgr)
  Swsmu,        // MP1 11 and later (back end below)
};

// A mailbox: either absolute MMIO dwords (SMU 7/8, `absolute`) or offsets in an MP1 segment.
struct MailboxLayout {
  uint32_t message = 0, response = 0;
  uint32_t arguments[4] = {};
  uint8_t argument_count = 1;
  uint8_t segment = 0;
  bool absolute = false;
};

struct SmuTraits {
  SmuFamily family = SmuFamily::Swsmu;
  swsmu::Backend backend = swsmu::Backend::Count;   // Count unless Swsmu
  bool apu = false;
  uint32_t firmware_flags = 0;     // SMN offset of MP1 FIRMWARE_FLAGS (read at mp1_smn()), 0 = not read
  uint32_t pub_ctrl = 0;           // SMN offset of MP1_PUB_CTRL, 0 = none documented
  MailboxLayout mailbox;
  bool has_debug_mailbox = false;
  MailboxLayout debug;             // message = C2PMSG_75, response = C2PMSG_54, arguments[0] = C2PMSG_53
  bool has_one_vf_mailbox = false; // powerplay Vega 10/12 under one-VF SR-IOV: C2PMSG_101/102/103
  MailboxLayout one_vf;
};
// `chip` separates the chips that share an MP1 version (Vega 20 / Arcturus) and the pre-discovery chips (whose `mp1` is ignored). False: not
// listed in the document. `apu` matters only where the document says so (MP1 13.0.6 class, 15.0.x firmware flags).
[[nodiscard]] bool smu_traits(Chip chip, IpVersion mp1, bool apu, SmuTraits* out);

// ------------------------------------------------------------------------------------------------------------------------------------------ Names

// 7.1: who loads the CP/RLC/SDMA microcode.
enum class LoadType : uint8_t { Direct, Smu, Psp, RlcBackdoor };
inline constexpr int32_t kLoadTypeDefault = -1;   // the module parameter left at its default
LoadType load_type(Chip chip, int32_t parameter = kLoadTypeDefault);

// 1.3: the PSP 15.0.0/15.0.9 signing variant from MPASP_SMN_C2PMSG_63.
enum class SigningSuffix : uint8_t { None, Alternative /* _l */, PreProduction /* _p */, Unknown /* both bits: every request fails */ };
struct SigningResult {
  SigningSuffix suffix = SigningSuffix::None;
  bool unreadable = false;   // the register read 0xFFFFFFFF: default names, a warning
};
SigningResult signing_suffix(uint32_t c2pmsg63);

using FirmwareName = FixedString<64>;

enum class PspFile : uint8_t { Sos, Asd, Ta, Toc, Rl, Cap };

// "amdgpu/<prefix><suffix>.bin" for a PSP file (8.1): the legacy prefix or psp_<maj>_<min>_<rev>, the kicker images for 0x744B rev 0 and
// 0x7551 rev 0xC8 (sOS and TA only), `_toc_1` on 15.0.8 revision 0, and the signing suffix. False: no name (unknown version, the Unknown signing
// type, or the name does not fit).
[[nodiscard]] bool psp_file_name(IpVersion mp0, Chip chip, DeviceId id, PspFile file, SigningSuffix signing, FirmwareName* out);

// The SMU / SMC image (8.1, 1.3, 16): CI/VI `<chip>_smc.bin` with kicker, kicker-2 and soft-key variants (`hard_key` is SMU_FIRMWARE.SMU_SEL),
// Vega 10 ACG, `<legacy>_smc.bin` on MP1 11, `smu_<maj>_<min>_<rev>[_kicker].bin` from MP1 13 on. False: none (SI, the APUs whose SMU is
// started by the BIOS, unknown versions, the Unknown signing type).
[[nodiscard]] bool smu_file_name(Chip chip, IpVersion mp1, DeviceId id, bool hard_key, SigningSuffix signing, FirmwareName* out);

// The PSP and SMU kicker boards of 1.3 (0x744B rev 0, 0x7551 rev 0xC8).
bool psp_kicker(DeviceId id);

}  // namespace hardware::amd_fw
