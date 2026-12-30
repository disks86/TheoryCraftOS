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

// Host test of what the device gives the engine bring-up (AmdGfx9DeviceEngines, docs/Hardware/AMD/Vega.md 18): the GC maxima from
// GB_ADDR_CONFIG and from the discovery table, the GTT arena (alignment, zeroing, exhaustion, the block given back with its last
// piece), bus mastering through the PCI command register (status bits never written back, a device that reads all ones), the microcode
// path up to the PSP (no firmware source, a missing file named, a file that does not parse), the GMC hooks of 7.2 step 5 (the legacy
// VGA release at the place decision D43 derives from DisplayCore's D1VGA_CONTROL on DCE 12, DCN 1.0 and DCN 2.1, a lost device, the
// MMHUB power-gating message through the Raven SMU mailbox, the UMC counter initialisation of Vega 20 and Arcturus against the UMC
// model), the PSP hooks that refuse, the per-chip blocker the device checks before it writes anything, and the GFXOFF setup of 15.5
// / 8.3 (the Raven SMU version read before the files, the kicker RLC image it chooses, the RLC and SMU firmware rules, the control
// handed to the bring-up).
#include <stdio.h>
#include <string.h>
#include <map>
#include <string>
#include <vector>
#include "FakeAmdGfx9Gpu.hpp"
#include "FakeAmdGfx9Umc.hpp"
#include "FakeAmdGfx9Vram.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9DeviceEngines.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9VramAccess.hpp"

using namespace hardware;
using namespace hardware::amd_gfx9;
using amdgfx9test::FakeAmdGfx9Gpu;
using amdgfx9test::FakeAmdGfx9Vram;
using amdgfx9test::TestAllocator;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kMiB = 1ull << 20;

class CommandPci final : public IPciBus {
 public:
  const char* name() const override { return "fake command register"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return 1; }
  bool pci_device(uint32_t, PciDeviceInfo*) const override { return false; }
  uint32_t read32(PciAddress, uint16_t offset) const override { return offset == 0x04 ? (dead ? 0xFFFFFFFFu : command) : 0; }
  void write32(PciAddress, uint16_t offset, uint32_t value) const override {
    writes.push_back(value);
    if (offset == 0x04 && !ignore_writes) command = (command & 0xFFFF0000u) | (value & 0xFFFF);
  }
  uint64_t memory_bar(PciAddress, uint8_t) const override { return 0; }
  uint16_t find_capability(PciAddress, uint8_t) const override { return 0; }
  mutable uint32_t command = 0x02100000u;   // status: capabilities list, a set error bit; command: nothing enabled
  mutable std::vector<uint32_t> writes;
  bool dead = false, ignore_writes = false;
};

class Files final : public driver::IFirmwareSource {
 public:
  bool read(StringView name, ByteBuffer& out) override {
    asked.push_back(std::string(name.data(), name.size()));
    if (any) {
      out.clear();
      return out.append(ConstByteView(junk, sizeof(junk)));
    }
    const auto found = files.find(asked.back());
    if (found == files.end()) return false;
    out.clear();
    return out.append(ConstByteView(found->second.data(), found->second.size()));
  }
  std::map<std::string, std::vector<uint8_t>> files;
  std::vector<std::string> asked;
  bool any = false;                         // every name answers with 64 bytes that parse as nothing
  uint8_t junk[64] = {0xA5, 0xA5, 0xA5, 0xA5};
};

class CountingFlush final : public IGartFlush {
 public:
  bool gart_changed() override { return true; }
};

