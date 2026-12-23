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

// Host test of the A530/A540 GPMU (docs/Hardware/Qualcomm/AdrenoA5xx.md 8, 15): the .fw2 checks with truncated and bit-flipped files, the load IB
// (chunking at 127 dwords, the size formula), the ring stream, the AGC message of both chips in its write order, and the power init with a GPMU
// that starts, one that never reports, a failed load, a skipped load and a chip without GPMU.
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxGpmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsPm4.hpp"

using namespace hardware;
using namespace hardware::adreno_a5xx;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using W = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kSpace = 0x40000;

const ChipInfo& chip(ChipKind kind) {
  for (const ChipInfo& c : kChips)
    if (c.kind == kind) return c;
  return kChips[0];
}

W at(uint32_t dword, uint64_t value) { return W{reg::byte(dword), value}; }

// A .fw2 file: g[0] = dwords after g[0] that count, g[1] = 2, g[2] = header length H, H header dwords, then the microcode.
std::vector<uint8_t> fw2(uint32_t header, uint32_t code_dwords, uint32_t trailing = 0) {
  std::vector<uint32_t> g;
  g.push_back(2 + header + code_dwords);
  g.push_back(kGpmuImageId);
  g.push_back(header);
  for (uint32_t i = 0; i < header; ++i) g.push_back(0xEE000000 | i);
  for (uint32_t i = 0; i < code_dwords; ++i) g.push_back(0xC0DE0000 | i);
  for (uint32_t i = 0; i < trailing; ++i) g.push_back(0);
  std::vector<uint8_t> bytes;
  for (uint32_t v : g)
    for (uint32_t b = 0; b < 4; ++b) bytes.push_back(static_cast<uint8_t>(v >> (b * 8)));
  return bytes;
}

uint32_t le32_at(const std::vector<uint8_t>& bytes, uint64_t offset) {
  return uint32_t{bytes[offset]} | uint32_t{bytes[offset + 1]} << 8 | uint32_t{bytes[offset + 2]} << 16 | uint32_t{bytes[offset + 3]} << 24;
}

void test_parse() {
  {
    const std::vector<uint8_t> file = fw2(3, 10);
    GpmuFirmware fw;
    CHECK(fw.parse(ConstByteView(file.data(), file.size())));
    CHECK(fw.error() == GpmuImageError::None);
    CHECK_EQ(fw.microcode_dwords(), 10);
    CHECK_EQ(fw.microcode()[0], 0x00);
    CHECK_EQ(fw.microcode()[3], 0xC0);
  }
  {
    // A file longer than g[0] says: fine (g[0] < file dwords).
    const std::vector<uint8_t> file = fw2(0, 4, 5);
    GpmuFirmware fw;
    CHECK(fw.parse(ConstByteView(file.data(), file.size())));
    CHECK_EQ(fw.microcode_dwords(), 4);
  }
  auto fails = [](const std::vector<uint8_t>& file, GpmuImageError expected) {
    GpmuFirmware fw;
    const bool ok = fw.parse(ConstByteView(file.data(), file.size()));
    return !ok && fw.error() == expected && fw.microcode_dwords() == 0;
  };
  CHECK(fails({}, GpmuImageError::TooShort));
  CHECK(fails({1, 2, 3, 4, 5, 6, 7}, GpmuImageError::TooShort));
  std::vector<uint8_t> odd = fw2(1, 4);
  odd.push_back(0);
  CHECK(fails(odd, GpmuImageError::TooShort));
  // g[0] equal to the file's dword count (one past the end).
  std::vector<uint8_t> count_too_big = fw2(1, 4);
  count_too_big[0] = static_cast<uint8_t>(count_too_big.size() / 4);
  CHECK(fails(count_too_big, GpmuImageError::BadCount));
  std::vector<uint8_t> count_small = fw2(1, 4);
  count_small[0] = 1;
  CHECK(fails(count_small, GpmuImageError::BadCount));
  std::vector<uint8_t> not_gpmu = fw2(1, 4);
  not_gpmu[4] = 1;
  CHECK(fails(not_gpmu, GpmuImageError::NotGpmu));
  std::vector<uint8_t> header_too_big = fw2(1, 4);
  header_too_big[8] = 7;   // H > g[0] - 2 = 5
  CHECK(fails(header_too_big, GpmuImageError::BadHeader));
  std::vector<uint8_t> no_code = fw2(1, 4);
  no_code[8] = 5;   // H = g[0] - 2: no microcode
  CHECK(fails(no_code, GpmuImageError::BadHeader));
  CHECK(fails(fw2(0, kGpmuInstructionRamDwords + 1, 1), GpmuImageError::TooLarge));
  {
    GpmuFirmware fw;
    const std::vector<uint8_t> max = fw2(0, kGpmuInstructionRamDwords, 1);
    CHECK(fw.parse(ConstByteView(max.data(), max.size())));
  }
  // Every truncation of a good file fails cleanly (or passes with fewer dwords, never reading past the end).
  const std::vector<uint8_t> good = fw2(2, 9);
  for (uint64_t n = 0; n < good.size(); ++n) {
    GpmuFirmware fw;
    const bool ok = fw.parse(ConstByteView(good.data(), n));
    CHECK(!ok);
  }
  // Every single bit flip: no crash, and on success the microcode lies inside the file.
  for (uint64_t bit = 0; bit < good.size() * 8; ++bit) {
    std::vector<uint8_t> flipped = good;
    flipped[bit / 8] = static_cast<uint8_t>(flipped[bit / 8] ^ (1u << (bit % 8)));
    GpmuFirmware fw;
    if (fw.parse(ConstByteView(flipped.data(), flipped.size()))) {
      CHECK(fw.microcode().data() >= flipped.data());
      CHECK(fw.microcode().data() + fw.microcode().size() <= flipped.data() + flipped.size());
    }
  }
  CHECK(StringView(gpmu_image_error_name(GpmuImageError::TooLarge)).size() > 0);
}

