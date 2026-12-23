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

// HFI message payloads and CP bring-up payloads of the Adreno GMU unit (AdrenoGmu/AdrenoGmuMessages, docs/Hardware/Qualcomm/AdrenoGmu.md sections
// 10.3-10.10 and 10.13): every dword position of the layouts in the document.
#include <stdint.h>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuMessages.hpp"

using namespace hardware;
using namespace hardware::adreno_gmu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

const ChipInfo& chip(uint32_t id) { return *find_chip(id, {}); }

// A GPU table of 3 levels (0, 300, 600 MHz) and a GMU table of 2 (0, 200 MHz), with votes 0x100 + level and 0x200 + level.
struct Tables {
  FrequencyTable gpu, gmu;
  uint32_t gx[32], cx[8], dep[32];
  Tables(uint32_t gpu_levels = 3, uint32_t gmu_levels = 2) {
    gpu.count = gpu_levels;
    for (uint32_t i = 0; i < gpu_levels; ++i) gpu.entry[i].hz = i * 300'000'000ull, gx[i] = 0x100 + i, dep[i] = 0x300 + i;
    gmu.count = gmu_levels;
    for (uint32_t i = 0; i < gmu_levels; ++i) gmu.entry[i].hz = i * 200'000'000ull, cx[i] = 0x200 + i;
  }
  PerfTableInput input() const {
    PerfTableInput in;
    in.gpu = &gpu;
    in.gmu = &gmu;
    in.gx_votes = ArrayView<const uint32_t>(gx, gpu.count);
    in.cx_votes = ArrayView<const uint32_t>(cx, gmu.count);
    in.dependency_votes = ArrayView<const uint32_t>(dep, gpu.count);
    return in;
  }
};

void test_simple_messages() {
  HfiPayload p;
  CHECK(build_init(0x60010000, 0x4000, BootState::Cold, &p) && p.count == 4 && p.word[0] == 0 && p.word[1] == 0x60010000 && p.word[2] == 0x4000 &&
        p.word[3] == 1);
  CHECK(build_fw_version(&p) && p.count == 1 && p.word[0] == 0x100a0000);
  CHECK(kLegacyHfiVersion == ((1u << 28) | (1u << 19) | (1u << 17)));
  CHECK(build_core_fw_start(&p) && p.count == 1 && p.word[0] == 0);
  build_empty(&p);
  CHECK(p.count == 0);
  CHECK(build_feature_ctrl(kFeatureIfpc, 1, kIfpcHysteresis, &p) && p.count == 3 && p.word[0] == 9 && p.word[1] == 1 && p.word[2] == 0x1680);
  CHECK(build_gx_bw_perf_vote(4, 0x0fff0103, &p) && p.count == 3 && p.word[0] == 1 && p.word[1] == 4 && p.word[2] == 0x0fff0103);
  CHECK(build_prepare_slumber(&p) && p.count == 2 && p.word[0] == 0 && p.word[1] == 0);
  CHECK(thin_memory_data(14) == 0xe0);
  // The payload never grows past 254 dwords.
  p.clear();
  for (uint32_t i = 0; i < HfiPayload::kMaxDwords; ++i) CHECK(p.push(i));
  CHECK(!p.push(1) && p.count == HfiPayload::kMaxDwords);
}

