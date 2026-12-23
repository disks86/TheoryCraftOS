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

// Host test of the amdgpu core's reset rules (AmdgpuCore.md 7.4, 7.5, 15.3, 15.4): every row of the reset-method table and the forced
// methods, the Vega 20 BACO rule, the reset magic, the reset-before-init and POST decisions with the Fiji SMC rule (short and
// bit-flipped images), and the MODE1 sequence's order and failure paths against a model platform and register BAR.
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeAmdCoreDevice.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreReset.hpp"

using namespace hardware::amd_core;
using amdcoretest::FakeAmdCoreDevice;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

ResetMethod method(SocClass soc, IpVersion mp1, bool apu = false, bool baco = false) {
  ResetMethodInputs in;
  in.soc = soc;
  in.mp1 = mp1;
  in.apu = apu;
  in.baco_supported = baco;
  return select_reset_method(in);
}

void test_soc_class() {
  CHECK(soc_class(Family::kSi, IpVersion{6, 0, 0}) == SocClass::kLegacy);
  CHECK(soc_class(Family::kVi, IpVersion{8, 0, 0}) == SocClass::kLegacy);
  CHECK(soc_class(Family::kAi, IpVersion{9, 4, 1}) == SocClass::kSoc15);
  CHECK(soc_class(Family::kNv, IpVersion{10, 3, 0}) == SocClass::kNv);
  CHECK(soc_class(Family::kGc11_0_0, IpVersion{11, 0, 0}) == SocClass::kSoc21);
  CHECK(soc_class(Family::kGc12_0_0, IpVersion{12, 0, 1}) == SocClass::kSoc24);
  CHECK(soc_class(Family::kUnknown, IpVersion{13, 0, 0}) == SocClass::kUnknown);
}

void test_method_table() {
  // SOC15.
  for (IpVersion v : {IpVersion{10, 0, 0}, IpVersion{10, 0, 1}, IpVersion{12, 0, 0}, IpVersion{12, 0, 1}}) {
    CHECK(method(SocClass::kSoc15, v, true, true) == ResetMethod::kMode2);
  }
  CHECK(method(SocClass::kSoc15, IpVersion{9, 0, 0}, false, true) == ResetMethod::kBaco);
  CHECK(method(SocClass::kSoc15, IpVersion{9, 0, 0}, false, false) == ResetMethod::kMode1);
  CHECK(method(SocClass::kSoc15, IpVersion{11, 0, 2}, false, true) == ResetMethod::kBaco);
  CHECK(method(SocClass::kSoc15, IpVersion{11, 0, 2}, false, false) == ResetMethod::kMode1);
  ResetMethodInputs in;
  in.soc = SocClass::kSoc15;
  in.mp1 = IpVersion{13, 0, 2};
  CHECK(select_reset_method(in) == ResetMethod::kMode1);
  in.hub_on_cpu_xgmi = true;
  CHECK(select_reset_method(in) == ResetMethod::kMode2);
  for (IpVersion v : {IpVersion{13, 0, 6}, IpVersion{13, 0, 12}, IpVersion{13, 0, 14}}) {
    ResetMethodInputs l;
    l.soc = SocClass::kSoc15;
    l.mp1 = v;
    CHECK(select_reset_method(l) == ResetMethod::kMode1);
    l.apu = true;
    CHECK(select_reset_method(l) == ResetMethod::kMode2);
    l.apu = false;
    l.gpu_recovery_option = 4;
    CHECK(select_reset_method(l) == ResetMethod::kMode2);
    l.gpu_recovery_option = 5;
    CHECK(select_reset_method(l) == ResetMethod::kMode2);
    l.gpu_recovery_option = 1;
    CHECK(select_reset_method(l) == ResetMethod::kMode1);
    l.pcie_link_reset_in_progress = true;
    CHECK(select_reset_method(l) == ResetMethod::kLink);
  }
  CHECK(method(SocClass::kSoc15, IpVersion{13, 0, 4}, false, true) == ResetMethod::kMode1);
  // NV.
  for (IpVersion v : {IpVersion{11, 5, 0}, IpVersion{11, 5, 2}, IpVersion{13, 0, 1}, IpVersion{13, 0, 3}, IpVersion{13, 0, 5}, IpVersion{13, 0, 8}}) {
    CHECK(method(SocClass::kNv, v, true, true) == ResetMethod::kMode2);
  }
  for (IpVersion v : {IpVersion{11, 0, 7}, IpVersion{11, 0, 11}, IpVersion{11, 0, 12}, IpVersion{11, 0, 13}}) {
    CHECK(method(SocClass::kNv, v, false, true) == ResetMethod::kMode1);
  }
  CHECK(method(SocClass::kNv, IpVersion{11, 0, 0}, false, true) == ResetMethod::kBaco);
  CHECK(method(SocClass::kNv, IpVersion{11, 0, 0}, false, false) == ResetMethod::kMode1);
  // SOC21.
  for (IpVersion v : {IpVersion{13, 0, 0}, IpVersion{13, 0, 7}, IpVersion{13, 0, 10}}) {
    CHECK(method(SocClass::kSoc21, v, false, true) == ResetMethod::kMode1);
  }
  for (IpVersion v : {IpVersion{13, 0, 4}, IpVersion{13, 0, 11}, IpVersion{14, 0, 0}, IpVersion{14, 0, 1}, IpVersion{14, 0, 4},
                      IpVersion{14, 0, 5}, IpVersion{15, 0, 0}, IpVersion{15, 0, 5}, IpVersion{15, 0, 9}}) {
    CHECK(method(SocClass::kSoc21, v, true, true) == ResetMethod::kMode2);
  }
  CHECK(method(SocClass::kSoc21, IpVersion{13, 0, 9}, false, true) == ResetMethod::kBaco);
  CHECK(method(SocClass::kSoc21, IpVersion{13, 0, 9}, false, false) == ResetMethod::kMode1);
  // SOC24.
  CHECK(method(SocClass::kSoc24, IpVersion{14, 0, 2}, false, true) == ResetMethod::kMode1);
  CHECK(method(SocClass::kSoc24, IpVersion{14, 0, 3}, false, true) == ResetMethod::kMode1);
  CHECK(method(SocClass::kSoc24, IpVersion{14, 0, 6}, false, true) == ResetMethod::kBaco);
  CHECK(method(SocClass::kSoc24, IpVersion{14, 0, 6}, false, false) == ResetMethod::kMode1);
  // Variant and sub-revision do not matter.
  CHECK(method(SocClass::kSoc21, IpVersion{13, 0, 4, 1, 1}, true, false) == ResetMethod::kMode2);
  // Legacy families.
  CHECK(method(SocClass::kLegacy, IpVersion{}, false, true) == ResetMethod::kLegacy);
}

