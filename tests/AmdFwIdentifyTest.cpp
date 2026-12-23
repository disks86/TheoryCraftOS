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

// Host test of AmdFwIdentify and the generated tables against docs/Hardware/AMD/FirmwarePspSmu.md sections 1.2, 1.3, 5.1, 5.2, 7.1, 8.1 and
// the Enums / SwsmuMaps / SmuMessages companions (values copied from the document by hand here, so the generator is checked too).
#include <stdio.h>
#include <string.h>
#include <string>
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuMessages.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSwsmuMaps.hpp"

using namespace hardware::amd_fw;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

std::string psp_name(IpVersion mp0, PspFile file, Chip chip = Chip::Other, DeviceId id = {}, SigningSuffix signing = SigningSuffix::None) {
  FirmwareName name;
  if (!psp_file_name(mp0, chip, id, file, signing, &name)) return "<none>";
  return std::string(name.c_str());
}

std::string smu_name(Chip chip, IpVersion mp1, DeviceId id = {}, bool hard_key = true, SigningSuffix signing = SigningSuffix::None) {
  FirmwareName name;
  if (!smu_file_name(chip, mp1, id, hard_key, signing, &name)) return "<none>";
  return std::string(name.c_str());
}

void test_psp_traits() {
  PspTraits t;
  CHECK(psp_traits(ip(9, 0, 0), &t));
  CHECK(t.variant == PspVariant::V3_1 && !t.rlc_autoload && !t.boot_time_tmr && t.ready_retries == 1 && t.ready_mask == 0x80000000u);
  CHECK(t.stages == (stage_bit(BootStage::SysDrv) | stage_bit(BootStage::Sos)) && t.mode1_through_psp && !t.sos_version_register);
  CHECK(psp_traits(ip(10, 0, 1), &t) && t.variant == PspVariant::V10 && t.stages == 0 && !t.mode1_through_psp);
  CHECK(psp_traits(ip(11, 0, 2), &t) && t.variant == PspVariant::V11 && !t.rlc_autoload && !t.centralised_pmfw);
  CHECK(t.ready_mask == 0x8000FFFFu && t.ready_retries == 20);
  CHECK(psp_traits(ip(11, 0, 4), &t) && !t.rlc_autoload && t.centralised_pmfw);
  CHECK(psp_traits(ip(11, 0, 7), &t) && t.rlc_autoload && t.centralised_pmfw);
  CHECK(psp_traits(ip(11, 5, 0), &t) && t.variant == PspVariant::V11 && t.rlc_autoload && !t.centralised_pmfw);
  CHECK(psp_traits(ip(12, 0, 1), &t) && t.variant == PspVariant::V12 && t.fixed_stage_commands && t.ready_retries == 1);
  CHECK(psp_traits(ip(11, 0, 3), &t) && t.variant == PspVariant::V12);
  CHECK(psp_traits(ip(11, 0, 8), &t) && t.variant == PspVariant::V11_0_8 && t.stages == 0);
  CHECK(psp_traits(ip(13, 0, 2), &t) && t.variant == PspVariant::V13 && t.centralised_pmfw && !t.rlc_autoload && t.ready_retries == 10);
  CHECK(t.ready_mask == 0xFFFFFFFFu && t.spl_sends_kdb && t.sos_version_register && (t.stages & stage_bit(BootStage::SpdmDrv)));
  CHECK(psp_traits(ip(13, 0, 6), &t) && t.boot_time_tmr && t.ready_retries == 3000 && t.wait_c2pmsg33_first);
  CHECK(psp_traits(ip(13, 0, 15), &t) && t.boot_time_tmr && t.ready_retries == 3000);
  CHECK(psp_traits(ip(13, 0, 0), &t) && t.rlc_autoload && t.centralised_pmfw);
  CHECK(psp_traits(ip(13, 0, 10), &t) && t.rlc_autoload && !t.centralised_pmfw);
  CHECK(psp_traits(ip(14, 0, 1), &t) && t.variant == PspVariant::V13 && t.rlc_autoload && !t.boot_time_tmr);
  CHECK(psp_traits(ip(13, 0, 4), &t) && t.variant == PspVariant::V13_0_4 && t.ready_mask == 0x80000000u && t.ready_retries == 10);
  CHECK(!(t.stages & stage_bit(BootStage::RasDrv)) && (t.stages & stage_bit(BootStage::DbgDrv)) && t.spl_sends_kdb);
  CHECK(psp_traits(ip(14, 0, 2), &t) && t.variant == PspVariant::V14 && t.boot_time_tmr && (t.stages & stage_bit(BootStage::IpKeyMgr)));
  CHECK(!(t.stages & stage_bit(BootStage::SpdmDrv)) && !t.spl_sends_kdb);
  CHECK(psp_traits(ip(14, 0, 5), &t) && t.variant == PspVariant::V14 && !t.boot_time_tmr);
  CHECK(psp_traits(ip(15, 0, 9), &t) && t.variant == PspVariant::V15_0_0 && t.stages == 0);
  CHECK(psp_traits(ip(15, 0, 3), &t) && t.variant == PspVariant::V15_0_3 && t.boot_time_tmr && (t.stages & stage_bit(BootStage::IpKeyMgr)));
  CHECK(psp_traits(ip(15, 0, 8), &t) && t.variant == PspVariant::V15_0_8 && t.boot_time_tmr && t.stages == 0);
  CHECK(!psp_traits(ip(16, 0, 0), &t));
  CHECK(!psp_traits(ip(13, 0, 9), &t));
}