struct Rig {
  explicit Rig(Chip chip = Chip::kVega10, bool with_files = true)
      : vram(16 * kMiB, 16 * kMiB),
        mmio(gpu.bar, time),
        access(mmio, &vram.aperture, 16 * kMiB),
        gtt(allocator, gart, flush),
        fw(mmio, chip, bases(chip), 16 * kMiB),
        gc(mmio, chip, bases(chip)),
        engines(allocator, time, gtt, fw, gc, with_files ? &files : nullptr, &pci, PciAddress{3, 0, 0}, identity_of(chip),
                external_revision(chip, identity_of(chip).rev_id)) {
    vram.attach_index(gpu.bar);
    vram.logging = false;
    CHECK(gart.attach_vram(access, 0, 0x8000000000ull, kStart, 16 * kMiB) == GmcStatus::kOk);
    CHECK(gtt.init() == GttStatus::kOk);
    fw.attach(nullptr, nullptr, &gtt);
  }
  static Identity identity_of(Chip chip) {
    Identity id;
    id.chip = chip;
    switch (chip) {   // a device ID of 1.1 for each chip (DisplayCore identifies the display by family, revision and ID)
      case Chip::kVega10: id.device = 0x687F; break;
      case Chip::kVega12: id.device = 0x69A0; break;
      case Chip::kVega20: id.device = 0x66AF; break;
      case Chip::kRaven: case Chip::kRaven2: id.device = 0x15DD; break;
      case Chip::kPicasso: id.device = 0x15D8; break;
      case Chip::kRenoir: id.device = 0x1636; break;
      case Chip::kGreenSardine: id.device = 0x1638; break;
      case Chip::kArcturus: id.device = 0x738C; break;
      case Chip::kAldebaran: id.device = 0x740C; break;
    }
    if (chip == Chip::kRaven2) id.rev_id = 8;
    return id;
  }
  static constexpr uint64_t kStart = 0x0000FF0000000000ull;
  FakeAmdGfx9Gpu gpu;
  drivertest::FakeDriverTime time;
  FakeAmdGfx9Vram vram;
  TestAllocator allocator;
  amd_core::AmdCoreMmio mmio;
  AmdGfx9VramAccess access;
  AmdGfx9Gart gart;
  CountingFlush flush;
  AmdGfx9Gtt gtt;
  AmdGfx9FwDevice fw;
  AmdGfx9Gc gc;
  CommandPci pci;
  Files files;
  AmdGfx9DeviceEngines engines;
};

void test_gc_config() {
  // Vega 10's GB_ADDR_CONFIG (the golden value the registration test reads): 4 SEs, 4 RBs per SE.
  const uint32_t value = 0x2A114042u;
  const GbAddrConfigFields f = decode_gb_addr_config(value);
  GcConfig c = gc_config_for(Chip::kVega10, value, nullptr);
  CHECK_EQ(c.shader_engines, f.shader_engines);
  CHECK_EQ(c.shader_engines, 4);
  CHECK_EQ(c.rb_per_se, f.rbs_per_se);
  CHECK_EQ(c.sh_per_se, 1);
  CHECK_EQ(c.cu_per_sh, 16);
  // Arcturus has no graphics pipe: no RBs.
  c = gc_config_for(Chip::kArcturus, value, nullptr);
  CHECK_EQ(c.rb_per_se, 0);
  // The discovery table's GC info where it has one (Renoir), the CU count clamped to the 11.8 maximum.
  amd_core::GcInfo gc;
  gc.present = true;
  gc.num_se = 1;
  gc.num_sa_per_se = 1;
  gc.max_cu_per_sa = 20;
  gc.num_rb_per_se = 2;
  c = gc_config_for(Chip::kRenoir, value, &gc);
  CHECK_EQ(c.shader_engines, 1);
  CHECK_EQ(c.cu_per_sh, 16);
  CHECK_EQ(c.rb_per_se, 2);
  // An empty discovery entry falls back to the register.
  gc.num_sa_per_se = 0;
  c = gc_config_for(Chip::kRenoir, value, &gc);
  CHECK_EQ(c.shader_engines, f.shader_engines);
}

void test_arena() {
  Rig rig;
  BringUpBuffer a, b, c, big;
  CHECK(rig.engines.allocate(100, 4096, &a));
  CHECK(a.valid() && a.words.size() == 1024);
  CHECK_EQ(a.gpu_address & 0xFFF, 0);
  CHECK_EQ(rig.gtt.live(), 1);
  a.words[5] = 0x12345678;
  CHECK(rig.engines.allocate(64 * 1024, 64 * 1024, &b));
  CHECK_EQ(b.gpu_address & 0xFFFF, 0);
  CHECK(b.gpu_address > a.gpu_address);
  CHECK_EQ(b.bus_address - a.bus_address, b.gpu_address - a.gpu_address);   // one contiguous block
  CHECK_EQ(rig.gtt.live(), 1);                                               // still one GTT slot
  for (uint32_t w : b.words) CHECK_EQ(w, 0);
  CHECK(!rig.engines.allocate(5 * kMiB, 4096, &big));                         // larger than the arena
  CHECK(!big.valid());
  CHECK(!rig.engines.allocate(4096, 3, &big));                                // not a power of two
  CHECK(!rig.engines.allocate(0, 4096, &big));
  // Fill the rest, then one more fails.
  CHECK(rig.engines.allocate(4 * kMiB - 128 * 1024, 4096, &c));
  CHECK(!rig.engines.allocate(64 * 1024, 4096, &big));
  rig.engines.release(a);
  CHECK(!a.valid());
  CHECK_EQ(rig.gtt.live(), 1);
  rig.engines.release(b);
  rig.engines.release(c);
  CHECK_EQ(rig.gtt.live(), 0);   // the block goes back with its last piece
  rig.engines.release(c);        // ignored
  CHECK(rig.engines.allocate(100, 4096, &a));
  CHECK_EQ(a.words[5], 0);       // a fresh, zeroed block
  rig.engines.release(a);
}