void test_load_ib() {
  CHECK_EQ(gpmu_ib_bytes(0), 4);
  CHECK_EQ(gpmu_ib_bytes(127), (127 + 1 + 1) * 4);
  CHECK_EQ(gpmu_ib_bytes(300), (300 + 2 + 1) * 4);
  const std::vector<uint8_t> file = fw2(1, 300);
  GpmuFirmware fw;
  CHECK(fw.parse(ConstByteView(file.data(), file.size())));
  std::vector<uint8_t> ib(gpmu_ib_bytes(300), 0xAA);
  const uint32_t dwords = build_gpmu_load_ib(fw, ByteView(ib.data(), ib.size()));
  CHECK_EQ(dwords, 300 + 3);   // three chunks: 127, 127, 46
  CHECK_EQ(le32_at(ib, 0), adreno_cs::pkt4(0x8800, 127));
  CHECK_EQ(le32_at(ib, 4), 0xC0DE0000);
  CHECK_EQ(le32_at(ib, 128 * 4), adreno_cs::pkt4(0x8800 + 127, 127));
  CHECK_EQ(le32_at(ib, 129 * 4), 0xC0DE0000 | 127);
  CHECK_EQ(le32_at(ib, 256 * 4), adreno_cs::pkt4(0x8800 + 254, 46));
  CHECK_EQ(le32_at(ib, 302 * 4), 0xC0DE0000 | 299);
  // Too small an output, or no microcode.
  std::vector<uint8_t> small(gpmu_ib_bytes(300) - 4 * 2);
  CHECK_EQ(build_gpmu_load_ib(fw, ByteView(small.data(), small.size())), 0);
  GpmuFirmware empty;
  CHECK_EQ(build_gpmu_load_ib(empty, ByteView(ib.data(), ib.size())), 0);
  // The ring part.
  DmaArena arena;
  List<uint32_t> stream(arena);
  adreno_cs::StreamWriter writer(adreno_cs::Generation::A5xx, stream);
  write_gpmu_load_stream(writer, 0x1'2345'6000ull, dwords);
  CHECK(writer.ok());
  const uint32_t expected[] = {adreno_cs::pkt7(0x5f, 1), 0, adreno_cs::pkt7(0x3f, 3), 0x23456000, 0x1, dwords, adreno_cs::pkt7(0x5f, 1), 1};
  CHECK_EQ(stream.count(), 8);
  for (uint32_t i = 0; i < 8 && i < stream.count(); ++i) CHECK_EQ(stream[i], expected[i]);
}