void test_psp_registers() {
  PspRegisterMap m;
  CHECK(psp_registers(ip(13, 0, 0), false, &m));
  CHECK(m.has(PspReg::C2p33) && m.name(PspReg::C2p33).offset == 0x61 && m.name(PspReg::C2p33).segment == 0);   // 5.1 example: 0x16061 - 0x16000
  CHECK_EQ(m.name(PspReg::C2p64).offset, 0x80);
  CHECK_EQ(m.name(PspReg::C2p81).offset, 0x91);
  CHECK_EQ(m.name(PspReg::C2p127).offset, 0xBF);
  CHECK(!m.has(PspReg::IhSwInt));
  CHECK(psp_registers(ip(15, 0, 3), false, &m));
  CHECK(m.name(PspReg::C2p35).offset == 0x4263 && m.name(PspReg::C2p64).offset == 0x4280 && m.name(PspReg::C2p81).offset == 0x4291);
  CHECK(m.name(PspReg::C2p101).offset == 0x42A5 && m.name(PspReg::C2p64).segment == 2);
  CHECK(psp_registers(ip(15, 0, 0), false, &m));
  CHECK(m.name(PspReg::C2p64).offset == 0x4280 && m.name(PspReg::C2p64).segment == 3 && m.name(PspReg::C2p71).offset == 0x4287);
  CHECK(m.name(PspReg::C2p63).offset == 0x7F && m.name(PspReg::C2p63).segment == 0);
  CHECK(m.name(PspReg::C2p101).offset == 0xA5 && m.name(PspReg::C2p103).offset == 0xA7 && m.name(PspReg::C2p103).segment == 0);
  CHECK(!m.has(PspReg::C2p35) && !m.has(PspReg::C2p81));
  CHECK(psp_registers(ip(15, 0, 5), false, &m) && m.name(PspReg::C2p64).segment == 2 && !m.has(PspReg::C2p63));
  CHECK(psp_registers(ip(15, 0, 8), false, &m));
  CHECK(m.name(PspReg::C2p33).offset == 0x61 && m.name(PspReg::C2p33).segment == 1 && m.name(PspReg::C2p58).offset == 0x7A);
  CHECK(m.name(PspReg::C2p115).offset == 0xB3 && m.name(PspReg::C2p116).offset == 0xB4 && m.name(PspReg::C2p127).offset == 0xBF);
  CHECK(m.name(PspReg::IhSwInt).offset == 0x141 && m.name(PspReg::IhSwIntCtrl).offset == 0x142 && m.name(PspReg::IhSwInt).segment == 1);
  CHECK(!m.has(PspReg::C2p73) && !m.has(PspReg::C2p92));
  CHECK(!psp_registers(ip(8, 0, 0), false, &m));
}