void test_bus_mastering() {
  Rig rig;
  CHECK(rig.engines.enable_bus_mastering());
  CHECK_EQ(rig.pci.writes.size(), 1);
  CHECK_EQ(rig.pci.writes[0], 0x0006u);           // memory space and bus master; the status half written as 0 (nothing cleared)
  CHECK_EQ(rig.pci.command & 0xFFFF0000u, 0x02100000u);
  CHECK(rig.engines.enable_bus_mastering());      // already on: no write
  CHECK_EQ(rig.pci.writes.size(), 1);
  rig.pci.command = 0x02100000u;
  rig.pci.ignore_writes = true;
  CHECK(!rig.engines.enable_bus_mastering());     // the bit did not stick
  rig.pci.dead = true;
  CHECK(!rig.engines.enable_bus_mastering());     // off the bus
}

// 15.6: the reset messages need what the bring-up started; without it they refuse and write nothing.
void test_reset_firmware() {
  for (Chip chip : {Chip::kVega10, Chip::kVega20, Chip::kArcturus}) {
    Rig rig(chip);
    rig.gpu.bar.clear_log();
    CHECK(!rig.engines.psp_mode1_reset());   // no PSP: the microcode was never loaded
    CHECK(!rig.engines.smu_mode2_reset());   // a discrete chip has no APU SMU
    rig.engines.set_in_reset(true);
    rig.engines.set_in_reset(false);
    CHECK_EQ(rig.gpu.bar.write_count(), 0);
  }
}