void test_agc() {
  {
    RegisterModel gpu("gpu", kSpace);
    CHECK(write_agc_message(gpu, chip(ChipKind::A530), AgcParams{0x05030002, 624, 900}));
    CHECK(gpu.wrote_exactly({at(agc::kMsgState, 1), at(agc::kMsgCommand, 1), at(agc::kMsgPayload, 5448), at(agc::kMsgPayload + 1, 1),
                             at(agc::kMsgPayload + 2, 900), at(agc::kMsgPayload + 3, 624), at(agc::kMsgPayloadSize, 16), at(agc::kInitMsgMagic, 0xBABEFACE)}));
  }
  {
    RegisterModel gpu("gpu", kSpace);
    CHECK(write_agc_message(gpu, chip(ChipKind::A540), AgcParams{0x05040001, 670, 0}));
    CHECK(gpu.wrote_exactly({at(agc::kMsgState, 0x80000001), at(agc::kMsgCommand, 1), at(agc::kMsgPayload, 5448), at(agc::kMsgPayload + 1, 1),
                             at(agc::kMsgPayload + 2, 0), at(agc::kMsgPayload + 3, 670), at(agc::kMsgPayload + 34, 0x01020200),
                             at(agc::kMsgPayload + 35, 0xFFFFFCFC), at(agc::kMsgPayloadSize, 144), at(agc::kInitMsgMagic, 0xBABEFACE)}));
  }
  CHECK_EQ(a540_lm_config(0x05040001), 0x01020200);
  CHECK_EQ(a540_lm_config(0x05040000), 0x01000200);
  RegisterModel gpu("gpu", kSpace);
  CHECK(!write_agc_message(gpu, chip(ChipKind::A512), AgcParams{}));
  CHECK_EQ(gpu.write_count(), 0);
}

struct FakeRing final : IGpmuRing {
  bool idle = true;
  uint32_t calls = 0;
  uint64_t address = 0;
  uint32_t dwords = 0;
  bool run_gpmu_load(uint64_t ib_address, uint32_t ib_dwords) override {
    ++calls;
    address = ib_address;
    dwords = ib_dwords;
    return idle;
  }
};