void test_smu_traits() {
  SmuTraits t;
  CHECK(smu_traits(Chip::Other, ip(11, 0, 0), false, &t) && t.family == SmuFamily::Swsmu && t.backend == swsmu::Backend::Navi10);
  CHECK(t.mailbox.message == 0x282 && t.mailbox.arguments[0] == 0x292 && t.mailbox.response == 0x29A && t.mailbox.segment == 0);
  CHECK(t.firmware_flags == 0x3010024 && t.pub_ctrl == 0x3010B14 && !t.has_debug_mailbox && !t.apu);
  CHECK(smu_traits(Chip::Arcturus, ip(11, 0, 2), false, &t) && t.backend == swsmu::Backend::Arcturus);
  CHECK(smu_traits(Chip::Vega20, ip(11, 0, 2), false, &t) && t.family == SmuFamily::Powerplay11 && t.firmware_flags == 0x3010024);
  CHECK(smu_traits(Chip::Vega10, ip(9, 0, 0), false, &t) && t.family == SmuFamily::Powerplay9 && t.firmware_flags == 0x3010028);
  CHECK(t.has_one_vf_mailbox && t.one_vf.message == 0x2A5 && t.one_vf.arguments[0] == 0x2A6 && t.one_vf.response == 0x2A7);
  CHECK(smu_traits(Chip::Raven2, ip(10, 0, 1), false, &t) && t.family == SmuFamily::Powerplay10 && t.firmware_flags == 0);
  CHECK(smu_traits(Chip::Other, ip(13, 0, 4), false, &t) && t.backend == swsmu::Backend::Smu13_0_4 && t.mailbox.segment == 1);
  CHECK(t.mailbox.message == 0x282 && t.firmware_flags == 0x3010028 && t.apu);
  CHECK(smu_traits(Chip::Other, ip(13, 0, 11), false, &t) && t.backend == swsmu::Backend::Smu13_0_4);
  CHECK(smu_traits(Chip::Other, ip(13, 0, 5), false, &t) && t.mailbox.message == 0xEAE142 && t.mailbox.arguments[0] == 0xEAE262);
  CHECK(t.mailbox.response == 0xEAE261);
  CHECK(smu_traits(Chip::Other, ip(13, 0, 7), false, &t) && t.firmware_flags == 0x3B10028 && t.has_debug_mailbox);
  CHECK(t.debug.message == 0x28B && t.debug.response == 0x276 && t.debug.arguments[0] == 0x275 && t.debug.segment == 0);
  CHECK(smu_traits(Chip::Other, ip(13, 0, 10), false, &t) && t.backend == swsmu::Backend::Smu13_0_0 && t.has_debug_mailbox);
  CHECK(smu_traits(Chip::Other, ip(14, 0, 2), false, &t) && t.mailbox.segment == 1 && t.mailbox.message == 0x82 && t.mailbox.response == 0x9A);
  CHECK(t.mailbox.arguments[0] == 0x92 && t.pub_ctrl == 0x3010D10 && t.debug.message == 0x8B && t.debug.arguments[0] == 0x75);
  CHECK(smu_traits(Chip::Other, ip(14, 0, 1), false, &t) && t.backend == swsmu::Backend::Smu14_0_0 && t.mailbox.segment == 0);
  CHECK(t.firmware_flags == 0x3010028);
  CHECK(smu_traits(Chip::Other, ip(15, 0, 0), true, &t) && t.mailbox.argument_count == 3 && t.mailbox.message == 0x5E);
  CHECK(t.mailbox.response == 0x5F && t.mailbox.arguments[2] == 0x62 && t.mailbox.segment == 1 && t.firmware_flags == 0x3010024);
  CHECK(smu_traits(Chip::Other, ip(15, 0, 0), false, &t) && t.firmware_flags == 0);
  CHECK(smu_traits(Chip::Other, ip(15, 0, 8), false, &t) && t.mailbox.argument_count == 4 && t.mailbox.segment == 2);
  CHECK(t.mailbox.message == 0x68 && t.mailbox.response == 0x69 && t.mailbox.arguments[0] == 0x6A && t.mailbox.arguments[3] == 0x6D);
  CHECK(smu_traits(Chip::Other, ip(13, 0, 6), true, &t) && t.apu && t.backend == swsmu::Backend::Smu13_0_6);
  CHECK(smu_traits(Chip::Other, ip(13, 0, 12), false, &t) && !t.apu && t.backend == swsmu::Backend::Smu13_0_12);
  CHECK(smu_traits(Chip::Tonga, {}, false, &t) && t.family == SmuFamily::Smu71 && t.mailbox.absolute && t.mailbox.message == 0x94);
  CHECK(t.mailbox.response == 0x95 && t.mailbox.arguments[0] == 0xA4);
  CHECK(smu_traits(Chip::Stoney, {}, false, &t) && t.family == SmuFamily::Smu8 && t.mailbox.message == 0x1C0 && t.mailbox.response == 0x1D0);
  CHECK(t.mailbox.arguments[0] == 0x1E0);
  CHECK(smu_traits(Chip::Mullins, {}, false, &t) && t.family == SmuFamily::Smu7Fusion && t.apu);
  CHECK(smu_traits(Chip::Oland, {}, false, &t) && t.family == SmuFamily::Si && t.mailbox.argument_count == 0);
  CHECK(!smu_traits(Chip::Other, ip(16, 0, 0), false, &t));
}