void test_microcode_and_hooks() {
  {
    Rig rig(Chip::kVega10, false);
    MicrocodeState m;
    CHECK(!rig.engines.load_microcode(false, &m));
    CHECK(rig.engines.microcode_error() == MicrocodeError::kNoFirmwareSource);
    CHECK(strcmp(rig.engines.blocker(), "no firmware source") == 0);
  }
  {
    Rig rig;
    MicrocodeState m;
    CHECK(!rig.engines.load_microcode(false, &m));
    CHECK(rig.engines.microcode_error() == MicrocodeError::kMissingFile);
    CHECK(rig.engines.missing_file() == Firmware::kPfp);
    CHECK(!rig.files.asked.empty() && rig.files.asked[0] == "amdgpu/vega10_pfp.bin");
    CHECK(m.rlc == nullptr && m.mec == nullptr);   // nothing handed out
    CHECK(!rig.engines.psp_loaded());
    CHECK_EQ(rig.gtt.live(), 0);
  }
  {
    // Every file there but none parses: the first one named is reported bad, nothing allocated.
    Rig rig;
    const char* names[] = {"pfp", "me", "ce", "mec", "mec2", "rlc", "sdma", "sdma1", "smc", "cap", "sos", "asd", "ta"};
    for (const char* n : names) rig.files.files[std::string("amdgpu/vega10_") + n + ".bin"] = std::vector<uint8_t>(64, 0xA5);
    MicrocodeState m;
    CHECK(!rig.engines.load_microcode(false, &m));
    CHECK(rig.engines.microcode_error() == MicrocodeError::kBadFile);
    CHECK_EQ(rig.gtt.live(), 0);
    // Truncated to nothing: the same file is then missing.
    rig.files.files.clear();
    CHECK(!rig.engines.load_microcode(false, &m));
    CHECK(rig.engines.microcode_error() == MicrocodeError::kMissingFile);
    rig.engines.unload_microcode(false);   // nothing loaded: harmless
  }
  {
    Rig rig;
    CHECK(!rig.engines.psp_program_register(1, 2));
    CHECK(rig.engines.train_memory() == amd_fw::PspStatus::NotSupported);
    CHECK(!rig.engines.prepare_mp1_for_unload());
    CHECK(!rig.engines.ta_started(amd_fw::TaImage::Ras, 1, amd_fw::GpuBuffer()));
    CHECK(&rig.engines.gmc_platform() == static_cast<IGmcPlatform*>(&rig.engines));
    // Vega 10: display, no APU SMU, no RAS: nothing keeps the bring-up from starting once the firmware is there.
    CHECK(rig.engines.blocker() == nullptr);
    CHECK(rig.engines.sdma_power() == nullptr && rig.engines.gfxoff() == nullptr);
    CHECK(!rig.engines.request_mmhub_power_gating());   // never asked on Vega 10 (7.2 step 5.3); no SMU here to carry it
    CHECK(!rig.engines.umc_init());                     // no UMC RAS on Vega 10 (9.8); never asked (ChipInfo::ras)
  }
  {
    Rig rig(Chip::kArcturus);
    CHECK(rig.engines.blocker() == nullptr);            // no display, RAS through the UMC init
  }
  for (Chip chip : {Chip::kVega20, Chip::kArcturus}) {
    // FirmwarePspSmu.md 7.2 step 10: PrepareMp1ForUnload to the running PMFW (MP1 C2PMSG_66 / 90 / 82 of segment 0x16000), answered.
    Rig rig(chip);
    constexpr uint64_t kMessage = 4 * (0x16000ull + 0x282), kResponse = 4 * (0x16000ull + 0x29A);
    std::vector<uint32_t> messages;
    rig.gpu.bar.define(kResponse).reset_value(1);
    rig.gpu.bar.define(kMessage).on_write([&](uint64_t v) {
      messages.push_back(static_cast<uint32_t>(v));
      rig.gpu.bar.poke(kResponse, 1);
    });
    CHECK(rig.engines.prepare_mp1_for_unload());
    CHECK(messages.size() == 1 && messages[0] == (chip == Chip::kVega20 ? 0x40u : 0x2Cu));
    // The TA hook without a started PSP: refused, nothing sent.
    CHECK(!rig.engines.ta_started(amd_fw::TaImage::Rap, 1, amd_fw::GpuBuffer()));
    CHECK(rig.engines.ta_result(amd_fw::TaImage::Rap) == TaStart::kNotHere);
    CHECK(rig.engines.tas_started() == 0);
    CHECK(rig.engines.ras_ta() == nullptr);
    CHECK(!rig.engines.ras_ta_result().tried);
  }
  {
    Rig rig(Chip::kAldebaran);
    CHECK(rig.engines.blocker() != nullptr);
    if (psp_supported(Chip::kAldebaran)) CHECK(strcmp(rig.engines.blocker(), "no MMHUB 1.7 registers (G-MMHUB17)") == 0);
  }
  {
    Rig rig(Chip::kRenoir);
    CHECK(strcmp(rig.engines.blocker(), "PSP not supported") == 0);   // G-PSP1200
  }
  for (Chip chip : {Chip::kRaven, Chip::kPicasso, Chip::kRaven2}) {
    Rig rig(chip);
    CHECK(rig.engines.blocker() == nullptr);            // the SMU mailbox resolved from the MP1 segment
    CHECK(rig.engines.sdma_power() == &rig.engines.apu_smu());
    CHECK(rig.engines.gfxoff() == &rig.engines.apu_smu());
  }
}

