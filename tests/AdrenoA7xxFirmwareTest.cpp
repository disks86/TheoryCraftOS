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

// Firmware of the Adreno A7xx unit (docs/Hardware/Qualcomm/AdrenoA7xx.md sections 8.1 to 8.5): the SQE, GMU and zap image names of every chip
// as the document's tables give them, the GMU chip id per chip (and the A730's derived one), the SQE upload (read-only buffer, the file from
// byte 4) followed by run_cp_start() writing its address, the zap load through the secure monitor with the catalog's or the board's name, and
// that no chip has an AQE image loaded (8.5).
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeAdrenoA7xxCp.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxCp.hpp"

using namespace hardware;
using namespace hardware::adreno_a7xx;
using drivertest::FakeAdrenoA7xx;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint64_t W(uint32_t reg) { return uint64_t{reg} * 4; }
std::string str(const char* s) { return s ? s : "(none)"; }

struct Names {
  uint32_t id;
  Chip chip;
  const char* sqe;
  const char* gmu;
  const char* zap;
  uint32_t gmu_chip_id;
};
// Sections 8.1 to 8.4.
const Names kNames[] = {
    {0x07000200, Chip::A702, "a702_sqe.fw", nullptr, "a702_zap.mbn", 0},
    {0x43020100, Chip::A722, "qcom/gen71700_sqe.fw", "qcom/gen71700_gmu.bin", nullptr, 0x07110000},
    {0x07030001, Chip::A730, "a730_sqe.fw", "gmu_gen70000.bin", "a730_zap.mdt", 0x07030100},
    {0x43050a01, Chip::A740, "a740_sqe.fw", "gmu_gen70200.bin", "a740_zap.mdt", 0x07020100},
    {0x43050c01, Chip::X185, "gen70500_sqe.fw", "gen70500_gmu.bin", nullptr, 0x07050001},
    {0x43030c00, Chip::X145, "gen71500_sqe.fw", "gen71500_gmu.bin", nullptr, 0x070f0000},
    {0x43051401, Chip::A750, "gen70900_sqe.fw", "gmu_gen70900.bin", "gen70900_zap.mbn", 0x07090100},
};

void test_names() {
  for (const Names& n : kNames) {
    const Identity identity = identify_chip_id(n.id);
    CHECK(identity.chip && identity.gmu);
    if (!identity.chip || !identity.gmu) continue;
    CHECK(identity.chip->chip == n.chip);
    const adreno_gmu::ChipInfo& g = *identity.gmu;
    if (str(g.sqe_firmware) != str(n.sqe) || str(g.gmu_firmware) != str(n.gmu) || str(g.zap_firmware) != str(n.zap)) {
      printf("  0x%08x: %s %s %s\n", n.id, str(g.sqe_firmware).c_str(), str(g.gmu_firmware).c_str(), str(g.zap_firmware).c_str());
      CHECK(false);
    }
    CHECK(g.aqe_firmware == nullptr);   // 8.5: no A7xx loads an AQE image
    if (n.gmu_chip_id != 0) CHECK(adreno_gmu::gmu_chip_id(g) == n.gmu_chip_id);
  }
  CHECK(adreno_gmu::derive_gmu_chip_id(0x07030001) == 0x07030100);
}

std::vector<uint8_t> sqe_file() {
  std::vector<uint8_t> out;
  const auto put = [&](uint32_t v) { for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(v >> (8 * i))); };
  put(0);            // not fetched by the CP
  put(0x01740123);   // the version NOP
  put(0x01000040);
  put(0);
  for (uint32_t i = 0; i < 8; ++i) put(0x10000000 + i);
  return out;
}

void test_sqe_upload_and_start() {
  FakeAdrenoA7xx w(0x43050a01);
  const std::vector<uint8_t> file = sqe_file();
  adreno_gmu::AdrenoGmuSqe sqe;
  CHECK(sqe.load(w.memory, *w.identity.gmu, ConstByteView(file.data(), file.size()), {}) == adreno_gmu::AdrenoGmuSqe::Status::Ok);
  CHECK(w.memory.kinds[sqe.sqe_address()] == "ro");
  CHECK(w.memory.buffers[sqe.sqe_address()] == std::vector<uint8_t>(file.begin() + 4, file.end()));
  CHECK(w.buffers.allocate(w.memory, w.chip(), 1) == AdrenoA7xxKernelBuffers::Status::Ok);
  adreno_gmu::AdrenoGmuZap zap;
  CHECK(zap.prepare(nullptr, *w.identity.gmu, adreno_gmu::ZapNode{}) == adreno_gmu::AdrenoGmuZap::Result::Ready);
  CpStartInput input;
  input.chip = w.identity.chip;
  input.gmu_chip = w.identity.gmu;
  input.buffers = &w.buffers;
  input.sqe_address = sqe.sqe_address();
  input.zap = &zap;
  CHECK(run_cp_start(w.map, input, w.time, w.heap).ok());
  CHECK(w.gpu.writes_to(W(reg::gpu::kCpSqeInstrBase)) == std::vector<uint64_t>{sqe.sqe_address() & 0xffffffff});
  CHECK(w.gpu.writes_to(W(reg::gpu::kCpSqeInstrBase + 1)) == std::vector<uint64_t>{sqe.sqe_address() >> 32});
  sqe.release(w.memory);
}

void test_zap() {
  {
    // The catalog's name, through the loader (PAS 13).
    const Identity identity = identify_chip_id(0x43050a01);
    drivertest::FakeAdrenoGmuSecureWorld secure;
    adreno_gmu::AdrenoGmuZap zap;
    adreno_gmu::ZapNode node{true, true, StringView()};
    CHECK(zap.prepare(&secure, *identity.gmu, node) == adreno_gmu::AdrenoGmuZap::Result::Ready);
    CHECK(zap.state() == adreno_gmu::AdrenoGmuZap::State::Loaded);
    bool loaded = false;
    for (const std::string& call : secure.calls) loaded |= call == "load 13 a740_zap.mdt loader";
    CHECK(loaded);
  }
  {
    // The X1-85 catalog names none: the board's firmware-name is used, directly.
    const Identity identity = identify_chip_id(0x43050c01);
    drivertest::FakeAdrenoGmuSecureWorld secure;
    adreno_gmu::AdrenoGmuZap zap;
    adreno_gmu::ZapNode node{true, true, StringView("qcom/x1e80100/gen70500_zap.mbn")};
    CHECK(zap.prepare(&secure, *identity.gmu, node) == adreno_gmu::AdrenoGmuZap::Result::Ready);
    bool loaded = false;
    for (const std::string& call : secure.calls) loaded |= call == "load 13 qcom/x1e80100/gen70500_zap.mbn direct";
    CHECK(loaded);
  }
  {
    // No zap-shader node (a laptop without Qualcomm's secure firmware): the RBBM_SECVID_TRUST_CNTL path.
    const Identity identity = identify_chip_id(0x43050c01);
    adreno_gmu::AdrenoGmuZap zap;
    CHECK(zap.prepare(nullptr, *identity.gmu, adreno_gmu::ZapNode{}) == adreno_gmu::AdrenoGmuZap::Result::Ready);
    CHECK(zap.state() == adreno_gmu::AdrenoGmuZap::State::None);
  }
}

}  // namespace

int main() {
  test_names();
  test_sqe_upload_and_start();
  test_zap();
  if (g_failed) {
    printf("AdrenoA7xxFirmwareTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AdrenoA7xxFirmwareTest: all passed\n");
  return 0;
}