void test_forced() {
  ResetMethodInputs in;
  in.soc = SocClass::kNv;
  in.mp1 = IpVersion{11, 0, 0};
  in.baco_supported = true;
  in.forced = ResetMethod::kMode2;
  CHECK(select_reset_method(in) == ResetMethod::kMode2);
  in.forced = ResetMethod::kPci;
  CHECK(select_reset_method(in) == ResetMethod::kPci);
  in.forced = ResetMethod::kLink;   // not forceable: default
  CHECK(select_reset_method(in) == ResetMethod::kBaco);
  in.soc = SocClass::kSoc21;
  in.mp1 = IpVersion{13, 0, 0};
  in.forced = ResetMethod::kPci;    // PCI only on SOC15 and NV
  CHECK(select_reset_method(in) == ResetMethod::kMode1);
  in.forced = ResetMethod::kBaco;
  CHECK(select_reset_method(in) == ResetMethod::kBaco);
  in.soc = SocClass::kSoc15;
  in.mp1 = IpVersion{9, 0, 0};
  in.forced = ResetMethod::kPci;
  CHECK(select_reset_method(in) == ResetMethod::kPci);
  in.hub_on_cpu_xgmi = true;        // any forced method becomes MODE2
  CHECK(select_reset_method(in) == ResetMethod::kMode2);
  in.forced = ResetMethod::kLegacy;
  CHECK(select_reset_method(in) == ResetMethod::kMode2);
  in.forced = Optional<ResetMethod>();
  CHECK(select_reset_method(in) == ResetMethod::kBaco);
  CHECK(vega20_baco_supported(0x80067, false, 0));
  CHECK(!vega20_baco_supported(0x80066, false, 0));
  CHECK(!vega20_baco_supported(0x90000, true, 0x283400));
  CHECK(vega20_baco_supported(0x90000, true, 0x283401));
  CHECK(vega20_baco_supported(0x90000, false, 0x100000));
  CHECK(reset_method_name(ResetMethod::kBaco)[0] == 'b');
}