// 7.2 step 5.2 (decision D43): VGA_HDP_CONTROL and VGA_RENDER_CONTROL 2 and 12 dwords below DisplayCore's D1VGA_CONTROL, which DCE 12,
// DCN 1.0 and DCN 2.1 all place at DCE / DMU segment 1 (0xC0) + 0x0C: bytes 0x328 and 0x300, the legacy layout.
void test_legacy_vga() {
  for (Chip chip : {Chip::kVega10, Chip::kVega12, Chip::kVega20, Chip::kRaven, Chip::kPicasso, Chip::kRaven2, Chip::kRenoir,
                    Chip::kGreenSardine}) {
    Rig rig(chip);
    LegacyVgaRegisters at;
    const Identity id = Rig::identity_of(chip);
    CHECK(legacy_vga_registers(rig.gpu.bar, id, external_revision(chip, id.rev_id), &at));
    CHECK_EQ(at.hdp_control, 0x328);
    CHECK_EQ(at.render_control, 0x300);
    rig.gpu.bar.poke(0x328, 0x00010100u);   // VGA_SOFT_RESET and VGA_RBBM_LOCK_DISABLE kept, memory still enabled
    rig.gpu.bar.poke(0x300, 0x01030005u);   // VSTATUS_CNTL 3, the blink and lock fields kept
    rig.gpu.bar.clear_log();
    CHECK(rig.engines.release_legacy_vga());
    CHECK(rig.engines.vga_status() == VgaReleaseStatus::kOk);
    CHECK_EQ(rig.gpu.bar.peek(0x328), 0x00010110u);
    CHECK_EQ(rig.gpu.bar.peek(0x300), 0x01000005u);
    const std::vector<uint64_t> hdp = rig.gpu.bar.writes_to(0x328);
    const std::vector<uint64_t> render = rig.gpu.bar.writes_to(0x300);
    CHECK(hdp.size() == 1 && render.size() == 1);
    // Already released: read only, nothing written.
    rig.gpu.bar.clear_log();
    CHECK(rig.engines.release_legacy_vga());
    CHECK_EQ(rig.gpu.bar.write_count(), 0);
  }
  {
    // A device that fell off the bus: VGA_HDP_CONTROL reads all ones and nothing is written.
    Rig rig(Chip::kVega10);
    rig.gpu.bar.poke(0x328, 0xFFFFFFFFu);
    rig.gpu.bar.clear_log();
    CHECK(!rig.engines.release_legacy_vga());
    CHECK(rig.engines.vga_status() == VgaReleaseStatus::kDeviceLost);
    CHECK_EQ(rig.gpu.bar.write_count(), 0);
    // VGA_RENDER_CONTROL all ones after the first write: the second is not made.
    rig.gpu.bar.poke(0x328, 0);
    rig.gpu.bar.poke(0x300, 0xFFFFFFFFu);
    rig.gpu.bar.clear_log();
    CHECK(!rig.engines.release_legacy_vga());
    CHECK(rig.gpu.bar.writes_to(0x300).empty());
  }
  {
    // No display: nothing to do, success.
    Rig rig(Chip::kArcturus);
    LegacyVgaRegisters at;
    CHECK(!legacy_vga_registers(rig.gpu.bar, Rig::identity_of(Chip::kArcturus), external_revision(Chip::kArcturus, 0), &at));
    rig.gpu.bar.clear_log();
    CHECK(rig.engines.release_legacy_vga());
    CHECK(rig.engines.vga_status() == VgaReleaseStatus::kNoDisplay);
    CHECK_EQ(rig.gpu.bar.write_count(), 0);
  }
  {
    // A display DisplayCore does not identify as the chip's (a Vega 20 identity, DCE 12.1, with Vega 10's external revision, which
    // DisplayCore reads as DCE 12.0): refused, nothing written, and the device would not start (blocker).
    Rig rig(Chip::kVega20);
    LegacyVgaRegisters at;
    CHECK(!legacy_vga_registers(rig.gpu.bar, Rig::identity_of(Chip::kVega20), external_revision(Chip::kVega10, 0), &at));
    CHECK(release_legacy_vga(rig.gpu.bar, Rig::identity_of(Chip::kVega20), external_revision(Chip::kVega10, 0)) ==
          VgaReleaseStatus::kUnknownDisplay);
    CHECK_EQ(rig.gpu.bar.write_count(), 0);
  }
}

// 7.2 step 5.3 on Raven: PowerGateMmHub (0x35) through the powerplay mailbox at MP1 0x16000 + C2PMSG_66 / 82 / 90.
void test_mmhub_power_gating() {
  Rig rig(Chip::kRaven);
  const uint64_t message = 4 * (0x16000 + 0x282), response = 4 * (0x16000 + 0x29A), argument = 4 * (0x16000 + 0x292);
  rig.gpu.bar.define(response).reset_value(1);
  rig.gpu.bar.define(message).on_write([&](uint64_t) { rig.gpu.bar.poke(response, 1); });
  rig.gpu.bar.clear_log();
  CHECK(rig.engines.request_mmhub_power_gating());
  const std::vector<uint64_t> sent = rig.gpu.bar.writes_to(message);
  CHECK(sent.size() == 1 && sent[0] == 0x35);
  CHECK_EQ(rig.gpu.bar.peek(argument), 0);
  // The SMU refuses: the GMC init stops (kPlatformFailed).
  rig.gpu.bar.define(message).on_write([&](uint64_t) { rig.gpu.bar.poke(response, 0xFF); });
  CHECK(!rig.engines.request_mmhub_power_gating());
  CHECK(rig.engines.apu_smu().last_error() == ApuSmuStatus::kSmuFailed);
}