void test_load_type() {
  CHECK(load_type(Chip::Hawaii) == LoadType::Direct);
  CHECK(load_type(Chip::Kabini) == LoadType::Direct);
  CHECK(load_type(Chip::Polaris11) == LoadType::Smu);
  CHECK(load_type(Chip::Stoney) == LoadType::Smu);
  CHECK(load_type(Chip::CyanSkillfish) == LoadType::Direct);
  CHECK(load_type(Chip::CyanSkillfish2) == LoadType::Psp);
  CHECK(load_type(Chip::CyanSkillfish2, 0) == LoadType::Direct);
  CHECK(load_type(Chip::Other) == LoadType::Psp);
  CHECK(load_type(Chip::Other, 0) == LoadType::Direct);
  CHECK(load_type(Chip::Other, 3) == LoadType::RlcBackdoor);
  CHECK(load_type(Chip::Vega10, 2) == LoadType::Psp);
}

void test_names() {
  CHECK(psp_name(ip(11, 0, 0), PspFile::Sos) == "amdgpu/navi10_sos.bin");
  CHECK(psp_name(ip(11, 0, 7), PspFile::Ta) == "amdgpu/sienna_cichlid_ta.bin");
  CHECK(psp_name(ip(9, 0, 0), PspFile::Sos, Chip::Vega12) == "amdgpu/vega12_sos.bin");
  CHECK(psp_name(ip(10, 0, 1), PspFile::Asd, Chip::Picasso) == "amdgpu/picasso_asd.bin");
  CHECK(psp_name(ip(10, 0, 0), PspFile::Asd, Chip::Raven) == "amdgpu/raven_asd.bin");
  CHECK(psp_name(ip(11, 5, 2), PspFile::Toc) == "amdgpu/vangogh_toc.bin");
  CHECK(psp_name(ip(13, 0, 3), PspFile::Toc) == "amdgpu/yellow_carp_toc.bin");
  CHECK(psp_name(ip(13, 0, 2), PspFile::Cap) == "amdgpu/aldebaran_cap.bin");
  CHECK(psp_name(ip(13, 0, 0), PspFile::Sos) == "amdgpu/psp_13_0_0_sos.bin");
  CHECK(psp_name(ip(13, 0, 0), PspFile::Sos, Chip::Other, {0x744B, 0x00}) == "amdgpu/psp_13_0_0_sos_kicker.bin");
  CHECK(psp_name(ip(13, 0, 0), PspFile::Ta, Chip::Other, {0x744B, 0x00}) == "amdgpu/psp_13_0_0_ta_kicker.bin");
  CHECK(psp_name(ip(13, 0, 0), PspFile::Ta, Chip::Other, {0x744B, 0x01}) == "amdgpu/psp_13_0_0_ta.bin");
  CHECK(psp_name(ip(14, 0, 3), PspFile::Sos, Chip::Other, {0x7551, 0xC8}) == "amdgpu/psp_14_0_3_sos_kicker.bin");
  CHECK(psp_name(ip(14, 0, 3), PspFile::Toc, Chip::Other, {0x7551, 0xC8}) == "amdgpu/psp_14_0_3_toc.bin");
  CHECK(psp_name(ip(15, 0, 0), PspFile::Toc, Chip::Other, {}, SigningSuffix::Alternative) == "amdgpu/psp_15_0_0_toc_l.bin");
  CHECK(psp_name(ip(15, 0, 9), PspFile::Ta, Chip::Other, {}, SigningSuffix::PreProduction) == "amdgpu/psp_15_0_9_ta_p.bin");
  CHECK(psp_name(ip(15, 0, 9), PspFile::Ta, Chip::Other, {}, SigningSuffix::Unknown) == "<none>");
  CHECK(psp_name(ip(15, 0, 8), PspFile::Toc, Chip::Other, {0x1234, 0}) == "amdgpu/psp_15_0_8_toc_1.bin");
  CHECK(psp_name(ip(15, 0, 8), PspFile::Toc, Chip::Other, {0x1234, 1}) == "amdgpu/psp_15_0_8_toc.bin");
  CHECK(psp_name(ip(15, 0, 8), PspFile::Rl) == "amdgpu/psp_15_0_8_rl.bin");
  CHECK(psp_name(ip(12, 0, 1), PspFile::Ta, Chip::Renoir) == "amdgpu/renoir_ta.bin");
  CHECK(psp_name(ip(12, 0, 1), PspFile::Ta, Chip::GreenSardine) == "amdgpu/green_sardine_ta.bin");
  CHECK(psp_name(ip(99, 0, 0), PspFile::Ta) == "<none>");

  CHECK(smu_name(Chip::Bonaire, {}) == "amdgpu/bonaire_smc.bin");
  CHECK(smu_name(Chip::Bonaire, {}, {0x6640, 0x81}) == "amdgpu/bonaire_k_smc.bin");
  CHECK(smu_name(Chip::Bonaire, {}, {0x665F, 0x00}) == "amdgpu/bonaire_k_smc.bin");
  CHECK(smu_name(Chip::Hawaii, {}, {0x67B0, 0x80}) == "amdgpu/hawaii_k_smc.bin");
  CHECK(smu_name(Chip::Topaz, {}, {0x6900, 0xD3}) == "amdgpu/topaz_k_smc.bin");
  CHECK(smu_name(Chip::Topaz, {}, {0x6900, 0x87}) == "amdgpu/topaz_smc.bin");
  CHECK(smu_name(Chip::Topaz, {}, {0x6907, 0x87}) == "amdgpu/topaz_k_smc.bin");
  CHECK(smu_name(Chip::Tonga, {}, {0x6938, 0xF1}) == "amdgpu/tonga_k_smc.bin");
  CHECK(smu_name(Chip::Tonga, {}, {0x6939, 0xF0}) == "amdgpu/tonga_smc.bin");
  CHECK(smu_name(Chip::Fiji, {}) == "amdgpu/fiji_smc.bin");
  CHECK(smu_name(Chip::Polaris10, {}, {0x67DF, 0xE7}) == "amdgpu/polaris10_k_smc.bin");
  CHECK(smu_name(Chip::Polaris10, {}, {0x6FDF, 0xFF}) == "amdgpu/polaris10_k_smc.bin");
  CHECK(smu_name(Chip::Polaris10, {}, {0x67DF, 0xF7}) == "amdgpu/polaris10_k2_smc.bin");
  CHECK(smu_name(Chip::Polaris10, {}, {0x67DF, 0xC7}) == "amdgpu/polaris10_smc.bin");
  CHECK(smu_name(Chip::Polaris10, {}, {0x67DF, 0xC7}, false) == "amdgpu/polaris10_smc_sk.bin");
  CHECK(smu_name(Chip::Polaris11, {}, {0x67EF, 0xE2}) == "amdgpu/polaris11_k2_smc.bin");
  CHECK(smu_name(Chip::Polaris11, {}, {0x67FF, 0xCF}) == "amdgpu/polaris11_k_smc.bin");
  CHECK(smu_name(Chip::Polaris12, {}, {0x6981, 0x10}) == "amdgpu/polaris12_k_smc.bin");
  CHECK(smu_name(Chip::Polaris12, {}, {0x6987, 0xC2}) == "amdgpu/polaris12_smc.bin");
  CHECK(smu_name(Chip::Polaris12, {}, {0x6987, 0xC2}, false) == "amdgpu/polaris12_smc.bin");   // no soft-key image for Polaris 12
  CHECK(smu_name(Chip::VegaM, {}) == "amdgpu/vegam_smc.bin");
  CHECK(smu_name(Chip::Vega10, ip(9, 0, 0), {0x687F, 0xC1}) == "amdgpu/vega10_acg_smc.bin");
  CHECK(smu_name(Chip::Vega10, ip(9, 0, 0), {0x687F, 0xC2}) == "amdgpu/vega10_smc.bin");
  CHECK(smu_name(Chip::Vega20, ip(11, 0, 2)) == "amdgpu/vega20_smc.bin");
  CHECK(smu_name(Chip::Arcturus, ip(11, 0, 2)) == "amdgpu/arcturus_smc.bin");
  CHECK(smu_name(Chip::Other, ip(11, 0, 0)) == "amdgpu/navi10_smc.bin");
  CHECK(smu_name(Chip::Other, ip(11, 0, 13)) == "amdgpu/beige_goby_smc.bin");
  CHECK(smu_name(Chip::Other, ip(13, 0, 2)) == "amdgpu/aldebaran_smc.bin");
  CHECK(smu_name(Chip::Other, ip(13, 0, 0)) == "amdgpu/smu_13_0_0.bin");
  CHECK(smu_name(Chip::Other, ip(13, 0, 0), {0x744B, 0}) == "amdgpu/smu_13_0_0_kicker.bin");
  CHECK(smu_name(Chip::Other, ip(14, 0, 3), {0x7551, 0xC8}) == "amdgpu/smu_14_0_3_kicker.bin");
  CHECK(smu_name(Chip::Other, ip(13, 0, 14)) == "amdgpu/smu_13_0_14.bin");
  CHECK(smu_name(Chip::Other, ip(13, 0, 4)) == "<none>");    // APU: no SMU file
  CHECK(smu_name(Chip::Other, ip(11, 5, 0)) == "<none>");
  CHECK(smu_name(Chip::Carrizo, {}) == "<none>");
  CHECK(smu_name(Chip::Tahiti, {}) == "<none>");
  CHECK(smu_name(Chip::Fiji, {}, {}, true, SigningSuffix::Unknown) == "<none>");
}