void test_magic() {
  std::vector<uint8_t> gart(4096);
  for (size_t i = 0; i < gart.size(); ++i) gart[i] = static_cast<uint8_t>(i * 7);
  ResetMagic magic;
  CHECK(!magic.matches(ConstByteView(gart.data(), gart.size())));   // never recorded
  CHECK(!magic.record(ConstByteView(gart.data(), 63)));
  CHECK(!magic.recorded());
  CHECK(magic.record(ConstByteView(gart.data(), gart.size())));
  CHECK(magic.matches(ConstByteView(gart.data(), gart.size())));
  CHECK(!magic.matches(ConstByteView(gart.data(), 32)));
  CHECK(!vram_lost_after_reset(ResetMethod::kMode2, magic, ConstByteView(gart.data(), gart.size())));
  CHECK(!vram_lost_after_reset(ResetMethod::kPci, magic, ConstByteView(gart.data(), gart.size())));
  for (ResetMethod m : {ResetMethod::kLegacy, ResetMethod::kLink, ResetMethod::kBaco, ResetMethod::kMode1}) {
    CHECK(vram_lost_after_reset(m, magic, ConstByteView(gart.data(), gart.size())));
  }
  // Byte 64 does not take part; every byte of the first 64 does.
  gart[64] ^= 1;
  CHECK(!vram_lost_after_reset(ResetMethod::kMode2, magic, ConstByteView(gart.data(), gart.size())));
  for (size_t i = 0; i < 64; ++i) {
    gart[i] ^= 0x80;
    CHECK(vram_lost_after_reset(ResetMethod::kMode2, magic, ConstByteView(gart.data(), gart.size())));
    gart[i] ^= 0x80;
  }
}

void test_reset_on_init() {
  ResetOnInitInputs in;
  for (SocClass soc : {SocClass::kNv, SocClass::kSoc21, SocClass::kSoc24}) {
    in = ResetOnInitInputs{};
    in.soc = soc;
    CHECK(!need_reset_on_init(in));
    in.psp_sign_of_life = 1;
    CHECK(need_reset_on_init(in));
    in.apu = true;
    CHECK(!need_reset_on_init(in));
  }
  in = ResetOnInitInputs{};
  in.soc = SocClass::kSoc15;
  in.psp_sign_of_life = 0x12;
  CHECK(!need_reset_on_init(in));   // bare metal dGPU with the PSP running: no
  in.passed_through = true;
  CHECK(need_reset_on_init(in));
  in.apu = true;
  CHECK(!need_reset_on_init(in));
  in.mc_needs_reset = true;
  CHECK(need_reset_on_init(in));
  in = ResetOnInitInputs{};
  in.soc = SocClass::kSoc15;
  in.psp_tos_reload_needed = true;
  CHECK(need_reset_on_init(in));
  in = ResetOnInitInputs{};
  in.soc = SocClass::kLegacy;
  in.psp_sign_of_life = 1;
  CHECK(!need_reset_on_init(in));
  CHECK(kMp0C2pmsg81 == 0x91);
}

void test_post() {
  std::vector<uint8_t> smc(70 * 4, 0);
  auto set_version = [&](uint32_t v) {
    for (int i = 0; i < 4; ++i) smc[69 * 4 + i] = static_cast<uint8_t>(v >> (8 * i));
  };
  set_version(0x00160E00);
  ConstByteView image(smc.data(), smc.size());
  CHECK(!fiji_smc_forces_post(&image));
  set_version(0x00160DFF);
  CHECK(fiji_smc_forces_post(&image));
  CHECK(fiji_smc_forces_post(nullptr));
  for (size_t n = 0; n < smc.size(); ++n) {
    ConstByteView shorter(smc.data(), n);
    CHECK(fiji_smc_forces_post(&shorter));
  }
  set_version(0x00170000);
  for (int bit = 0; bit < 32; ++bit) {
    std::vector<uint8_t> f = smc;
    f[69 * 4 + bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    ConstByteView fv(f.data(), f.size());
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) v |= uint32_t{f[69 * 4 + i]} << (8 * i);
    CHECK(fiji_smc_forces_post(&fv) == (v < 0x00160E00));
  }

  PostInputs in;
  in.family = Family::kNv;
  in.atom_scratch_uninitialized = true;
  CHECK(need_post(in));
  in.atom_scratch_uninitialized = false;
  CHECK(!need_post(in));
  in.reset_just_done = true;
  CHECK(need_post(in));
  in.minimal_xgmi_bringup = true;   // rule 3 comes before rule 4
  CHECK(!need_post(in));
  in.fiji_passed_through = true;
  in.fiji_smc_forces_post = true;   // rule 2 before rule 3
  CHECK(need_post(in));
  in.virtual_function = true;       // rule 1 first
  CHECK(!need_post(in));
  in = PostInputs{};
  in.bios_skipped = true;
  in.reset_just_done = true;
  CHECK(!need_post(in));
  in = PostInputs{};
  in.fiji_passed_through = true;
  in.fiji_smc_forces_post = false;
  in.family = Family::kVi;
  CHECK(!need_post(in));
  in = PostInputs{};
  in.family = Family::kSi;
  in.atom_scratch_uninitialized = true;   // not used before Bonaire
  in.config_memsize = 2048;
  CHECK(!need_post(in));
  in.config_memsize = 0;
  CHECK(need_post(in));
  in.config_memsize = 0xFFFFFFFFu;
  CHECK(need_post(in));
  in.family = Family::kCik;
  CHECK(need_post(in));
  in.atom_scratch_uninitialized = false;
  CHECK(!need_post(in));

  CHECK(post_waits_for_psp_bootloader(IpVersion{9, 4, 3}) && post_waits_for_psp_bootloader(IpVersion{9, 4, 4}) &&
        post_waits_for_psp_bootloader(IpVersion{9, 5, 0}) && post_waits_for_psp_bootloader(IpVersion{11, 0, 0}) &&
        post_waits_for_psp_bootloader(IpVersion{12, 0, 1}));
  CHECK(!post_waits_for_psp_bootloader(IpVersion{9, 4, 2}) && !post_waits_for_psp_bootloader(IpVersion{10, 3, 0}));
}