bool asked_for(const Files& files, const char* name) {
  for (const std::string& n : files.asked) {
    if (n == name) return true;
  }
  return false;
}

// 15.5, 8.3, FirmwarePspSmu.md 7.6 step 4.
void test_gfxoff_setup() {
  CpVersions good;
  good.rlc = 531;
  good.rlc_feature = 1;
  good.rlc_v2_1 = true;
  CpVersions old = good;
  old.rlc = 530;
  CpVersions v20 = good;
  v20.rlc_v2_1 = false;
  const Identity raven = Rig::identity_of(Chip::kRaven);
  CHECK(gfxoff_firmware_ok(raven, good, 0x1E45));
  CHECK(!gfxoff_firmware_ok(raven, good, 0x1E44));        // Raven 1 below SMU firmware 0x1E45
  CHECK(!gfxoff_firmware_ok(raven, old, 0x41E2A));        // RLC 530 on a part that is not a kicker
  CHECK(gfxoff_firmware_ok(raven, old, 0x41E2B));         // kicker: the RLC version rule does not apply
  CHECK(!gfxoff_firmware_ok(raven, v20, 0x41E2B));        // RLC header v2.0
  CpVersions feature0 = good;
  feature0.rlc_feature = 0;
  CHECK(!gfxoff_firmware_ok(raven, feature0, 0x41E2B));
  CHECK(gfxoff_firmware_ok(Rig::identity_of(Chip::kPicasso), CpVersions(), 0));   // the RLC and SMU rules are Raven 1's
  CHECK(gfxoff_firmware_ok(Rig::identity_of(Chip::kRaven2), CpVersions(), 0));
  CHECK(gfxoff_firmware_ok(Rig::identity_of(Chip::kRenoir), CpVersions(), 0));
  for (Chip chip : {Chip::kVega10, Chip::kVega12, Chip::kVega20, Chip::kArcturus, Chip::kAldebaran}) {
    CHECK(!gfxoff_firmware_ok(Rig::identity_of(chip), good, 0x41E2B));   // 15.5: no driver GFXOFF on the discrete chips
  }
  {
    // Discrete: no control (Vega 12's SMU-side GFXOFF waits for the discrete SMU start).
    for (Chip chip : {Chip::kVega10, Chip::kVega12, Chip::kVega20, Chip::kArcturus}) {
      Rig rig(chip);
      MicrocodeState m;
      m.versions = good;
      const GfxoffSetup setup = rig.engines.gfxoff_setup(m);
      CHECK(setup.control == nullptr && !setup.enabled);
    }
  }
  // Raven: GetSmuVersion before any file, the kicker RLC image chosen by it, then the setup with the loaded versions.
  const uint64_t message = 4 * (0x16000 + 0x282), response = 4 * (0x16000 + 0x29A), argument = 4 * (0x16000 + 0x292);
  for (const uint32_t raw : {0x041E2B00u, 0x041E2A00u, 0x001E4400u}) {
    Rig rig(Chip::kRaven);
    rig.gpu.bar.define(response).reset_value(1);
    rig.gpu.bar.define(message).on_write([&, raw](uint64_t v) {
      if (v == 0x02) rig.gpu.bar.poke(argument, raw);
      rig.gpu.bar.poke(response, 1);
    });
    rig.files.any = true;
    MicrocodeState m;
    CHECK(!rig.engines.load_microcode(false, &m));
    CHECK(rig.engines.microcode_error() == MicrocodeError::kBadFile);   // the junk files: the SMU version was read first
    const std::vector<uint64_t> sent = rig.gpu.bar.writes_to(message);
    CHECK(!sent.empty() && sent[0] == 0x02);
    CHECK_EQ(rig.engines.smu_firmware(), raw >> 8);
    const bool kicker = (raw >> 8) >= 0x41E2B;
    CHECK(asked_for(rig.files, "amdgpu/raven_kicker_rlc.bin") == kicker);
    CHECK(asked_for(rig.files, "amdgpu/raven_rlc.bin") == !kicker);
    m.versions = old;
    GfxoffSetup setup = rig.engines.gfxoff_setup(m);
    CHECK(setup.control == &rig.engines.apu_smu());
    CHECK(setup.enabled == kicker);                      // RLC 530: only a kicker part may use GFXOFF
    CHECK(rig.engines.apu_smu().gfxoff_permitted() == kicker);
    m.versions = good;
    setup = rig.engines.gfxoff_setup(m);
    CHECK(setup.enabled == ((raw >> 8) >= kRavenGfxoffMinSmuFirmware));
    // A second load does not ask the SMU again.
    const size_t before = rig.gpu.bar.writes_to(message).size();
    CHECK(!rig.engines.load_microcode(false, &m));
    CHECK_EQ(rig.gpu.bar.writes_to(message).size(), before);
  }
  {
    // The SMU refuses GetSmuVersion: nothing is read, the load stops (the RLC image cannot be chosen).
    Rig rig(Chip::kRaven);
    rig.gpu.bar.define(response).reset_value(1);
    rig.gpu.bar.define(message).on_write([&](uint64_t) { rig.gpu.bar.poke(response, 0xFF); });
    rig.files.any = true;
    MicrocodeState m;
    CHECK(!rig.engines.load_microcode(false, &m));
    CHECK(rig.engines.microcode_error() == MicrocodeError::kSmuVersion);
    CHECK(rig.files.asked.empty());
    CHECK(strcmp(microcode_error_name(MicrocodeError::kSmuVersion), "SMU version not read") == 0);
  }
  {
    // Picasso and Raven2 read the version too, but neither rule applies to them; Renoir reads none (no kicker image).
    for (Chip chip : {Chip::kPicasso, Chip::kRaven2}) {
      Rig rig(chip);
      rig.gpu.bar.define(response).reset_value(1);
      rig.gpu.bar.define(message).on_write([&](uint64_t v) {
        if (v == 0x02) rig.gpu.bar.poke(argument, 0x00010000);
        rig.gpu.bar.poke(response, 1);
      });
      rig.files.any = true;
      MicrocodeState m;
      CHECK(!rig.engines.load_microcode(false, &m));
      CHECK_EQ(rig.engines.smu_firmware(), 0x100);
      m.versions = CpVersions();
      const GfxoffSetup setup = rig.engines.gfxoff_setup(m);
      CHECK(setup.control == &rig.engines.apu_smu() && setup.enabled);
    }
  }
}