void test_signing() {
  CHECK(signing_suffix(0).suffix == SigningSuffix::None && !signing_suffix(0).unreadable);
  CHECK(signing_suffix(1u << 6).suffix == SigningSuffix::Alternative);
  CHECK(signing_suffix(1u << 28).suffix == SigningSuffix::PreProduction);
  CHECK(signing_suffix((1u << 28) | (1u << 6)).suffix == SigningSuffix::Unknown);
  CHECK(signing_suffix(0xFFFFFFFFu).unreadable && signing_suffix(0xFFFFFFFFu).suffix == SigningSuffix::None);
  CHECK(signing_suffix(0x00000005u).suffix == SigningSuffix::None);
  CHECK(psp_kicker({0x744B, 0}) && psp_kicker({0x7551, 0xC8}) && !psp_kicker({0x7551, 0}) && !psp_kicker({0x744C, 0}));
}

void test_generated_tables() {
  // Enums companion.
  CHECK_EQ(static_cast<uint32_t>(PspControl::InitGpcomRing), 0x20000);
  CHECK_EQ(static_cast<uint32_t>(PspControl::DestroyGpcomRing), 0xC0000);
  CHECK_EQ(static_cast<uint32_t>(PspCommand::LoadToc), 0x20);
  CHECK_EQ(static_cast<uint32_t>(PspCommand::FbFwReservExtAddr), 0x51);
  CHECK_EQ(static_cast<uint32_t>(PspFwType::Smu), 18);
  CHECK_EQ(static_cast<uint32_t>(PspFwType::RegList), 67);
  CHECK_EQ(static_cast<uint32_t>(PspFwType::Pptable), 73);
  CHECK_EQ(static_cast<uint32_t>(TeeError::ErrorCancel), 0xFFFF0002u);
  CHECK_EQ(static_cast<uint32_t>(PspBootloaderCommand::LoadTosSplTable), 0x10000000u);
  CHECK_EQ(static_cast<uint32_t>(PspBootloaderCommand::LoadSpdmdrv), 0x20000000u);
  CHECK_EQ(static_cast<uint32_t>(PspDescriptorType::PspSpl), 5);
  CHECK_EQ(static_cast<uint32_t>(TaDescriptorType::PspXgmiAux), 8);
  CHECK_EQ(static_cast<uint32_t>(UcodeId::Smc), 57);
  CHECK_EQ(kUcodeIdCount, 78);
  CHECK_EQ(kUcodeFwTypeCommon[static_cast<uint32_t>(UcodeId::Smc)], 18);
  CHECK_EQ(kUcodeFwTypeCommon[static_cast<uint32_t>(UcodeId::CpMec2)], 4);
  CHECK_EQ(kUcodeFwTypeCommon[static_cast<uint32_t>(UcodeId::SdmaRs64)], 71);
  CHECK_EQ(kUcodeFwTypeCommon[static_cast<uint32_t>(UcodeId::Mp5)], 158);
  CHECK_EQ(kUcodeFwTypeCommon[static_cast<uint32_t>(UcodeId::Storage)], kNoFwType);
  CHECK_EQ(kUcodeFwType15_0_3[static_cast<uint32_t>(UcodeId::SdmaRs64)], 9);
  CHECK_EQ(kUcodeFwType15_0_3[static_cast<uint32_t>(UcodeId::CpCe)], kNoFwType);
  CHECK_EQ(kUcodeFwType15_0_8[static_cast<uint32_t>(UcodeId::CpMes)], 76);
  CHECK_EQ(kUcodeFwType15_0_8[static_cast<uint32_t>(UcodeId::SdmaUcodeTh0)], 9);
  // SwsmuMaps companion (navi10 rows copied from the document).
  const swsmu::BackendMap& navi10 = swsmu::kBackends[static_cast<uint32_t>(swsmu::Backend::Navi10)];
  CHECK(strcmp(navi10.name, "navi10") == 0);
  CHECK_EQ(navi10.messages[static_cast<uint32_t>(swsmu::Message::GetSmuVersion)].number, 0x2);
  CHECK_EQ(navi10.messages[static_cast<uint32_t>(swsmu::Message::GetSmuVersion)].flags, 1);
  CHECK_EQ(navi10.messages[static_cast<uint32_t>(swsmu::Message::RunBtc)].number, 0x3A);
  CHECK_EQ(navi10.messages[static_cast<uint32_t>(swsmu::Message::GetUmcFwWa)].number, 0x50);
  CHECK_EQ(navi10.messages[static_cast<uint32_t>(swsmu::Message::RequestGfxclk)].number, swsmu::kAbsent);
  CHECK_EQ(navi10.clocks[static_cast<uint32_t>(swsmu::Clock::Dcefclk)], 5);
  CHECK_EQ(navi10.clocks[static_cast<uint32_t>(swsmu::Clock::Fclk)], 1);
  CHECK_EQ(navi10.features[static_cast<uint32_t>(swsmu::Feature::FanControl)], 32);
  CHECK_EQ(navi10.features[static_cast<uint32_t>(swsmu::Feature::ApccDfll)], 42);
  const swsmu::BackendMap& cyan = swsmu::kBackends[static_cast<uint32_t>(swsmu::Backend::CyanSkillfish)];
  CHECK_EQ(cyan.messages[static_cast<uint32_t>(swsmu::Message::GetEnabledSmuFeatures)].number, 0x3D);
  CHECK_EQ(cyan.tables[static_cast<uint32_t>(swsmu::Table::SmuMetrics)].number, 6);
  CHECK(cyan.tables[static_cast<uint32_t>(swsmu::Table::SmuMetrics)].transferable);
  const swsmu::BackendMap& arcturus = swsmu::kBackends[static_cast<uint32_t>(swsmu::Backend::Arcturus)];
  CHECK_EQ(arcturus.tables[static_cast<uint32_t>(swsmu::Table::ActivityMonitorCoeff)].number, 10);
  CHECK_EQ(arcturus.workloads[static_cast<uint32_t>(swsmu::Workload::Custom)], 4);
  CHECK_EQ(arcturus.power_sources[static_cast<uint32_t>(swsmu::PowerSource::Dc)], 1);
  // A "?" in the companion (Sienna Cichlid power sources): generated as unknown.
  const swsmu::BackendMap& sienna = swsmu::kBackends[static_cast<uint32_t>(swsmu::Backend::SiennaCichlid)];
  CHECK_EQ(sienna.power_sources[static_cast<uint32_t>(swsmu::PowerSource::Ac)], 0xFE);
  // Flags 6 = RAS_PRI + NO_PRECHECK exist somewhere (13.0.6 class).
  bool saw_no_precheck = false;
  for (const swsmu::BackendMap& b : swsmu::kBackends) {
    for (const swsmu::MessageSlot& m : b.messages) saw_no_precheck |= (m.flags & swsmu::kFlagNoPrecheck) != 0 && (m.flags & swsmu::kFlagRasPriority) != 0;
  }
  CHECK(saw_no_precheck);
  // SmuMessages companion.
  CHECK_EQ(ppsmc::cz_ppsmc::PPSMC_MSG_Test, 0x1);
  CHECK_EQ(ppsmc::cz_ppsmc::PPSMC_Result_Failed, 0xFF);
}

}  // namespace

int main() {
  test_psp_traits();
  test_psp_registers();
  test_smu_traits();
  test_load_type();
  test_names();
  test_signing();
  test_generated_tables();
  if (g_failed) {
    printf("AmdFwIdentifyTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdFwIdentifyTest: all passed\n");
  return 0;
}