struct FakePlatform final : IMode1Platform {
  void set_engine_hung_flag(bool hung) override { log.push_back(hung ? "hung" : "unhung"); }
  bool save_pci_config() override {
    log.push_back("save");
    return save_ok;
  }
  bool restore_pci_config() override {
    log.push_back("restore");
    if (restore_ok && on_restore) on_restore();
    return restore_ok;
  }
  void set_bus_master(bool on) override { log.push_back(on ? "master-on" : "master-off"); }
  bool send_mode1() override {
    log.push_back("mode1");
    return mode1_ok;
  }
  bool wait_psp_bootloader() override {
    log.push_back("bootloader");
    return bootloader_ok;
  }
  std::vector<std::string> log;
  bool save_ok = true, restore_ok = true, mode1_ok = true, bootloader_ok = true;
  std::function<void()> on_restore;
};

void test_mode1() {
  FakeAmdCoreDevice dev(0x20000);
  drivertest::FakeDriverTime time;
  AmdCoreMmio mmio(dev.bar, time);
  constexpr uint32_t kMemsize = 0x0DE3;
  FakePlatform p;
  // The memory size reads all-ones while the device comes back, then 8192.
  p.on_restore = [&] { dev.bar.define(kMemsize * 4).script({0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu}).reset_value(8192); };
  CHECK(mode1_reset(mmio, p, kMemsize) == Mode1Status::kOk);
  CHECK(p.log == std::vector<std::string>({"hung", "save", "master-off", "mode1", "restore", "bootloader", "unhung"}));
  CHECK(time.total_delay_us() == 3);
  // Failures.
  FakePlatform save;
  save.save_ok = false;
  CHECK(mode1_reset(mmio, save, kMemsize) == Mode1Status::kSaveFailed);
  CHECK(save.log == std::vector<std::string>({"hung", "save"}));
  FakePlatform fail;
  fail.mode1_ok = false;
  CHECK(mode1_reset(mmio, fail, kMemsize) == Mode1Status::kResetFailed);
  CHECK(fail.log == std::vector<std::string>({"hung", "save", "master-off", "mode1", "restore"}));
  FakePlatform restore;
  restore.restore_ok = false;
  CHECK(mode1_reset(mmio, restore, kMemsize) == Mode1Status::kRestoreFailed);
  FakePlatform boot;
  boot.bootloader_ok = false;
  CHECK(mode1_reset(mmio, boot, kMemsize) == Mode1Status::kBootloaderTimeout);
  CHECK(boot.log.back() == "bootloader");
  // The device never comes back: the usec time-out, and the hung flag stays.
  FakePlatform dead;
  dev.bar.set_dead(true);
  const uint64_t t0 = time.total_delay_us();
  CHECK(mode1_reset(mmio, dead, kMemsize, 5000) == Mode1Status::kMemsizeTimeout);
  CHECK(time.total_delay_us() - t0 == 5000);
  CHECK(dead.log.back() == "bootloader");
  dev.bar.set_dead(false);
}

}  // namespace

int main() {
  test_soc_class();
  test_method_table();
  test_forced();
  test_magic();
  test_reset_on_init();
  test_post();
  test_mode1();
  if (g_failed) {
    printf("AmdCoreResetTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdCoreResetTest: all passed\n");
  return 0;
}