// 7.2 step 5.7 / 9.8: the counters of every channel, both chip selects, written 0.
void test_umc_init() {
  for (Chip chip : {Chip::kVega20, Chip::kArcturus}) {
    Rig rig(chip);
    amdgfx9test::FakeAmdGfx9Umc umc(rig.gpu.bar);
    const UmcGeometry g = *umc_geometry(chip);
    for (uint32_t u = 0; u < g.umcs; ++u) {
      for (uint32_t c = 0; c < g.channels; ++c) umc.add_channel(*umc_channel_dword(chip, u, c), g.ecc_cnt_sel, g.ecc_cnt);
    }
    for (uint32_t u = 0; u < g.umcs; ++u) {
      for (uint32_t c = 0; c < g.channels; ++c) umc.set_counter(*umc_channel_dword(chip, u, c), c & 1, 0x10 + u);
    }
    CHECK(rig.engines.umc_init());
    for (uint32_t u = 0; u < g.umcs; ++u) {
      for (uint32_t c = 0; c < g.channels; ++c) {
        const uint32_t base = *umc_channel_dword(chip, u, c);
        CHECK_EQ(umc.counter(base, 0), 0);
        CHECK_EQ(umc.counter(base, 1), 0);
        CHECK(umc.writes_to(4 * (base + g.ecc_cnt)) == (std::vector<uint32_t>{0, 0}));
      }
    }
  }
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_gc_config();
  test_arena();
  test_bus_mastering();
  test_reset_firmware();
  test_microcode_and_hooks();
  test_legacy_vga();
  test_mmhub_power_gating();
  test_umc_init();
  test_gfxoff_setup();
  if (g_failed) {
    printf("AmdGfx9DeviceEnginesTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdGfx9DeviceEnginesTest: all passed\n");
  return 0;
}
