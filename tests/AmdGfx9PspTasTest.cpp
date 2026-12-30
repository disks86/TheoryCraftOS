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

// Host test of the GFX9 trusted applications (AmdGfx9PspTas, FirmwarePspSmu.md 7.2 step 14 and 8.9, decision D57):
//   - the RAS decision of every chip from the VBIOS facts (memory ECC from umc_info, SRAM ECC and the dynamic boot configuration from the
//     firmware capability), the GECC policy and the RAS TA's init flags (discrete, one XCC, the memory type);
//   - the TA initialisations of the loader's TAs against FirmwarePspSmu's PSP model (tests/FakeAmdFwPsp.hpp, read only) on a Vega 20
//     (MP0 11.0.2) KM ring: the exact INVOKE_CMD (session and TA command) and shared-buffer words, the HDP flush before and the invalidate
//     after, a TA answering failure, a PSP answering with a non-zero status (a warning: the TA decides), a PSP that never fences, a secure
//     display TA without the 0xAB answer, a shared buffer too small for the layout, HDCP / DTM (nothing sent), RAS and XGMI (refused).
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeAmdFwGpu.hpp"
#include "FakeAmdFwPsp.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9PspLoad.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9PspTas.hpp"

using namespace hardware;
using namespace hardware::amd_gfx9;
using amd_fw_test::FakeAmdFwGpu;
using amd_fw_test::FakeAmdFwPsp;
using drivertest::FakeDriverTime;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kInvokeCmd = 3;   // GFX_CMD_ID_INVOKE_CMD (FirmwarePspSmu.md 8.9)

uint32_t le32(const uint8_t* p) { return uint32_t{p[0]} | (uint32_t{p[1]} << 8) | (uint32_t{p[2]} << 16) | (uint32_t{p[3]} << 24); }
void put32(uint8_t* p, uint32_t v) {
  for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}

void test_ras_config() {
  VbiosFacts vbios;
  vbios.memory_present = true;
  vbios.memory.codes = amd_atom::AtomMemoryCodes::Dgpu;
  vbios.memory.type = 0x60;   // HBM2
  amd_atom::AtomEccInfo ecc;
  ecc.capable = true;
  for (uint32_t c = 0; c < kChipCount; ++c) {
    const Chip chip = static_cast<Chip>(c);
    const bool ras_chip = chip == Chip::kVega20 || chip == Chip::kArcturus || chip == Chip::kAldebaran;
    CHECK(chip_info(chip).ras == ras_chip);
    const Gfx9RasConfig r = gfx9_ras_config(chip, &vbios, &ecc);
    CHECK(r.enabled == ras_chip);
    CHECK(r.umc);
    CHECK(!r.sram && !r.dynamic_boot_config);
    // No VBIOS read: nothing is known, RAS stays off on every chip.
    const Gfx9RasConfig none = gfx9_ras_config(chip, nullptr, nullptr);
    CHECK(!none.enabled && !none.umc && !none.sram && !none.dynamic_boot_config && none.flags.vram_type == 0);
  }
  {
    const Gfx9RasConfig r = gfx9_ras_config(Chip::kVega20, &vbios, &ecc);
    CHECK(r.flags.dgpu_mode && !r.flags.poison_mode);
    CHECK_EQ(r.flags.xcc_mask, 1);
    CHECK_EQ(r.flags.channel_dis_num, 0);
    CHECK_EQ(r.flags.nps_mode, 0);
    CHECK_EQ(r.flags.active_umc_mask, 0);
    CHECK_EQ(r.flags.vram_type, 6);   // AMDGPU_VRAM_TYPE_HBM
    CHECK(r.gecc.umc_ras_supported && !r.gecc.default_ecc_enabled && !r.gecc.ras_forced_on);
  }
  {
    // SRAM ECC only (firmware capability bit 9): RAS on, no UMC RAS; the GECC step with bit 17.
    VbiosFacts sram = vbios;
    sram.firmware_capability = (1u << 9) | (1u << 17);
    amd_atom::AtomEccInfo off;
    const Gfx9RasConfig r = gfx9_ras_config(Chip::kArcturus, &sram, &off);
    CHECK(r.enabled && r.sram && !r.umc && r.dynamic_boot_config && !r.gecc.umc_ras_supported);
    // Bit 17 alone: no ECC, no RAS, no GECC step.
    sram.firmware_capability = 1u << 17;
    const Gfx9RasConfig n = gfx9_ras_config(Chip::kArcturus, &sram, &off);
    CHECK(!n.enabled && !n.dynamic_boot_config);
    // Bit 17 on a chip without RAS: nothing either.
    sram.firmware_capability = (1u << 9) | (1u << 17);
    CHECK(!gfx9_ras_config(Chip::kVega10, &sram, &ecc).dynamic_boot_config);
  }
  {
    // The memory type: HBM2e is HBM too; GDDR6 or an unread table is unknown (0).
    VbiosFacts m = vbios;
    m.memory.type = 0x61;
    CHECK_EQ(gfx9_ras_config(Chip::kVega20, &m, &ecc).flags.vram_type, 6);
    m.memory.type = 0x70;
    CHECK_EQ(gfx9_ras_config(Chip::kVega20, &m, &ecc).flags.vram_type, 0);
    m.memory_present = false;
    m.memory.type = 0x60;
    CHECK_EQ(gfx9_ras_config(Chip::kVega20, &m, &ecc).flags.vram_type, 0);
  }
  for (uint32_t t = 0; t <= static_cast<uint32_t>(TaStart::kNoAnswer); ++t) {
    CHECK(strcmp(ta_start_name(static_cast<TaStart>(t)), "unknown") != 0);
  }
}

