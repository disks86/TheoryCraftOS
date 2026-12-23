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

#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwIdentify.hpp"

#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwMp15Registers.hpp"

namespace hardware::amd_fw {
namespace {

constexpr uint16_t kStagesV31 = stage_bit(BootStage::SysDrv) | stage_bit(BootStage::Sos);
constexpr uint16_t kStagesV11 = stage_bit(BootStage::Kdb) | stage_bit(BootStage::Spl) | stage_bit(BootStage::SysDrv) | stage_bit(BootStage::Sos);
constexpr uint16_t kStagesV13_0_4 = kStagesV11 | stage_bit(BootStage::SocDrv) | stage_bit(BootStage::IntfDrv) | stage_bit(BootStage::DbgDrv);
constexpr uint16_t kStagesV13 = kStagesV13_0_4 | stage_bit(BootStage::RasDrv) | stage_bit(BootStage::SpdmDrv);
constexpr uint16_t kStagesV14 = kStagesV13_0_4 | stage_bit(BootStage::RasDrv) | stage_bit(BootStage::IpKeyMgr);

bool any_of(IpVersion v, uint8_t major, uint8_t minor, std::initializer_list<uint8_t> revisions) {
  if (v.major != major || v.minor != minor) return false;
  for (const uint8_t r : revisions) {
    if (v.revision == r) return true;
  }
  return false;
}

bool revision_in(uint8_t revision, std::initializer_list<uint8_t> list) {
  for (const uint8_t r : list) {
    if (r == revision) return true;
  }
  return false;
}

}  // namespace

bool psp_traits(IpVersion mp0, PspTraits* out) {
  PspTraits t;
  if (mp0.is(9, 0, 0)) {
    t.variant = PspVariant::V3_1;
    t.stages = kStagesV31;
    t.mode1_through_psp = true;
  } else if (any_of(mp0, 10, 0, {0, 1})) {
    t.variant = PspVariant::V10;
  } else if (any_of(mp0, 11, 0, {2, 4})) {
    t.variant = PspVariant::V11;
    t.centralised_pmfw = mp0.revision == 4;
  } else if (any_of(mp0, 11, 0, {0, 5, 7, 9, 11, 12, 13}) || any_of(mp0, 11, 5, {0, 2})) {
    t.variant = PspVariant::V11;
    t.rlc_autoload = true;
    t.centralised_pmfw = mp0.minor == 0;
  } else if (mp0.is(11, 0, 3) || mp0.is(12, 0, 1)) {
    t.variant = PspVariant::V12;
    t.stages = kStagesV31;
    t.mode1_through_psp = true;
    t.fixed_stage_commands = true;
  } else if (mp0.is(11, 0, 8)) {
    t.variant = PspVariant::V11_0_8;
  } else if (mp0.is(13, 0, 2)) {
    t.variant = PspVariant::V13;
    t.centralised_pmfw = true;
  } else if (any_of(mp0, 13, 0, {6, 12, 14, 15})) {
    t.variant = PspVariant::V13;
    t.boot_time_tmr = true;
    t.wait_c2pmsg33_first = true;
  } else if (any_of(mp0, 13, 0, {0, 7, 10})) {
    t.variant = PspVariant::V13;
    t.rlc_autoload = true;
    t.centralised_pmfw = mp0.revision != 10;
  } else if (any_of(mp0, 13, 0, {1, 3, 5, 8, 11}) || any_of(mp0, 14, 0, {0, 1, 4})) {
    t.variant = PspVariant::V13;
    t.rlc_autoload = true;
  } else if (mp0.is(13, 0, 4)) {
    t.variant = PspVariant::V13_0_4;
    t.rlc_autoload = true;
  } else if (any_of(mp0, 14, 0, {2, 3})) {
    t.variant = PspVariant::V14;
    t.rlc_autoload = true;
    t.boot_time_tmr = true;
  } else if (mp0.is(14, 0, 5)) {
    t.variant = PspVariant::V14;
    t.rlc_autoload = true;
  } else if (any_of(mp0, 15, 0, {0, 5, 9})) {
    t.variant = PspVariant::V15_0_0;
    t.rlc_autoload = true;
  } else if (mp0.is(15, 0, 3)) {
    t.variant = PspVariant::V15_0_3;
    t.rlc_autoload = true;
    t.boot_time_tmr = true;
  } else if (mp0.is(15, 0, 8)) {
    t.variant = PspVariant::V15_0_8;
    t.rlc_autoload = true;
    t.boot_time_tmr = true;
  } else [[unlikely]] {
    return false;
  }
  switch (t.variant) {
    case PspVariant::V11:
      t.stages = kStagesV11;
      t.ready_mask = 0x8000FFFFu;
      t.ready_retries = 20;
      t.mode1_through_psp = true;
      break;
    case PspVariant::V13:
      t.stages = kStagesV13;
      t.ready_mask = 0xFFFFFFFFu;
      t.ready_retries = t.wait_c2pmsg33_first ? 3000 : 10;
      t.spl_sends_kdb = true;
      break;
    case PspVariant::V13_0_4:
      t.stages = kStagesV13_0_4;
      t.ready_retries = 10;
      t.spl_sends_kdb = true;
      break;
    case PspVariant::V14:
    case PspVariant::V15_0_3:
      t.stages = kStagesV14;
      t.ready_retries = 10;
      break;
    default:
      break;
  }
  t.sos_version_register = t.variant == PspVariant::V13 || t.variant == PspVariant::V13_0_4 || t.variant == PspVariant::V14 ||
                           t.variant == PspVariant::V15_0_0 || t.variant == PspVariant::V15_0_3 || t.variant == PspVariant::V15_0_8;
  *out = t;
  return true;
}

bool psp_registers(IpVersion mp0, bool sriov, PspRegisterMap* out) {
  PspTraits traits;
  if (!psp_traits(mp0, &traits)) [[unlikely]] return false;
  static constexpr uint8_t kNumbers[] = {33, 35, 36, 58, 63, 64, 67, 69, 70, 71, 73, 81, 92, 101, 102, 103, 115, 116, 127};
  PspRegisterMap map;
  auto put = [&map](PspReg reg, uint8_t segment, uint32_t offset) {
    map.names[static_cast<uint32_t>(reg)] = RegisterName{Ip::Mp0, segment, offset};
    map.present[static_cast<uint32_t>(reg)] = true;
  };
  auto reg_of = [](uint8_t number) {
    for (uint32_t i = 0; i < sizeof(kNumbers); ++i) {
      if (kNumbers[i] == number) return static_cast<PspReg>(i);
    }
    return PspReg::Count;
  };
  // MP 15.x: the words come from the generated register tables of the Mp15Registers companion (G5), looked up by message number.
  auto put_from = [&](const auto& array, uint8_t n) {
    Mp15C2pmsg entry{};
    if (find_c2pmsg(array, n, &entry)) put(reg_of(n), entry.segment, entry.offset);
  };
  auto put_register = [&](PspReg reg, const Mp15Register& r) { put(reg, r.segment, r.offset); };
  if (mp0.major < 15) {
    for (const uint8_t n : kNumbers) put(reg_of(n), 0, 0x40u + n);
  } else if (mp0.is(15, 0, 3)) {
    for (const uint8_t n : kNumbers) put_from(mp15_0_3::kMpaspPcru0C2pmsg, n);
  } else if (mp0.is(15, 0, 8)) {
    for (const uint8_t n : {33, 35, 36, 58, 64, 67, 69, 70, 71, 81, 101, 102, 103, 115, 116, 127}) put_from(mp15_0_8::kMpaspSmnC2pmsg, n);
    put_register(PspReg::IhSwInt, mp15_0_8::kMpaspSmnIhSwInt);
    put_register(PspReg::IhSwIntCtrl, mp15_0_8::kMpaspSmnIhSwIntCtrl);
  } else if (mp0.revision == 5) {
    // 15.0.5: the ring registers in the PCRU0 array (segment 2, 0x4240 + n). The companion has no MP 15.0.5 header, so these come from
    // the section 5.1 table.
    for (const uint8_t n : {64, 67, 69, 70, 71}) put(reg_of(n), 2, 0x4240u + n);
    for (const uint8_t n : {101, 102, 103}) put(reg_of(n), 0, 0x40u + n);
  } else {
    // 15.0.0, 15.0.9: the ring registers in the PCRU1 array, the SR-IOV and signing words in the SMN array, the (unused) PSP interrupt pair.
    for (const uint8_t n : {64, 67, 69, 70, 71}) put_from(mp15_0_0::kMpaspPcru1C2pmsg, n);
    for (const uint8_t n : {63, 101, 102, 103}) put_from(mp15_0_0::kMpaspSmnC2pmsg, n);
    put_register(PspReg::IhSwInt, mp15_0_0::kMpaspSmnIhSwInt);
    put_register(PspReg::IhSwIntCtrl, mp15_0_0::kMpaspSmnIhSwIntCtrl);
  }
  (void)sriov;   // the same words exist either way; which ones a VF uses is the protocol's choice (6.3)
  *out = map;
  return true;
}

bool smu_traits(Chip chip, IpVersion mp1, bool apu, SmuTraits* out) {
  SmuTraits t;
  auto segment_mailbox = [](uint8_t segment, uint32_t message, uint32_t response, uint32_t argument) {
    MailboxLayout m;
    m.segment = segment;
    m.message = message;
    m.response = response;
    m.arguments[0] = argument;
    m.argument_count = 1;
    return m;
  };
  auto absolute_mailbox = [](uint32_t message, uint32_t response, uint32_t argument) {
    MailboxLayout m;
    m.absolute = true;
    m.message = message;
    m.response = response;
    m.arguments[0] = argument;
    m.argument_count = 1;
    return m;
  };
  const MailboxLayout general = segment_mailbox(0, 0x282, 0x29A, 0x292);   // C2PMSG_66 / 90 / 82 = 0x240 + n
  switch (chip) {
    case Chip::Tahiti: case Chip::Pitcairn: case Chip::Verde: case Chip::Oland: case Chip::Hainan:
      t.family = SmuFamily::Si;
      t.mailbox.argument_count = 0;   // served by the SouthernSeaIslands unit, not here
      *out = t;
      return true;
    case Chip::Bonaire: case Chip::Hawaii:
      t.family = SmuFamily::Smu7Ci;
      t.mailbox = absolute_mailbox(0x94, 0x95, 0xA4);
      *out = t;
      return true;
    case Chip::Kaveri: case Chip::Kabini: case Chip::Mullins:
      t.family = SmuFamily::Smu7Fusion;
      t.apu = true;
      t.mailbox = absolute_mailbox(0x94, 0x95, 0xA4);
      *out = t;
      return true;
    case Chip::Topaz: case Chip::Tonga: case Chip::Fiji: case Chip::Polaris10: case Chip::Polaris11: case Chip::Polaris12: case Chip::VegaM:
      t.family = SmuFamily::Smu71;
      t.mailbox = absolute_mailbox(0x94, 0x95, 0xA4);
      *out = t;
      return true;
    case Chip::Carrizo: case Chip::Stoney:
      t.family = SmuFamily::Smu8;
      t.apu = true;
      t.mailbox = absolute_mailbox(0x1C0, 0x1D0, 0x1E0);
      *out = t;
      return true;
    case Chip::Vega10: case Chip::Vega12:
      t.family = SmuFamily::Powerplay9;
      t.mailbox = general;
      t.firmware_flags = 0x3010028;
      t.has_one_vf_mailbox = true;
      t.one_vf = segment_mailbox(0, 0x2A5, 0x2A7, 0x2A6);   // C2PMSG_101 message, 102 argument, 103 response
      *out = t;
      return true;
    case Chip::Raven: case Chip::Raven2: case Chip::Picasso:
      t.family = SmuFamily::Powerplay10;
      t.apu = true;
      t.mailbox = general;
      t.firmware_flags = 0;   // Raven does not check the flags (7.6 step 1)
      *out = t;
      return true;
    case Chip::Vega20:
      t.family = SmuFamily::Powerplay11;
      t.mailbox = general;
      t.firmware_flags = 0x3010024;
      t.pub_ctrl = 0x3010B14;
      *out = t;
      return true;
    default:
      break;
  }
  using swsmu::Backend;
  t.family = SmuFamily::Swsmu;
  t.mailbox = general;
  t.firmware_flags = 0x3010024;
  if (chip == Chip::Arcturus && mp1.is(11, 0, 2)) {
    t.backend = Backend::Arcturus;
  } else if (any_of(mp1, 11, 0, {0, 5, 9})) {
    t.backend = Backend::Navi10;
  } else if (any_of(mp1, 11, 0, {7, 11, 12, 13})) {
    t.backend = Backend::SiennaCichlid;
  } else if (mp1.is(11, 0, 8)) {
    t.backend = Backend::CyanSkillfish;
    t.apu = true;
  } else if (any_of(mp1, 11, 5, {0, 2})) {
    t.backend = Backend::Vangogh;
    t.apu = true;
  } else if (any_of(mp1, 12, 0, {0, 1})) {
    t.backend = Backend::Renoir;
    t.apu = true;
  } else if (any_of(mp1, 13, 0, {1, 3, 8})) {
    t.backend = Backend::YellowCarp;
    t.apu = true;
  } else if (mp1.is(13, 0, 2)) {
    t.backend = Backend::Aldebaran;
  } else if (any_of(mp1, 13, 0, {4, 11})) {
    t.backend = Backend::Smu13_0_4;
    t.apu = true;
    t.firmware_flags = 0x3010028;
    t.mailbox.segment = 1;
  } else if (mp1.is(13, 0, 5)) {
    t.backend = Backend::Smu13_0_5;
    t.apu = true;
    t.mailbox = segment_mailbox(0, 0xEAE142, 0xEAE261, 0xEAE262);   // C2PMSG_2 / 33 / 34
  } else if (any_of(mp1, 13, 0, {0, 10})) {
    t.backend = Backend::Smu13_0_0;
  } else if (mp1.is(13, 0, 7)) {
    t.backend = Backend::Smu13_0_7;
    t.firmware_flags = 0x3B10028;
  } else if (any_of(mp1, 13, 0, {6, 14})) {
    t.backend = Backend::Smu13_0_6;
    t.apu = apu;
    t.firmware_flags = 0x3010028;
  } else if (mp1.is(13, 0, 12)) {
    t.backend = Backend::Smu13_0_12;
    t.apu = apu;
    t.firmware_flags = 0x3010028;
  } else if (any_of(mp1, 14, 0, {0, 1, 4, 5})) {
    t.backend = Backend::Smu14_0_0;
    t.apu = true;
    t.firmware_flags = 0x3010028;
  } else if (any_of(mp1, 14, 0, {2, 3})) {
    t.backend = Backend::Smu14_0_2;
    t.mailbox = segment_mailbox(1, 0x82, 0x9A, 0x92);
  } else if (any_of(mp1, 15, 0, {0, 5, 9})) {
    t.backend = Backend::Smu15_0_0;
    t.apu = true;
    // C2PMSG_30 message, 31 response, 32 to 34 arguments (generated MP 15.0.0 table).
    using namespace mp15_0_0;
    t.mailbox = segment_mailbox(kMp1SmnC2pmsg30.segment, kMp1SmnC2pmsg30.offset, kMp1SmnC2pmsg31.offset, kMp1SmnC2pmsg32.offset);
    t.mailbox.arguments[1] = kMp1SmnC2pmsg33.offset;
    t.mailbox.arguments[2] = kMp1SmnC2pmsg34.offset;
    t.mailbox.argument_count = 3;
    t.firmware_flags = apu ? 0x3010024 : 0;   // read only on APUs; the common SMU 15 code fails the check elsewhere (7.3 step 2)
  } else if (mp1.is(15, 0, 8)) {
    t.backend = Backend::Smu15_0_8;
    // C2PMSG_40 message, 41 response, 42 to 45 arguments (generated MP 15.0.8 table).
    using namespace mp15_0_8;
    t.mailbox = segment_mailbox(kMp1SmnC2pmsg40.segment, kMp1SmnC2pmsg40.offset, kMp1SmnC2pmsg41.offset, kMp1SmnC2pmsg42.offset);
    t.mailbox.arguments[1] = kMp1SmnC2pmsg43.offset;
    t.mailbox.arguments[2] = kMp1SmnC2pmsg44.offset;
    t.mailbox.arguments[3] = kMp1SmnC2pmsg45.offset;
    t.mailbox.argument_count = 4;
  } else [[unlikely]] {
    return false;
  }
  if (mp1.major == 11 || mp1.major == 13) t.pub_ctrl = 0x3010B14;
  if (mp1.major == 14 || mp1.major == 15) t.pub_ctrl = 0x3010D10;
  if (any_of(mp1, 13, 0, {0, 7, 10})) {
    t.has_debug_mailbox = true;
    t.debug = segment_mailbox(0, 0x28B, 0x276, 0x275);   // C2PMSG_75 / 54 / 53
  } else if (any_of(mp1, 14, 0, {2, 3})) {
    t.has_debug_mailbox = true;
    t.debug = segment_mailbox(1, 0x8B, 0x76, 0x75);   // (segment: the one the 14.0.2 mailbox uses; the document gives only the offsets)
  }
  *out = t;
  return true;
}

LoadType load_type(Chip chip, int32_t parameter) {
  switch (chip) {
    case Chip::Tahiti: case Chip::Pitcairn: case Chip::Verde: case Chip::Oland: case Chip::Hainan:
    case Chip::Bonaire: case Chip::Hawaii: case Chip::Kaveri: case Chip::Kabini: case Chip::Mullins:
      return LoadType::Direct;
    case Chip::Topaz: case Chip::Tonga: case Chip::Fiji: case Chip::Carrizo: case Chip::Stoney:
    case Chip::Polaris10: case Chip::Polaris11: case Chip::Polaris12: case Chip::VegaM:
      return LoadType::Smu;
    case Chip::CyanSkillfish:
      return LoadType::Direct;
    case Chip::CyanSkillfish2:
      return parameter != 0 ? LoadType::Psp : LoadType::Direct;
    default:
      break;
  }
  if (parameter == 0) return LoadType::Direct;
  if (parameter == 3) return LoadType::RlcBackdoor;
  return LoadType::Psp;
}

SigningResult signing_suffix(uint32_t value) {
  SigningResult result;
  if (value == 0xFFFFFFFFu) {
    result.unreadable = true;
    return result;
  }
  const bool alternative = (value & (1u << 6)) != 0, preproduction = (value & (1u << 28)) != 0;
  result.suffix = alternative && preproduction ? SigningSuffix::Unknown
                  : alternative                ? SigningSuffix::Alternative
                  : preproduction              ? SigningSuffix::PreProduction
                                               : SigningSuffix::None;
  return result;
}

bool psp_kicker(DeviceId id) { return (id.device == 0x744B && id.revision == 0x00) || (id.device == 0x7551 && id.revision == 0xC8); }

namespace {

// The legacy MP0 prefix of 1.2, or empty for the numeric form.
StringView mp0_legacy_prefix(IpVersion mp0, Chip chip) {
  if (mp0.is(9, 0, 0)) return chip == Chip::Vega12 ? "vega12" : "vega10";
  if (any_of(mp0, 10, 0, {0, 1})) return chip == Chip::Raven2 ? "raven2" : chip == Chip::Picasso ? "picasso" : "raven";
  if (mp0.major == 11 && mp0.minor == 0) {
    switch (mp0.revision) {
      case 0: return "navi10";
      case 2: return "vega20";
      case 3: return "renoir";
      case 4: return "arcturus";
      case 5: return "navi14";
      case 7: return "sienna_cichlid";
      case 9: return "navi12";
      case 11: return "navy_flounder";
      case 12: return "dimgrey_cavefish";
      case 13: return "beige_goby";
      default: return StringView();
    }
  }
  if (any_of(mp0, 11, 5, {0, 2})) return "vangogh";
  if (mp0.is(12, 0, 1)) return chip == Chip::Renoir ? "renoir" : "green_sardine";
  if (any_of(mp0, 13, 0, {1, 3})) return "yellow_carp";
  if (mp0.is(13, 0, 2)) return "aldebaran";
  return StringView();
}

StringView mp1_legacy_prefix(Chip chip, IpVersion mp1) {
  if (mp1.major == 11 && mp1.minor == 0) {
    switch (mp1.revision) {
      case 0: return "navi10_smc";
      case 5: return "navi14_smc";
      case 9: return "navi12_smc";
      case 7: return "sienna_cichlid_smc";
      case 11: return "navy_flounder_smc";
      case 12: return "dimgrey_cavefish_smc";
      case 13: return "beige_goby_smc";
      case 2: return chip == Chip::Arcturus ? "arcturus_smc" : StringView();
      default: return StringView();
    }
  }
  if (mp1.is(13, 0, 2)) return "aldebaran_smc";
  return StringView();
}

bool append_version(FirmwareName& name, StringView ip_name, IpVersion v) {
  return name.append(ip_name) && name.push_back('_') && name.append_uint(v.major) && name.push_back('_') && name.append_uint(v.minor) &&
         name.push_back('_') && name.append_uint(v.revision);
}

bool finish(FirmwareName& name, SigningSuffix signing) {
  if (signing == SigningSuffix::Alternative && !name.append("_l")) [[unlikely]] return false;
  if (signing == SigningSuffix::PreProduction && !name.append("_p")) [[unlikely]] return false;
  return name.append(".bin");
}

StringView smc_chip_name(Chip chip) {
  switch (chip) {
    case Chip::Bonaire: return "bonaire";
    case Chip::Hawaii: return "hawaii";
    case Chip::Topaz: return "topaz";
    case Chip::Tonga: return "tonga";
    case Chip::Fiji: return "fiji";
    case Chip::Polaris10: return "polaris10";
    case Chip::Polaris11: return "polaris11";
    case Chip::Polaris12: return "polaris12";
    case Chip::VegaM: return "vegam";
    case Chip::Vega10: return "vega10";
    case Chip::Vega12: return "vega12";
    case Chip::Vega20: return "vega20";
    default: return StringView();
  }
}

// 1.3: 0 = no kicker, 1 = `_k_smc`, 2 = `_k2_smc`.
uint8_t smc_kicker(Chip chip, DeviceId id) {
  const uint8_t r = id.revision;
  switch (chip) {
    case Chip::Bonaire: return (r == 0x80 || r == 0x81 || id.device == 0x665F) ? 1 : 0;
    case Chip::Hawaii: return r == 0x80 ? 1 : 0;
    case Chip::Topaz:
      return ((id.device == 0x6900 && revision_in(r, {0x81, 0x83, 0xD1, 0xD3})) || (id.device == 0x6907 && r == 0x87)) ? 1 : 0;
    case Chip::Tonga: return ((id.device == 0x6938 || id.device == 0x6939) && r == 0xF1) ? 1 : 0;
    case Chip::Polaris10:
      if (id.device == 0x67DF && revision_in(r, {0xE1, 0xF7})) return 2;
      return ((id.device == 0x67DF && revision_in(r, {0xE3, 0xE4, 0xE5, 0xE7, 0xEF})) || (id.device == 0x6FDF && revision_in(r, {0xE7, 0xEF, 0xFF}))) ? 1
                                                                                                                                            : 0;
    case Chip::Polaris11:
      if (id.device == 0x67EF && r == 0xE2) return 2;
      return ((id.device == 0x67EF && revision_in(r, {0xE0, 0xE5})) || (id.device == 0x67FF && revision_in(r, {0xCF, 0xEF, 0xFF}))) ? 1 : 0;
    case Chip::Polaris12:
      return ((id.device == 0x6987 && revision_in(r, {0xC0, 0xC1, 0xC3, 0xC7})) || (id.device == 0x6981 && revision_in(r, {0x00, 0x01, 0x10}))) ? 1
                                                                                                                                                  : 0;
    default: return 0;
  }
}

}  // namespace

bool psp_file_name(IpVersion mp0, Chip chip, DeviceId id, PspFile file, SigningSuffix signing, FirmwareName* out) {
  PspTraits traits;
  if (!psp_traits(mp0, &traits) || signing == SigningSuffix::Unknown) [[unlikely]] return false;
  FirmwareName name;
  if (!name.append("amdgpu/")) [[unlikely]] return false;
  const StringView legacy = mp0_legacy_prefix(mp0, chip);
  const bool fits = legacy.size() != 0 ? name.append(legacy) : append_version(name, "psp", mp0);
  if (!fits) [[unlikely]] return false;
  const bool kicker = psp_kicker(id);
  StringView suffix;
  switch (file) {
    case PspFile::Sos: suffix = kicker ? "_sos_kicker" : "_sos"; break;
    case PspFile::Asd: suffix = "_asd"; break;
    case PspFile::Ta: suffix = kicker ? "_ta_kicker" : "_ta"; break;
    case PspFile::Toc: suffix = (mp0.is(15, 0, 8) && id.revision == 0) ? "_toc_1" : "_toc"; break;
    case PspFile::Rl: suffix = "_rl"; break;
    case PspFile::Cap: suffix = "_cap"; break;
  }
  if (!name.append(suffix) || !finish(name, signing)) [[unlikely]] return false;
  *out = name;
  return true;
}

bool smu_file_name(Chip chip, IpVersion mp1, DeviceId id, bool hard_key, SigningSuffix signing, FirmwareName* out) {
  if (signing == SigningSuffix::Unknown) [[unlikely]] return false;
  FirmwareName name;
  if (!name.append("amdgpu/")) [[unlikely]] return false;
  const StringView smc = smc_chip_name(chip);
  if (smc.size() != 0) {
    if (!name.append(smc)) [[unlikely]] return false;
    const uint8_t kicker = smc_kicker(chip, id);
    const bool acg = chip == Chip::Vega10 && id.device == 0x687F && revision_in(id.revision, {0xC0, 0xC1, 0xC3});
    // A kicker board takes the kicker image; the soft-key image is chosen only on a Polaris 10/11 that is not a kicker (decision: status file).
    const bool soft_key = kicker == 0 && !hard_key && (chip == Chip::Polaris10 || chip == Chip::Polaris11);
    const StringView variant = kicker == 2 ? "_k2_smc" : kicker == 1 ? "_k_smc" : acg ? "_acg_smc" : soft_key ? "_smc_sk" : "_smc";
    if (!name.append(variant) || !finish(name, signing)) [[unlikely]] return false;
    *out = name;
    return true;
  }
  SmuTraits traits;
  if (!smu_traits(chip, mp1, false, &traits) || traits.family != SmuFamily::Swsmu) [[unlikely]] return false;
  using swsmu::Backend;
  switch (traits.backend) {
    case Backend::CyanSkillfish: case Backend::Vangogh: case Backend::Renoir: case Backend::YellowCarp: case Backend::Smu13_0_4:
    case Backend::Smu13_0_5: case Backend::Smu14_0_0: case Backend::Smu15_0_0:
      return false;   // the SMU of these APUs is part of the platform firmware: there is no file to load
    default:
      break;
  }
  const StringView legacy = mp1_legacy_prefix(chip, mp1);
  if (legacy.size() != 0) {
    if (!name.append(legacy)) [[unlikely]] return false;
  } else {
    if (!append_version(name, "smu", mp1)) [[unlikely]] return false;
    if (mp1.major >= 13 && psp_kicker(id) && !name.append("_kicker")) [[unlikely]] return false;
  }
  if (!finish(name, signing)) [[unlikely]] return false;
  *out = name;
  return true;
}

}  // namespace hardware::amd_fw
