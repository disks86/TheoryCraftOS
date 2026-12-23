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

// Host test of the Cloud AI 100 family table (QcomAicFamily) and of the generated constants (QcomAicRegisters.hpp, QcomAicNnc.hpp) against values
// read off docs/Hardware/Qualcomm/CloudAi100.md and CloudAi100.Nnc.md by hand.
#include <stdio.h>
#include <string>
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicFamily.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicMhiFormat.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicNnc.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicRegisters.hpp"

using namespace hardware::qcom_aic;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

std::string str(StringView v) { return std::string(v.data(), v.size()); }

void test_devices() {
  CHECK(find_device(0x17cb, 0xa100) && find_device(0x17cb, 0xa100)->family == Family::Aic100);
  CHECK(find_device(0x17cb, 0xa080) && find_device(0x17cb, 0xa080)->family == Family::Aic100);
  CHECK(find_device(0x17cb, 0xa110) && find_device(0x17cb, 0xa110)->family == Family::Aic200);
  CHECK(find_device(0x17cb, 0xa111) && find_device(0x17cb, 0xa111)->family == Family::Aic200Vf);
  CHECK(!find_device(0x17cb, 0xa101));
  CHECK(!find_device(0x1002, 0xa100));
  const FamilyConfig& a100 = family_config(Family::Aic100);
  const FamilyConfig& a200 = family_config(Family::Aic200);
  const FamilyConfig& vf = family_config(Family::Aic200Vf);
  // 1.2.
  CHECK(a100.bar_mask == ((1u << 0) | (1u << 2) | (1u << 4)) && a100.mhi_bar == 0 && a100.dbc_bar == 2);
  CHECK(a200.bar_mask == ((1u << 0) | (1u << 1) | (1u << 2) | (1u << 4)) && a200.mhi_bar == 1 && a200.dbc_bar == 2);
  CHECK(vf.bar_mask == a200.bar_mask && vf.mhi_bar == 1);
  CHECK(std::string(a100.controller_name) == "AIC100" && std::string(a200.controller_name) == "AIC200" && std::string(vf.controller_name) == "AIC200_VF");
  CHECK(std::string(a100.sbl_image) == "qcom/aic100/sbl.bin" && !a100.sbl_over_bhie);
  CHECK(std::string(a200.sbl_image) == "qcom/aic200/sbl.bin" && a200.sbl_over_bhie && a200.bhie_segment_bytes == 512 * 1024);
  CHECK(vf.sbl_image == nullptr && !vf.has_sahara);
  CHECK(!a100.sahara_streaming && a200.sahara_streaming);
  CHECK(a100.has_boot_timesync && !a200.has_boot_timesync && !vf.has_boot_timesync);
}

void test_channels() {
  // 8.1, row by row: the elements and which family has the pair.
  struct Row {
    uint32_t uplink;
    const char* name;
    uint16_t elements;
    bool sbl, a100, a200, vf;
  };
  const Row rows[] = {
      {0, "QAIC_LOOPBACK", 32, false, true, true, true},    {2, "QAIC_SAHARA", 32, true, true, true, false},
      {4, "QAIC_DIAG", 32, false, true, false, false},      {6, "QAIC_SSR", 32, false, true, true, true},
      {8, "QAIC_QDSS", 32, false, true, false, false},      {10, "QAIC_CONTROL", 128, false, true, true, true},
      {12, "QAIC_LOGGING", 32, true, true, true, false},    {14, "QAIC_STATUS", 32, false, true, true, false},
      {16, "QAIC_TELEMETRY", 32, false, true, true, true},  {18, "QAIC_DEBUG", 32, false, true, false, false},
      {20, "QAIC_TIMESYNC", 32, true, true, false, false},  {22, "QAIC_TIMESYNC_PERIODIC", 32, false, true, true, false},
      {24, "IPCR", 32, false, true, true, true},
  };
  CHECK(reg::kChannelPairCount == 13);
  for (const Row& row : rows) {
    const reg::ChannelPair* pair = channel_pair(row.uplink);
    CHECK(pair && pair == channel_pair(row.uplink + 1));
    if (!pair) continue;
    CHECK(pair->uplink == row.uplink && pair->downlink == row.uplink + 1 && std::string(pair->name) == row.name && pair->elements == row.elements);
    CHECK((pair->env == reg::ChannelEnv::Sbl) == row.sbl);
    CHECK(family_has_channel(family_config(Family::Aic100), *pair) == row.a100);
    CHECK(family_has_channel(family_config(Family::Aic200), *pair) == row.a200);
    CHECK(family_has_channel(family_config(Family::Aic200Vf), *pair) == row.vf);
  }
  CHECK(!channel_pair(26) && !channel_pair(127));
  CHECK(reg::kChannelControl == 10 && reg::kChannelSahara == 2 && reg::kChannelIpcr == 24);
}

void test_images() {
  const FamilyConfig& a100 = family_config(Family::Aic100);
  const FamilyConfig& a200 = family_config(Family::Aic200);
  CHECK(a100.sahara_images.size() == 8);
  const uint32_t ids[] = {1, 2, 4, 5, 6, 8, 9, 10};
  for (uint32_t id : ids) CHECK(str(sahara_image_file(a100, id)) == "qcom/aic100/fw" + std::to_string(id) + ".bin");
  CHECK(sahara_image_file(a100, 3).empty() && sahara_image_file(a100, 7).empty() && sahara_image_file(a100, 11).empty() && sahara_image_file(a100, 0).empty());
  CHECK(a200.sahara_images.size() == 28);
  CHECK(str(sahara_image_file(a200, 5)) == "qcom/aic200/uefi.elf");
  CHECK(str(sahara_image_file(a200, 43)) == "qcom/aic200/aic200-hlos.elf");
  CHECK(str(sahara_image_file(a200, 78)) == "qcom/aic200/pvs.bin");
  CHECK(sahara_image_file(a200, 1).empty());
  CHECK(sahara_image_file(family_config(Family::Aic200Vf), 5).empty());
}