void test_power_init() {
  const AgcParams params{0x05030002, 624, 900};
  {
    // A530: the sequence table first, then the LM registers, AGC, power collapse, load, WFI config, CM3 reset, poll, LM enable.
    RegisterModel gpu("gpu", kSpace);
    gpu.define(reg::byte(reg::kGpmuGeneral0)).script({0, 0}).reset_value(kGpmuRunning);
    FakeDriverTime time;
    FakeRing ring;
    const GpmuResult result = gpmu_power_init(gpu, chip(ChipKind::A530), params, GpmuLoad{0x5000, 303}, ring, time);
    CHECK(result.status == GpmuStatus::Running && result.ok());
    CHECK(ring.calls == 1 && ring.address == 0x5000 && ring.dwords == 303);
    const auto all = gpu.writes();
    CHECK(all.size() > sizeof(kA530LmSequence) / sizeof(kA530LmSequence[0]));
    for (uint32_t i = 0; i < sizeof(kA530LmSequence) / sizeof(kA530LmSequence[0]) && i < all.size(); ++i)
      CHECK(all[i].offset == reg::byte(kA530LmSequence[i].reg) && all[i].value == kA530LmSequence[i].value);
    CHECK(gpu.wrote_in_order({at(0xB9BA, 8), at(reg::kGpmuTempSensorId, 0x60007), at(reg::kGpmuDeltaTempThreshold, 1), at(reg::kGpmuTempSensorConfig, 1),
                              at(reg::kGpmuGpmuVoltage, 0x80000000), at(reg::kGpmuBaseLeakage, 0x4E001A), at(reg::kGpmuGpmuPwrThreshold, 0x80000000u | 6000),
                              at(reg::kGpmuBecEnable, 0x10001FFF), at(reg::kGdpmConfig1, 0x00201FF1), at(reg::kGpmuBecEnable, 0x10001FFF),
                              at(reg::kGdpmConfig1, 0x00201FF1), at(agc::kMsgState, 1), at(agc::kInitMsgMagic, 0xBABEFACE),
                              at(reg::kGpmuPwrColInterFrameCtrl, 0x7F), at(reg::kGpmuPwrColBinningCtrl, 0), at(reg::kGpmuPwrColInterFrameHyst, 0xA0080),
                              at(reg::kGpmuPwrColStaggerDelay, 0x600040), at(reg::kGpmuWfiConfig, 0x4014), at(reg::kGpmuCm3Sysreset, 0),
                              at(reg::kGdpmIntMask, 0), at(reg::kGdpmIntEn, 0x0A), at(reg::kGpmuGpmuVoltageIntrEnMask, 1),
                              at(reg::kGpmuTempThresholdIntrEnMask, 0x50000), at(reg::kGpmuThrottleUnmaskForceCtrl, 0x30000),
                              at(reg::kGpmuClockThrottleCtrl, 0x011)}));
    CHECK_EQ(gpu.read_count(reg::byte(reg::kGpmuGeneral1)), 0);   // A540 only
  }
  {
    // A540: no sequence table, no WFI config, no LM enable; GENERAL_1 carries the firmware's error code.
    RegisterModel gpu("gpu", kSpace);
    gpu.define(reg::byte(reg::kGpmuGeneral0)).reset_value(kGpmuRunning);
    gpu.define(reg::byte(reg::kGpmuGeneral1)).reset_value(0x13);
    FakeDriverTime time;
    FakeRing ring;
    const GpmuResult result = gpmu_power_init(gpu, chip(ChipKind::A540), AgcParams{0x05040001, 670, 950}, GpmuLoad{0x6000, 10}, ring, time);
    CHECK(result.status == GpmuStatus::Running && result.firmware_error == 0x13);
    CHECK(gpu.wrote_in_order({at(reg::kGpmuGpmuVoltage, 0x80000000), at(reg::kGpmuGpmuPwrThreshold, 0x80000000u | 6000), at(agc::kMsgState, 0x80000001),
                              at(reg::kGpmuPwrColStaggerDelay, 0x600040), at(reg::kGpmuCm3Sysreset, 0)}));
    CHECK(gpu.writes().front().offset == reg::byte(reg::kGpmuGpmuVoltage));
    CHECK(gpu.writes_to(reg::byte(reg::kGpmuWfiConfig)).empty());
    CHECK(gpu.writes_to(reg::byte(reg::kGdpmIntEn)).empty());
  }
  {
    // The GPMU never reports: not started after 25 us, not fatal, LM still enabled.
    RegisterModel gpu("gpu", kSpace);
    FakeDriverTime time;
    FakeRing ring;
    const GpmuResult result = gpmu_power_init(gpu, chip(ChipKind::A530), params, GpmuLoad{0x5000, 303}, ring, time);
    CHECK(result.status == GpmuStatus::NotStarted && result.ok());
    CHECK(time.total_delay_us() >= kGpmuStartTimeoutUs && time.total_delay_us() <= kGpmuStartTimeoutUs + 2 * kGpmuStartPollUs);
    CHECK_EQ(gpu.writes().back().offset, reg::byte(reg::kGpmuClockThrottleCtrl));
  }
  {
    // The ring does not go idle: the init fails right there.
    RegisterModel gpu("gpu", kSpace);
    FakeDriverTime time;
    FakeRing ring;
    ring.idle = false;
    const GpmuResult result = gpmu_power_init(gpu, chip(ChipKind::A530), params, GpmuLoad{0x5000, 303}, ring, time);
    CHECK(result.status == GpmuStatus::LoadFailed && !result.ok());
    CHECK(gpu.writes_to(reg::byte(reg::kGpmuCm3Sysreset)).empty());
    CHECK(gpu.writes_to(reg::byte(reg::kGdpmIntEn)).empty());
  }
  {
    // No load IB (the file failed its checks): steps 3 to 6 skipped, step 7 still runs.
    RegisterModel gpu("gpu", kSpace);
    FakeDriverTime time;
    FakeRing ring;
    const GpmuResult result = gpmu_power_init(gpu, chip(ChipKind::A530), params, GpmuLoad{}, ring, time);
    CHECK(result.status == GpmuStatus::NotStarted);
    CHECK_EQ(ring.calls, 0);
    CHECK(gpu.writes_to(reg::byte(reg::kGpmuCm3Sysreset)).empty());
    CHECK_EQ(gpu.read_count(reg::byte(reg::kGpmuGeneral0)), 0);
    CHECK_EQ(gpu.writes_to(reg::byte(reg::kGdpmIntEn)).size(), 1);
  }
  {
    RegisterModel gpu("gpu", kSpace);
    FakeDriverTime time;
    FakeRing ring;
    const GpmuResult result = gpmu_power_init(gpu, chip(ChipKind::A509), params, GpmuLoad{0x5000, 3}, ring, time);
    CHECK(result.status == GpmuStatus::NotGpmuChip && !result.ok());
    CHECK_EQ(gpu.write_count(), 0);
    CHECK_EQ(ring.calls, 0);
    CHECK(StringView(gpmu_status_name(GpmuStatus::LoadFailed)).size() > 0);
  }
}

}  // namespace

int main() {
  test_parse();
  test_load_ib();
  test_agc();
  test_power_init();
  if (g_failed) {
    printf("AdrenoA5xxGpmuTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA5xxGpmuTest: all passed\n");
  return 0;
}