struct PspRig {
  PspRig() : psp(gpu, time) {
    gpu.set_segment(amd_fw::Ip::Mp0, 0, 0x16000);
    gpu.set_segment(amd_fw::Ip::Mp0, 1, 0x20000);
    gpu.set_segment(amd_fw::Ip::Mp0, 2, 0x30000);
    gpu.set_segment(amd_fw::Ip::Mp0, 3, 0x38000);
    CHECK(psp.init(psp_version(Chip::kVega20), false) == amd_fw::PspStatus::Ok);
    fake = std::make_unique<FakeAmdFwPsp>(gpu, psp.regs(), false);
    CHECK(psp.ring_create() == amd_fw::PspStatus::Ok);
    CHECK(gpu.allocate(amd_fw::kTaSharedBytes, 4096, amd_fw::Placement::Gtt, &shared));
    // Garbage the TA start must clear before writing its command.
    shared.cpu.fill(0xEE);
  }
  // The INVOKE_CMD commands seen: (session, TA command).
  std::vector<std::pair<uint32_t, uint32_t>> invokes() const {
    std::vector<std::pair<uint32_t, uint32_t>> out;
    for (const FakeAmdFwPsp::Command& c : fake->commands) {
      if (c.id == kInvokeCmd) out.emplace_back(le32(c.body.data()), le32(c.body.data() + 4));
    }
    return out;
  }
  FakeAmdFwGpu gpu;
  FakeDriverTime time;
  amd_fw::AmdFwPsp psp;
  std::unique_ptr<FakeAmdFwPsp> fake;
  amd_fw::GpuBuffer shared;
};

void test_rap() {
  using namespace amd_fw::rap_layout;
  {
    PspRig rig;
    uint32_t seen_method = 0, seen_command = 0;
    bool cleared = true;
    int flushes_seen = 0, invalidates_seen = 0;
    rig.fake->respond = [&](const FakeAmdFwPsp::Command& c, uint8_t*) {
      if (c.id != kInvokeCmd) return;
      flushes_seen = rig.gpu.hdp_flushes;
      invalidates_seen = rig.gpu.hdp_invalidates;
      uint8_t* b = rig.shared.cpu.data();
      seen_command = le32(b + kCommand);
      seen_method = le32(b + kMethod);
      for (uint32_t i = kInput; i < kBytes; ++i) cleared &= b[i] == 0;
      put32(b + kStatus, 1);   // TA_RAP_STATUS__SUCCESS
    };
    const int flushes = rig.gpu.hdp_flushes, invalidates = rig.gpu.hdp_invalidates;
    CHECK(start_loader_ta(rig.psp, rig.gpu, amd_fw::TaImage::Rap, 0x51, rig.shared.cpu) == TaStart::kStarted);
    CHECK_EQ(seen_command, 1);   // TA_CMD_RAP__INITIALIZE
    CHECK_EQ(seen_method, 1);    // validation method A
    CHECK(cleared);
    CHECK(rig.invokes().size() == 1 && rig.invokes()[0].first == 0x51 && rig.invokes()[0].second == 1);
    // The shared buffer was flushed before the PSP ran the command and invalidated after it (AmdFwPsp adds its own around the
    // command buffer).
    CHECK(flushes_seen > flushes);
    CHECK(rig.gpu.hdp_invalidates > invalidates_seen && invalidates_seen >= invalidates);
    CHECK(rig.shared.cpu[kBytes] == 0xEE);   // nothing written past the layout
  }
  {
    // The TA answers a generic failure (2): not started.
    PspRig rig;
    rig.fake->respond = [&](const FakeAmdFwPsp::Command& c, uint8_t*) {
      if (c.id == kInvokeCmd) put32(rig.shared.cpu.data() + kStatus, 2);
    };
    CHECK(start_loader_ta(rig.psp, rig.gpu, amd_fw::TaImage::Rap, 7, rig.shared.cpu) == TaStart::kTaStatus);
  }
  {
    // The TA writes nothing: the cleared status (0) is not success.
    PspRig rig;
    CHECK(start_loader_ta(rig.psp, rig.gpu, amd_fw::TaImage::Rap, 7, rig.shared.cpu) == TaStart::kTaStatus);
  }
  {
    // The PSP answers with a non-zero response status (a warning, 6.4): the TA's success decides.
    PspRig rig;
    rig.fake->response_status = 0x1D;
    rig.fake->respond = [&](const FakeAmdFwPsp::Command& c, uint8_t*) {
      if (c.id == kInvokeCmd) put32(rig.shared.cpu.data() + kStatus, 1);
    };
    CHECK(start_loader_ta(rig.psp, rig.gpu, amd_fw::TaImage::Rap, 7, rig.shared.cpu) == TaStart::kStarted);
  }
  {
    // The PSP never fences: not answered.
    PspRig rig;
    rig.fake->drop_fences = true;
    CHECK(start_loader_ta(rig.psp, rig.gpu, amd_fw::TaImage::Rap, 7, rig.shared.cpu) == TaStart::kPspFailed);
  }
  {
    // A shared buffer shorter than the layout (every size up to it): refused before anything is sent or written.
    PspRig rig;
    for (uint32_t bytes = 0; bytes < kBytes; bytes += 7) {
      CHECK(start_loader_ta(rig.psp, rig.gpu, amd_fw::TaImage::Rap, 7, rig.shared.cpu.first(bytes)) == TaStart::kNoSharedBuffer);
    }
    CHECK(rig.invokes().empty());
    CHECK(rig.shared.cpu[0] == 0xEE);
  }
}