void test_constants() {
  // 5.1.
  CHECK(reg::kMhiMhicfg == 0x010 && reg::kMhiChdboff == 0x018 && reg::kMhiErdboff == 0x020 && reg::kMhiBhioff == 0x028 && reg::kMhiBhieoff == 0x02c);
  CHECK(reg::kMhiMhictrl == 0x038 && reg::kMhiMhistatus == 0x048 && reg::kMhiCcabapLower == 0x058 && reg::kMhiCcabapHigher == 0x05c);
  CHECK(reg::kMhiCrdbLower == 0x070 && reg::kMhiMhidatalimitHigher == 0x0a4 && reg::kMhiSocResetReq == 0x0b0 && reg::kMhiSocHwVersion == 0x224);
  CHECK(reg::kMhiQtimerLow == 0xa28 && reg::kMhiQtimerHigh == 0xa2c);
  CHECK(reg::kMhiMhicfg_Ner.mask() == 0x00ff0000u && reg::kMhiMhicfg_Nhwer.mask() == 0xff000000u && reg::kMhiMhicfg_Nch.mask() == 0xffu);
  CHECK(reg::kMhiMhictrl_Mhistate.mask() == 0xff00u && reg::kMhiMhictrl_Reset.mask() == 2u);
  CHECK(reg::kMhiMhistatus_Syserr.mask() == 4u && reg::kMhiMhistatus_Ready.mask() == 1u);
  // 5.2, 5.3, 5.5.
  CHECK(reg::kBhiImgaddrLow == 0x08 && reg::kBhiImgtxdb == 0x18 && reg::kBhiIntvec == 0x20 && reg::kBhiExecenv == 0x28 && reg::kBhiStatus == 0x2c);
  CHECK(reg::kBhiErrdbg3 == 0x3c && reg::kBhiSerialnu == 0x40 && reg::kBhiNumseg == 0x48);
  CHECK(reg::kBhieTxvecaddrLow == 0x2c && reg::kBhieTxvecdb == 0x3c && reg::kBhieTxvecstatus == 0x44 && reg::kBhieRxvecstatus == 0x78);
  CHECK(reg::kDbcReqhp == 0 && reg::kDbcReqtp == 4 && reg::kDbcRsphp == 8 && reg::kDbcRsptp == 12);
  // 5.4.
  CHECK(static_cast<int>(reg::ExecEnv::Amss) == 2 && static_cast<int>(reg::ExecEnv::Edl) == 6 && static_cast<int>(reg::MhiState::SysErr) == 0xff);
  CHECK(static_cast<int>(reg::MhiState::M0) == 2 && static_cast<int>(reg::MhiState::Bhi) == 7);
  // 8.4, 10.2.5.
  CHECK(static_cast<uint32_t>(reg::SaharaCmd::MemDebug64) == 0x10 && static_cast<uint32_t>(reg::SaharaCmd::WriteData) == 0x14);
  CHECK(static_cast<uint32_t>(reg::Transaction::DmaXferCont) == 18 && static_cast<uint32_t>(reg::Transaction::ValidatePartitionToDev) == 20);
  // The Nnc companion.
  CHECK(nnc::kManageMaxMsgLength == 4096 && nnc::kNncActivationCmdTypeMaxCommands == 8);
  CHECK(nnc::kNncStatusSuccess == 0 && nnc::kNncStatusSsUnderSsrError == -36 && nnc::kNncStatusUndefined == -2147483647 - 1);
  CHECK(nnc::kNncTransactionTypeDmaXferCont == 18 && nnc::kNncStatusBegin == 0);
  CHECK(nnc::NncCmdActivateResponse::kStructBytes == 96 && nnc::NncCmdActivateResponse::kMcidBase == 32 && nnc::NncCmdActivateResponse::kNspMask == 84);
  CHECK(nnc::NncCmdLoadElfRequest::kStructBytes == 96 && nnc::NncCmdLoadElfRequest::kNetworkNameBytes == 64 && nnc::NncCmdLoadElfRequest::kDataLength == 80);
  CHECK(nnc::NncCmdAttestationRequest::kSize == 4 && nnc::NncCmdAttestationRequest::kStructBytes == 8);
  CHECK(nnc::kStructureCount == 72);
  // 16.1 and 5.1.
  const SocHwVersion v = decode_soc_hw_version(kSocHwVersion);
  CHECK(v.family == 6 && v.device == 0x011 && v.major == 2 && v.minor == 0);
  CHECK(qtimer_ticks_to_us(192) == 10 && qtimer_ticks_to_us(19'200'000) == 1'000'000 && qtimer_ticks_to_us(191) == 9);
  CHECK(qtimer_ticks_to_us(~uint64_t{0}) == (~uint64_t{0} / 192) * 10 + ((~uint64_t{0}) % 192) * 10 / 192);
  // 5.1 doorbell checks.
  CHECK(chdboff_valid(4096 - 8 * 127 - 1) && !chdboff_valid(4096 - 8 * 127) && erdboff_valid(4087) && !erdboff_valid(4088));
  CHECK(channel_doorbell(0x400, 127) == 0x400 + 0x3f8);
}

}  // namespace

int main() {
  test_devices();
  test_channels();
  test_images();
  test_constants();
  if (g_failed) {
    printf("QcomAicFamilyTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("QcomAicFamilyTest: all passed\n");
  return 0;
}