void test_perf_tables() {
  Tables t;
  HfiPayload p;
  CHECK(perf_table_form(chip(0x06030001)) == PerfTableForm::V1 && perf_table_form(chip(0x06050002)) == PerfTableForm::V2 &&
        perf_table_form(chip(0x43050a01)) == PerfTableForm::V2 && perf_table_form(chip(0x44050a01)) == PerfTableForm::A8xx);
  // V1: levels, then 16 GX (vote, kHz) and 4 CX (vote, kHz): 42 dwords.
  CHECK(build_perf_table(PerfTableForm::V1, t.input(), &p) && p.count == 42);
  CHECK(p.word[0] == 3 && p.word[1] == 2);
  CHECK(p.word[2] == 0x100 && p.word[3] == 0 && p.word[4] == 0x101 && p.word[5] == 300'000 && p.word[6] == 0x102 && p.word[7] == 600'000);
  CHECK(p.word[8] == 0 && p.word[33] == 0);
  CHECK(p.word[34] == 0x200 && p.word[35] == 0 && p.word[36] == 0x201 && p.word[37] == 200'000 && p.word[41] == 0);
  // V2: GX entries of three dwords, the ACD word 0xffffffff in each of the 16: 2 + 48 + 8 = 58.
  CHECK(build_perf_table(PerfTableForm::V2, t.input(), &p) && p.count == 58);
  CHECK(p.word[2] == 0x100 && p.word[3] == 0xffffffffu && p.word[4] == 0 && p.word[5] == 0x101 && p.word[7] == 300'000);
  CHECK(p.word[11] == 0 && p.word[12] == 0xffffffffu && p.word[13] == 0);   // unused fourth level
  CHECK(p.word[50] == 0x200 && p.word[52] == 0x201 && p.word[53] == 200'000);
  // A8xx TABLE type 1: version, type, GX entry (count, stride 3, data), CX entry (count, stride 2, data).
  CHECK(build_perf_table(PerfTableForm::A8xx, t.input(), &p) && p.count == 2 + 2 + 9 + 2 + 4);
  CHECK(p.word[0] == 0 && p.word[1] == 1 && p.word[2] == 3 && p.word[3] == 3);
  CHECK(p.word[4] == 0x100 && p.word[5] == 0x300 && p.word[6] == 0 && p.word[10] == 0x102 && p.word[11] == 0x302 && p.word[12] == 600'000);
  CHECK(p.word[13] == 2 && p.word[14] == 2 && p.word[15] == 0x200 && p.word[16] == 0 && p.word[17] == 0x201 && p.word[18] == 200'000);
  CHECK(perf_table_message(PerfTableForm::A8xx) == 15 && perf_table_message(PerfTableForm::V2) == 4);
  // Too many levels for the fixed layouts; A8xx carries 32.
  Tables big(17, 5);
  CHECK(!build_perf_table(PerfTableForm::V1, big.input(), &p) && !build_perf_table(PerfTableForm::V2, big.input(), &p));
  CHECK(build_perf_table(PerfTableForm::A8xx, big.input(), &p) && p.count == 4 + 51 + 2 + 10);
  Tables cx5(3, 5);
  CHECK(!build_perf_table(PerfTableForm::V2, cx5.input(), &p));
  PerfTableInput shorter = t.input();
  shorter.gx_votes = ArrayView<const uint32_t>(t.gx, 2);
  CHECK(!build_perf_table(PerfTableForm::V2, shorter, &p));
  shorter = t.input();
  shorter.dependency_votes = {};
  CHECK(!build_perf_table(PerfTableForm::A8xx, shorter, &p) && build_perf_table(PerfTableForm::V2, shorter, &p));
}

void test_bw_table() {
  BandwidthTable table;
  table.levels = 2, table.cnoc_commands = 1, table.ddr_commands = 3, table.cnoc_wait = 1, table.ddr_wait = 5;
  table.cnoc_address[0] = 0x5007c;
  table.cnoc_data[1][0] = 0x60000001;
  table.ddr_address[0] = 0x50000, table.ddr_address[2] = 0x5000c;
  table.ddr_data[1][2] = 0x60000008;
  table.ddr_data[15][7] = 0x1234;
  HfiPayload p;
  CHECK(build_bw_table(table, &p) && p.count == 159);
  // Payload index = document dword - 1.
  CHECK(p.word[0] == 2 && p.word[1] == 1 && p.word[2] == 3 && p.word[3] == 1 && p.word[4] == 5);
  CHECK(p.word[5] == 0x5007c);                 // dword 6: first CNOC address
  CHECK(p.word[11 + 6] == 0x60000001);         // dword 12 + 6: CNOC data of level 1, command 0
  CHECK(p.word[23] == 0x50000 && p.word[25] == 0x5000c);   // dwords 24..31: DDR addresses
  CHECK(p.word[31 + 8 + 2] == 0x60000008);     // dword 32 + 8: DDR data of level 1, command 2
  CHECK(p.word[158] == 0x1234);
  table.levels = 0;
  CHECK(!build_bw_table(table, &p));
  table.levels = 17;
  CHECK(!build_bw_table(table, &p));
}

void test_acd() {
  FrequencyTable gpu;
  gpu.count = 4;
  gpu.entry[0].acd_level = 0x55;   // level 0 is skipped
  gpu.entry[1].acd_level = 0xa0;
  gpu.entry[3].acd_level = 0xb0;
  HfiPayload p;
  CHECK(has_acd(gpu));
  CHECK(build_acd_table(gpu, &p) && p.count == 36);
  CHECK(p.word[0] == 1 && p.word[1] == 0xa && p.word[2] == 1 && p.word[3] == 2 && p.word[4] == 0xa0 && p.word[5] == 0xb0 && p.word[6] == 0);
  gpu.entry[1].acd_level = gpu.entry[3].acd_level = 0;
  CHECK(!has_acd(gpu) && !build_acd_table(gpu, &p));
  // A level marked "no ACD level" counts as none, so has_acd() and build_acd_table() agree.
  gpu.entry[2].acd_level = 0xffffffffu;
  CHECK(!has_acd(gpu) && !build_acd_table(gpu, &p));
}

struct RecordingAoss final : IAdrenoGmuAoss {
  bool accept = true;
  int sent = 0;
  char last[64] = {};
  uint64_t last_size = 0;
  bool send(StringView message) override {
    ++sent;
    last_size = message.size() < sizeof(last) ? message.size() : sizeof(last) - 1;
    for (uint64_t i = 0; i < last_size; ++i) last[i] = message.data()[i];
    last[last_size] = 0;
    return accept;
  }
  bool last_is(StringView text) const { return StringView(last, last_size).equals(text); }
};

void test_aoss_acd() {
  FrequencyTable gpu;
  gpu.count = 3;
  RecordingAoss aoss;
  // No ACD: val 0 is sent, and a refusal or a missing mailbox is not an error.
  CHECK(notify_aoss_acd(&aoss, gpu) == AossAcdStatus::Ok && aoss.sent == 1 && aoss.last_is("{class: gpu, res: acd, val: 0}"));
  aoss.accept = false;
  CHECK(notify_aoss_acd(&aoss, gpu) == AossAcdStatus::Ok && aoss.sent == 2);
  CHECK(notify_aoss_acd(nullptr, gpu) == AossAcdStatus::Ok);
  // ACD on a level: val 1, and failing to reach the AOSS is an error.
  gpu.entry[2].acd_level = 0x882e5ffd;
  aoss.accept = true;
  CHECK(notify_aoss_acd(&aoss, gpu) == AossAcdStatus::Ok && aoss.sent == 3 && aoss.last_is("{class: gpu, res: acd, val: 1}"));
  aoss.accept = false;
  CHECK(notify_aoss_acd(&aoss, gpu) == AossAcdStatus::Failed && aoss.sent == 4);
  CHECK(notify_aoss_acd(nullptr, gpu) == AossAcdStatus::NoMailbox);
}

void test_clx() {
  const ChipInfo& x285 = chip(0x44070001);
  CHECK(x285.clx != nullptr);
  HfiPayload p;
  CHECK(build_clx_table(*x285.clx, &p) && p.count == 13);
  CHECK(p.word[0] == 0x00020001 && p.word[1] == 0x22fc0000 && p.word[4] == 1 && p.word[6] == 100 && p.word[7] == 0x30fc0000 && p.word[12] == 100);
  CHECK(build_limits_table(*x285.clx, &p) && p.count == 4 + 32);
  CHECK(p.word[0] == 0 && p.word[1] == 10 && p.word[2] == 4 && p.word[3] == 8);
  // IFF / GX: feature 0, domain 0; enable 1; sid 12; 5 us; 18000 mA.
  CHECK(p.word[4] == 0 && p.word[5] == 1 && p.word[6] == 0 && p.word[9] == 12 && p.word[10] == 5 && p.word[11] == 18000);
  // IFF / MX: domain 1 in byte 1.
  CHECK(p.word[12] == 0x100 && p.word[17] == 18 && p.word[18] == 2000 && p.word[19] == 6000);
  // PCLX / MX: feature 1, domain 1, disabled.
  CHECK(p.word[28] == 0x101 && p.word[29] == 0 && p.word[35] == 18000);
  const ChipInfo& a840 = chip(0x44050a01);
  CHECK(build_clx_table(*a840.clx, &p) && p.word[1] == 0x317c0000 && p.word[12] == 50);
  ClxTable empty{};
  CHECK(!build_limits_table(empty, &p));
}

void test_cp_payloads() {
  CpPayload p;
  // A6xx, Linux form: 0x2f, 3, 0x20000000 and five zeros.
  CHECK(build_cp_me_init(chip(0x06030001), 0, &p) && p.count == 8);
  CHECK(p.word[0] == 0x2f && p.word[1] == 3 && p.word[2] == 0x20000000 && p.word[3] == 0 && p.word[7] == 0);
  // A6xx, KGSL form with the power-up list.
  CHECK(build_cp_me_init(chip(0x06050002), 0x1'2345'6000ull, &p) && p.count == 10);
  CHECK(p.word[0] == 0x16f && p.word[1] == 3 && p.word[2] == 0x20000000 && p.word[3] == 0 && p.word[5] == 0 && p.word[6] == 2 &&
        p.word[7] == 0x23456000 && p.word[8] == 1 && p.word[9] == 0);
  // A7xx and A8xx: 0x14b, 3, 0x20000000, 2, list low, high, 0x80000000.
  CHECK(build_cp_me_init(chip(0x43050a01), 0xfc00'1000ull, &p) && p.count == 7);
  CHECK(p.word[0] == 0x14b && p.word[1] == 3 && p.word[2] == 0x20000000 && p.word[3] == 2 && p.word[4] == 0xfc001000 && p.word[5] == 0 &&
        p.word[6] == 0x80000000u);
  CHECK(build_cp_me_init(chip(0x44050a01), 0x1000, &p) && p.word[0] == 0x14b);
  CHECK(!build_cp_me_init(chip(0x43050a01), 0, &p));
  // The A702 is an A6xx-like part: no CP_THREAD_CONTROL, the A6xx CP_ME_INIT.
  CHECK(!build_cp_thread_control_for_init(chip(0x07000200), &p) && build_cp_me_init(chip(0x07000200), 0, &p) && p.word[0] == 0x2f);
  CHECK(build_cp_thread_control_for_init(chip(0x43051401), &p) && p.count == 1 && p.word[0] == 0x08000000);
}

}  // namespace

int main() {
  test_simple_messages();
  test_perf_tables();
  test_bw_table();
  test_acd();
  test_aoss_acd();
  test_clx();
  test_cp_payloads();
  if (g_failed) {
    printf("AdrenoGmuMessagesTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AdrenoGmuMessagesTest: all passed\n");
  return 0;
}