void test_secure_display() {
  using namespace amd_fw::securedisplay_layout;
  {
    PspRig rig;
    uint32_t preset = 0, command = 0;
    rig.fake->respond = [&](const FakeAmdFwPsp::Command& c, uint8_t*) {
      if (c.id != kInvokeCmd) return;
      uint8_t* b = rig.shared.cpu.data();
      command = le32(b + kCommand);
      preset = le32(b + kStatus);
      put32(b + kStatus, 0);
      put32(b + kOutput, 0xAB);
    };
    CHECK(start_loader_ta(rig.psp, rig.gpu, amd_fw::TaImage::SecureDisplay, 0x99, rig.shared.cpu) == TaStart::kStarted);
    CHECK_EQ(command, 1);   // TA_SECUREDISPLAY_COMMAND__QUERY_TA
    CHECK_EQ(preset, 1);    // pre-set to TA_SECUREDISPLAY_STATUS__GENERIC_FAILURE
    CHECK(rig.invokes().size() == 1 && rig.invokes()[0].first == 0x99 && rig.invokes()[0].second == 1);
  }
  {
    // A TA that writes nothing keeps the pre-set failure.
    PspRig rig;
    CHECK(start_loader_ta(rig.psp, rig.gpu, amd_fw::TaImage::SecureDisplay, 1, rig.shared.cpu) == TaStart::kTaStatus);
  }
  {
    // Success without the query answer, and every single-bit flip of 0xAB.
    for (uint32_t bit = 0; bit <= 8; ++bit) {
      PspRig rig;
      const uint32_t answer = bit == 8 ? 0 : (0xABu ^ (1u << bit));
      rig.fake->respond = [&](const FakeAmdFwPsp::Command& c, uint8_t*) {
        if (c.id != kInvokeCmd) return;
        put32(rig.shared.cpu.data() + kStatus, 0);
        put32(rig.shared.cpu.data() + kOutput, answer);
      };
      CHECK(start_loader_ta(rig.psp, rig.gpu, amd_fw::TaImage::SecureDisplay, 1, rig.shared.cpu) == TaStart::kNoAnswer);
    }
  }
  {
    PspRig rig;
    rig.fake->drop_fences = true;
    CHECK(start_loader_ta(rig.psp, rig.gpu, amd_fw::TaImage::SecureDisplay, 1, rig.shared.cpu) == TaStart::kPspFailed);
    CHECK(start_loader_ta(rig.psp, rig.gpu, amd_fw::TaImage::SecureDisplay, 1, rig.shared.cpu.first(kBytes - 1)) ==
          TaStart::kNoSharedBuffer);
  }
}

void test_other_tas() {
  PspRig rig;
  const int flushes = rig.gpu.hdp_flushes;
  CHECK(start_loader_ta(rig.psp, rig.gpu, amd_fw::TaImage::Hdcp, 3, rig.shared.cpu) == TaStart::kStarted);
  CHECK(start_loader_ta(rig.psp, rig.gpu, amd_fw::TaImage::Dtm, 4, rig.shared.cpu) == TaStart::kStarted);
  for (amd_fw::TaImage ta : {amd_fw::TaImage::Ras, amd_fw::TaImage::Xgmi, amd_fw::TaImage::Asd, amd_fw::TaImage::XgmiAux}) {
    CHECK(start_loader_ta(rig.psp, rig.gpu, ta, 5, rig.shared.cpu) == TaStart::kNotHere);
  }
  CHECK(rig.invokes().empty());
  CHECK_EQ(rig.gpu.hdp_flushes, flushes);
  CHECK(rig.shared.cpu[0] == 0xEE);   // untouched
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_ras_config();
  test_rap();
  test_secure_display();
  test_other_tas();
  if (g_failed) {
    printf("AmdGfx9PspTasTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdGfx9PspTasTest: all passed\n");
  return 0;
}
