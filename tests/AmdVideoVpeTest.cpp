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

// Host test of the VPE part of the AMD video unit (AmdVideoVpe) against docs/Hardware/AMD/VideoCodecs.Vpe.md: versions, levels,
// capabilities and file names; the register maps with the 6.1.1 overrides; the firmware container (with truncation at every length
// and bit flips); the direct microcode load of 2.0 (clean check and its refusals) and 6.1.1 (both instances, collaborate mode), the
// PSP load command; DPM levels and ratios worked out by hand; the ring start written exactly, the stop with its poll, write pointers
// by doorbell and register; power, the new-context toggle, preemption; the idle policy; every kernel ring command and the vpelib
// descriptor formats, with refusals and short views.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVcn.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVpe.hpp"

using namespace hardware;
using namespace hardware::amd_video;
using drivertest::RegisterModel;
using W = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t R(uint32_t dword) { return uint64_t{dword} * 4; }

class FakeVpePlatform final : public AmdVideoVpePlatform {
 public:
  bool smu_message(uint32_t message, uint32_t parameter) override {
    smu.push_back(message);
    smu_params.push_back(parameter);
    return !smu_refuses;
  }
  bool psp_ip_firmware_load(uint32_t type, ArrayView<const uint32_t> command) override {
    psp_type = type;
    psp_command.assign(command.begin(), command.end());
    return !psp_refuses;
  }
  void set_doorbell_range(uint32_t instance, uint32_t index, uint32_t size) override {
    ranges.push_back({instance, index, size});
  }
  void doorbell64(uint32_t index, uint64_t value) override { doorbells.push_back({index, value}); }

  struct Range { uint32_t instance, index, size; };
  struct Bell { uint32_t index; uint64_t value; };
  std::vector<uint32_t> smu, smu_params, psp_command;
  std::vector<Range> ranges;
  std::vector<Bell> doorbells;
  uint32_t psp_type = 0;
  bool smu_refuses = false, psp_refuses = false;
};

struct Bench {
  RegisterModel mmio0{"vpe0", 0x2000};
  RegisterModel mmio1{"vpe1", 0x2000};
  AmdVideoRegisters regs0{mmio0}, regs1{mmio1};
  AmdVideoRegisters* list[2] = {&regs0, &regs1};
  drivertest::FakeDriverTime time;
  FakeVpePlatform platform;
  AmdVideoVpe vpe;
  explicit Bench(uint32_t count) : vpe(list, count, platform, time) {}
};

VpeConfig config(IpVersion version) {
  VpeConfig c;
  c.version = version;
  c.ring = 0x0000123456789A00ull;
  c.ring_bytes = 8192;
  c.rptr_writeback = 0x0000ABCD00001234ull;
  return c;
}

// A firmware file: the common header, the VPE fields, thread 0 at 256 and thread 1 after it.
std::vector<uint8_t> firmware_file(uint32_t ctx_dwords, uint32_t ctl_dwords) {
  const uint32_t ctx_at = 256, ctl_at = ctx_at + ctx_dwords * 4, size = ctl_at + ctl_dwords * 4;
  std::vector<uint8_t> f(size, 0);
  auto le = [&](uint32_t at, uint32_t value) { for (uint32_t i = 0; i < 4; ++i) f[at + i] = static_cast<uint8_t>(value >> (8 * i)); };
  auto le16 = [&](uint32_t at, uint16_t value) { f[at] = static_cast<uint8_t>(value); f[at + 1] = static_cast<uint8_t>(value >> 8); };
  le(0, size);
  le(4, 0x40);
  le16(8, 1);
  le16(10, 0);
  le16(12, 6);
  le16(14, 1);
  le(16, 0x3D);
  le(20, ctx_dwords * 4);
  le(24, ctx_at);
  le(28, 0);
  le(0x20, 60);
  le(0x24, ctx_dwords * 4);
  le(0x28, 12288);
  le(0x2C, 12288);
  le(0x30, ctl_at);
  le(0x34, ctl_dwords * 4);
  le(0x38, 128);
  le(0x3C, 0);
  for (uint32_t i = 0; i < ctx_dwords; ++i) le(ctx_at + 4 * i, 0xC0000000u + i);
  for (uint32_t i = 0; i < ctl_dwords; ++i) le(ctl_at + 4 * i, 0xD0000000u + i);
  return f;
}

ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }

void test_versions() {
  CHECK(vpe_model({6, 1, 0}) == VpeModel::Vpe61 && vpe_model({6, 1, 3}) == VpeModel::Vpe61);
  CHECK(vpe_model({6, 1, 1}) == VpeModel::Vpe611);
  CHECK(vpe_model({6, 1, 2}) == VpeModel::None);
  CHECK(vpe_model({2, 0, 0}) == VpeModel::Vpe20 && vpe_model({2, 2, 0}) == VpeModel::Vpe20);
  CHECK(vpe_model({3, 0, 0}) == VpeModel::Vpe30 && vpe_model({3, 0, 1}) == VpeModel::Vpe30);
  CHECK(vpe_model({7, 0, 0}) == VpeModel::None);
  CHECK(vpe_instances(VpeModel::Vpe611) == 2 && vpe_instances(VpeModel::Vpe20) == 1 && vpe_instances(VpeModel::None) == 0);
  CHECK(vpe_level({6, 1, 0}) == VpeLevel::Vpe10 && vpe_level({6, 1, 2}) == VpeLevel::Vpe11 && vpe_level({2, 2, 0}) == VpeLevel::Vpe22);
  CHECK(vpe_level({3, 0, 0}) == VpeLevel::None);
  const VpeCaps c10 = vpe_caps(VpeLevel::Vpe10), c20 = vpe_caps(VpeLevel::Vpe20);
  CHECK(c10.max_size == 10240 && c10.min_size == 16 && c10.horizontal_flip && !c10.rotation && !c10.yuv_outputs);
  CHECK(c20.rotation && c20.vertical_flip && c20.luma_key && c20.yuv_outputs && c20.packed_inputs);
  FirmwareName name;
  CHECK(vpe_firmware_name({6, 1, 0}, SigningVariant::Production, &name) && strcmp(name.c_str(), "amdgpu/vpe_6_1_0.bin") == 0);
  CHECK(vpe_firmware_name({2, 0, 0}, SigningVariant::AlternateKey, &name) && strcmp(name.c_str(), "amdgpu/vpe_2_0_0_l.bin") == 0);
  CHECK(vpe_firmware_name({2, 0, 0}, SigningVariant::PreProduction, &name) && strcmp(name.c_str(), "amdgpu/vpe_2_0_0_p.bin") == 0);
  CHECK(!vpe_firmware_name({6, 1, 2}, SigningVariant::Production, &name));
  CHECK(!vpe_firmware_name({6, 1, 0}, SigningVariant::Both, &name));
  CHECK(vpe_smu_power_message(VpeSmu::V14_0_0, true) == 0x31 && vpe_smu_power_message(VpeSmu::V14_0_0, false) == 0x32);
  CHECK(vpe_smu_power_message(VpeSmu::V15_0_0, true) == 0x1C && vpe_smu_power_message(VpeSmu::V15_0_0, false) == 0x1D);
  CHECK(vpe_csa_address(true, 3, false, 0x100000) == 0x103000 && vpe_csa_address(true, 0, false, 0x100000) == 0);
  CHECK(vpe_csa_address(false, 3, false, 0x100000) == 0 && vpe_csa_address(true, 3, true, 0x100000) == 0);
  CHECK(vpe_ring_bytes(2) == 8192 && vpe_ring_bytes(3) == 16384 && vpe_ring_bytes(0) == 0);
  VpeRegisterMap m;
  CHECK(vpe_register_map(VpeModel::Vpe611, &m));
  CHECK(m.collaborate_cntl == 0x13 && m.collaborate_cfg == 0x14 && m.cntl == 0x16 && m.queue_reset_req == 0x2C && m.pub_dummy2 == 0x4C);
  CHECK(m.cntl2 == kVpeAbsent && m.rb_cntl == 0x80);
  CHECK(vpe_register_map(VpeModel::Vpe61, &m) && m.cntl == 0x14 && m.cntl2 == 0x16 && m.collaborate_cntl == kVpeAbsent);
  CHECK(vpe_register_map(VpeModel::Vpe20, &m) && m.pg_cntl == 0xB8 && m.queue_reset_req == 0x32 && m.preempt == 0x103 && m.q7_dummy3 == 0x33C);
  CHECK(vpe_register_map(VpeModel::Vpe30, &m) && m.queue_reset_req == 0x33 && m.pub_dummy2 == 0x54 && m.status6 == 0x74);
  CHECK(!vpe_register_map(VpeModel::None, &m));
}

void test_firmware() {
  const std::vector<uint8_t> file = firmware_file(8, 6);
  VpeFirmware f;
  CHECK(parse_vpe_firmware(view(file), &f) == FirmwareError::None);
  CHECK(f.header.ucode_version == 0x3D && f.feature_version == 60 && f.ctx.size() == 32 && f.ctl.size() == 24);
  CHECK(f.ctx_jt_offset == 12288 && f.ctl_jt_offset == 128);
  CHECK(f.ctx[0] == 0x00 && f.ctx[3] == 0xC0 && f.ctl[3] == 0xD0);
  // Truncation at every length: never accepted, never read outside.
  for (uint64_t n = 0; n < file.size(); ++n) {
    std::vector<uint8_t> cut(file.begin(), file.begin() + static_cast<long>(n));
    VpeFirmware g;
    CHECK(parse_vpe_firmware(ConstByteView(cut.data(), cut.size()), &g) != FirmwareError::None);
  }
  // Bit flips in the header: either refused or both images inside the file.
  for (uint32_t bit = 0; bit < 0x40 * 8; ++bit) {
    std::vector<uint8_t> flipped = file;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    VpeFirmware g;
    if (parse_vpe_firmware(view(flipped), &g) == FirmwareError::None) {
      CHECK(g.ctx.data() >= flipped.data() && g.ctx.data() + g.ctx.size() <= flipped.data() + flipped.size());
      CHECK(g.ctl.data() >= flipped.data() && g.ctl.data() + g.ctl.size() <= flipped.data() + flipped.size());
      CHECK((g.ctx.size() & 3) == 0 && (g.ctl.size() & 3) == 0);
    }
  }
}

void test_direct_load_20() {
  const std::vector<uint8_t> file = firmware_file(3, 2);
  VpeFirmware f;
  CHECK(parse_vpe_firmware(view(file), &f) == FirmwareError::None);
  {
    Bench b(1);
    b.mmio0.poke(R(0x003), 0x08084001);
    b.mmio0.poke(R(0x016), 0x400);   // UMSCH_INT_ENABLE set
    VpeConfig c = config({2, 0, 0});
    c.psp_load = false;
    c.dpm = false;
    CHECK(b.vpe.load_microcode(c, f, {}, {}) == VpeStatus::Ok);
    const std::vector<W> expected = {
        {R(0x003), 0x08084001 | 0x3101}, {R(0x003), 0x08084001 | 0x2001},   // HALT, TH1_RESET, checksum clears; then clears dropped
        {R(0x0B8), 0},                                                          // PG_EN 0
        {R(0x001), 0}, {R(0x002), 0xC0000000}, {R(0x002), 0xC0000001}, {R(0x002), 0xC0000002},
        {R(0x001), 0x8000}, {R(0x002), 0xD0000000}, {R(0x002), 0xD0000001},
        {R(0x0B8), 1},                                                          // PG_EN 1
        {R(0x003), 0x08084000},                                                 // HALT and TH1_RESET cleared
        {R(0x016), 0},                                                          // UMSCH_INT_ENABLE off
        {R(0x01A), 1u << 18},                                                   // IB_FIFO_WATERMARK 1
    };
    CHECK(b.mmio0.wrote_exactly(expected));
    if (!b.mmio0.wrote_exactly(expected)) b.mmio0.dump_writes();
  }
  {
    // HALT does not read back: Busy, nothing loaded.
    Bench b(1);
    b.mmio0.define(R(0x003)).on_read([](uint64_t v) { return v & ~uint64_t{1}; });
    VpeConfig c = config({2, 0, 0});
    c.psp_load = false;
    CHECK(b.vpe.load_microcode(c, f, {}, {}) == VpeStatus::Busy);
    CHECK(b.mmio0.writes_to(R(0x002)).empty());
  }
  {
    // A non-zero checksum or instruction pointer: Busy.
    Bench b(1);
    b.mmio0.poke(R(0x06E), 4);
    VpeConfig c = config({2, 0, 0});
    c.psp_load = false;
    CHECK(b.vpe.load_microcode(c, f, {}, {}) == VpeStatus::Busy);
    Bench d(1);
    d.mmio0.poke(R(0x05C), 1);
    CHECK(d.vpe.load_microcode(c, f, {}, {}) == VpeStatus::Busy);
  }
}

void test_load_611_and_psp() {
  const std::vector<uint8_t> file = firmware_file(2, 2);
  VpeFirmware f;
  CHECK(parse_vpe_firmware(view(file), &f) == FirmwareError::None);
  const uint32_t soc[] = {400, 600, 800, 1000, 1200, 1400, 1600, 1800};
  const uint32_t vpe[] = {300, 500, 700, 900, 1100, 1300, 1500, 0};
  {
    Bench b(2);
    VpeConfig c = config({6, 1, 1});
    c.psp_load = false;
    b.mmio0.poke(R(0x16), 0x401);
    b.mmio1.poke(R(0x16), 0x400);
    CHECK(b.vpe.load_microcode(c, f, ArrayView<const uint32_t>(soc, 8), ArrayView<const uint32_t>(vpe, 8)) == VpeStatus::Ok);
    for (RegisterModel* m : {&b.mmio0, &b.mmio1}) {
      CHECK(m->writes_to(R(0x002)).size() == 4);                      // both threads on both instances
      CHECK_EQ(m->peek(R(0x003)) & 0x2001, 0);
      CHECK_EQ(m->peek(R(0x13)), 1);                                   // collaborate mode
      CHECK_EQ(m->peek(R(0x14)), 0x8 | 0x10 | 0x80);                   // master 0 enabled, slave 1 enabled
      CHECK_EQ(m->peek(R(0x16)) & 0x400, 0);                           // UMSCH interrupt off on every instance
    }
    CHECK_EQ(b.mmio0.peek(R(0x16)) & 1, 1);                            // the rest of VPEC_CNTL kept
    // DPM on instance 0 only: levels 300, 900, 1300, 1500.
    CHECK_EQ(b.mmio0.peek(R(0x4C)), 1);
    CHECK_EQ(b.mmio0.peek(R(0x2A5)), 295u | (370u << 9));
    CHECK_EQ(b.mmio0.peek(R(0x24C)), 24000);
    CHECK_EQ(b.mmio0.peek(R(0x24D)), 1200000);
    CHECK_EQ(b.mmio0.peek(R(0x2FB)), 1200000);
    CHECK_EQ(b.mmio0.peek(R(0x2FC)), 1200000);
    CHECK(b.mmio1.writes_to(R(0x4C)).empty() && b.mmio1.writes_to(R(0x2A5)).empty());
    CHECK(b.vpe.set_collaborate(c, false) == VpeStatus::Ok);
    CHECK_EQ(b.mmio1.peek(R(0x13)), 0);
    CHECK_EQ(b.mmio1.peek(R(0x14)), 0x10);                             // enables cleared, ids kept
  }
  {
    // PSP load: the F32_CNTL write of instance 0 at its discovery base.
    RegisterModel space{"vpe", 0x10000};
    const uint32_t bases[] = {0x1000};
    AmdVideoRegisters regs{space, ArrayView<const uint32_t>(bases, 1)};
    AmdVideoRegisters* list[1] = {&regs};
    drivertest::FakeDriverTime time;
    FakeVpePlatform platform;
    AmdVideoVpe vpe{list, 1, platform, time};
    VpeConfig c = config({6, 1, 0});
    c.dpm = false;
    CHECK(vpe.load_microcode(c, f, {}, {}) == VpeStatus::Ok);
    CHECK(platform.psp_type == 102 && platform.psp_command.size() == 2);
    CHECK(platform.psp_command[0] == 0x1003 && platform.psp_command[1] == 0x08084000);
    CHECK(space.writes_to(R(0x1002)).empty());
    platform.psp_refuses = true;
    CHECK(vpe.load_microcode(c, f, {}, {}) == VpeStatus::PspRefused);
  }
  {
    // Wrong instance counts and versions.
    Bench b(1);
    CHECK(b.vpe.load_microcode(config({6, 1, 1}), f, {}, {}) == VpeStatus::BadConfig);
    CHECK(b.vpe.load_microcode(config({6, 1, 2}), f, {}, {}) == VpeStatus::BadConfig);
    CHECK(b.vpe.set_collaborate(config({6, 1, 0}), true) == VpeStatus::BadConfig);
    VpeConfig c = config({6, 1, 0});
    c.ring_bytes = 3000;
    CHECK(b.vpe.start_ring(c) == VpeStatus::BadConfig);
    c = config({6, 1, 0});
    c.ring += 0x80;
    CHECK(b.vpe.start_ring(c) == VpeStatus::BadConfig);
    c = config({6, 1, 0});
    c.rptr_writeback += 2;
    CHECK(b.vpe.start_ring(c) == VpeStatus::BadConfig);
    CHECK(b.mmio0.write_count() == 0);
  }
}

void test_dpm() {
  VpeDpmSettings s;
  const uint32_t soc[] = {400, 600, 800, 1000, 1200, 1400, 1600, 1800};
  const uint32_t vpe[] = {300, 500, 700, 900, 1100, 1300, 1500, 0};
  CHECK(vpe_dpm_settings(ArrayView<const uint32_t>(soc, 8), ArrayView<const uint32_t>(vpe, 8), &s));
  CHECK(s.enabled && s.levels[0] == 300 && s.levels[1] == 900 && s.levels[2] == 1300 && s.levels[3] == 1500);
  CHECK_EQ(s.pratio, 295u | (370u << 9));    // 1500/1300 = 1.154, 1300/900 = 1.444, 900/300 = 3 (integer part above 1: 0)
  // Only three levels: 3, 5 and 7 clamp to level 2.
  const uint32_t vpe3[] = {300, 500, 700, 0, 0, 0, 0, 0};
  CHECK(vpe_dpm_settings(ArrayView<const uint32_t>(soc, 8), ArrayView<const uint32_t>(vpe3, 8), &s));
  CHECK(s.enabled && s.levels[1] == 700 && s.levels[3] == 700 && s.pratio == (256u | (256u << 9) | (vpe_pratio(700, 300) << 18)));
  CHECK_EQ(vpe_pratio(700, 300), 0);         // 2.33
  CHECK_EQ(vpe_pratio(511, 256), 511);       // 1.996 rounds to 511
  CHECK_EQ(vpe_pratio(1, 0), 0);
  const uint32_t none[] = {0, 0, 0, 0, 0, 0, 0, 0};
  CHECK(vpe_dpm_settings(ArrayView<const uint32_t>(soc, 8), ArrayView<const uint32_t>(none, 8), &s) && !s.enabled);
  const uint32_t soc0[] = {0, 600, 800, 1000, 1200, 1400, 1600, 1800};
  CHECK(vpe_dpm_settings(ArrayView<const uint32_t>(soc0, 8), ArrayView<const uint32_t>(vpe, 8), &s) && !s.enabled);
  CHECK(!vpe_dpm_settings(ArrayView<const uint32_t>(soc, 8), ArrayView<const uint32_t>(vpe, 7), &s));
  {
    Bench b(1);
    VpeConfig c = config({6, 1, 0});
    CHECK(b.vpe.configure_dpm(c, ArrayView<const uint32_t>(soc0, 8), ArrayView<const uint32_t>(vpe, 8)) == VpeStatus::DpmDisabled);
    CHECK(b.mmio0.wrote_exactly({{R(0x37), 1}, {R(0x37), 0}}));
  }
}

void test_ring() {
  {
    Bench b(1);
    VpeConfig c = config({6, 1, 0});
    b.mmio0.poke(R(0x080), 0x0F000000);   // a stale VMID
    CHECK(b.vpe.start_ring(c) == VpeStatus::Ok);
    const uint32_t cntl = (11u << 1) | (1u << 23);   // 8 KiB = 2048 dwords
    const std::vector<W> expected = {
        {R(0x080), cntl},
        {R(0x084), 0}, {R(0x085), 0}, {R(0x086), 0}, {R(0x087), 0},
        {R(0x089), 0x00001234}, {R(0x088), 0x0000ABCD},
        {R(0x082), static_cast<uint32_t>(0x0000123456789A00ull >> 8)}, {R(0x083), 0x12},
        {R(0x08B), 1}, {R(0x086), 0}, {R(0x087), 0}, {R(0x08B), 0},
        {R(0x090), 0x320u << 2}, {R(0x08F), 1u << 28},
        {R(0x080), cntl | (1u << 12) | 1u},
        {R(0x0AC), 1},
    };
    CHECK(b.mmio0.wrote_exactly(expected));
    if (!b.mmio0.wrote_exactly(expected)) b.mmio0.dump_writes();
    CHECK(b.platform.ranges.size() == 1 && b.platform.ranges[0].index == 0x320 && b.platform.ranges[0].size == 4);
    CHECK(b.vpe.set_wptr(c, 0x40) == VpeStatus::Ok);
    CHECK(b.platform.doorbells.size() == 1 && b.platform.doorbells[0].index == 0x320 && b.platform.doorbells[0].value == 0x100);
    b.mmio0.poke(R(0x084), 0x200);
    CHECK_EQ(b.vpe.rptr_dwords(c), 0x80);
    CHECK(b.vpe.enable_trap(c, true) == VpeStatus::Ok);
    CHECK_EQ(b.mmio0.peek(R(0x014)), 1);
  }
  {
    // Collaborate: both instances, the second doorbell at + 4; without doorbells the registers of both.
    Bench b(2);
    VpeConfig c = config({6, 1, 1});
    CHECK(b.vpe.start_ring(c) == VpeStatus::Ok);
    CHECK_EQ(b.mmio1.peek(R(0x090)), (0x320u + 4) << 2);
    CHECK(b.platform.ranges.size() == 2 && b.platform.ranges[1].instance == 1 && b.platform.ranges[1].index == 0x324);
    CHECK(b.vpe.set_wptr(c, 0x10) == VpeStatus::Ok);
    CHECK(b.platform.doorbells.size() == 2 && b.platform.doorbells[1].index == 0x324 && b.platform.doorbells[1].value == 0x40);
    c.use_doorbell = false;
    CHECK(b.vpe.set_wptr(c, 0x40000000ull) == VpeStatus::Ok);   // 4 GiB in bytes
    CHECK(b.mmio0.peek(R(0x086)) == 0 && b.mmio0.peek(R(0x087)) == 1 && b.mmio1.peek(R(0x087)) == 1);
  }
  {
    // Stop: the reset request clears itself after three reads; a request that never clears times out.
    Bench b(1);
    VpeConfig c = config({2, 0, 0});
    b.mmio0.define(R(0x032)).self_clearing(1, 3);
    CHECK(b.vpe.stop(c) == VpeStatus::Ok);
    CHECK(b.mmio0.writes_to(R(0x032)).size() == 1);
    Bench d(1);
    CHECK(d.vpe.stop(config({3, 0, 0})) == VpeStatus::Timeout);   // the request never clears
    CHECK(d.mmio0.read_count(R(0x033)) >= kSoc15WaitReads);
  }
}

void test_power() {
  {
    Bench b(1);
    VpeConfig c = config({6, 1, 0});
    CHECK(b.vpe.ungate(c) == VpeStatus::Ok && b.vpe.gate(c) == VpeStatus::Ok);
    CHECK(b.platform.smu.size() == 2 && b.platform.smu[0] == 0x31 && b.platform.smu[1] == 0x32 && b.platform.smu_params[0] == 0);
    c.smu = VpeSmu::V15_0_0;
    CHECK(b.vpe.ungate(c) == VpeStatus::Ok && b.platform.smu[2] == 0x1C);
    c.dpm = false;
    CHECK(b.vpe.ungate(c) == VpeStatus::Ok && b.platform.smu.size() == 3);   // without DPM nothing is sent
    c.dpm = true;
    b.platform.smu_refuses = true;
    CHECK(b.vpe.gate(c) == VpeStatus::SmuRefused);
    b.mmio0.poke(R(0x2A4), 0x10);
    CHECK(b.vpe.notify_new_context(c) == VpeStatus::Ok);
    CHECK_EQ(b.mmio0.peek(R(0x2A4)), 0x11);
    CHECK(b.vpe.notify_new_context(c) == VpeStatus::Ok);
    CHECK_EQ(b.mmio0.peek(R(0x2A4)), 0x10);
    b.mmio0.poke(R(0x2FA), 2);
    CHECK_EQ(b.vpe.requested_dpm_level(c), 2);
  }
  {
    Bench b(1);
    VpeConfig c = config({2, 0, 0});
    volatile uint32_t fence = 5;
    b.time.at(30, [&] { fence = 6; });
    CHECK(b.vpe.preempt(c, &fence, 6, 1000) == VpeStatus::Ok);
    CHECK(b.mmio0.wrote_exactly({{R(0x103), 1}, {R(0x103), 0}}));
    CHECK_EQ(b.time.total_delay_us(), 30);
    CHECK(b.vpe.preempt(c, &fence, 9, 100) == VpeStatus::Timeout);
    CHECK_EQ(b.mmio0.peek(R(0x103)), 0);
    CHECK(b.vpe.preempt(c, nullptr, 9, 100) == VpeStatus::BadConfig);
  }
  {
    VpeIdlePolicy p;
    CHECK(p.begin_use() == VpePowerAction::UngateAndNotify && p.context_running());
    CHECK(p.begin_use() == VpePowerAction::None);
    p.end_use(100);
    CHECK(p.armed() && p.deadline_us() == 100 + kVpeIdleTimeoutUs);
    CHECK(p.timer(50, 0, false) == VpePowerAction::None);
    CHECK(p.timer(kVpeIdleTimeoutUs + 100, 1, false) == VpePowerAction::None);
    CHECK(p.timer(2 * kVpeIdleTimeoutUs + 100, 0, true) == VpePowerAction::None);   // 6.1.1 old SMU: level not yet 0
    CHECK(p.timer(3 * kVpeIdleTimeoutUs + 100, 0, false) == VpePowerAction::Gate);
    CHECK(!p.context_running() && !p.armed());
    CHECK(p.begin_use() == VpePowerAction::UngateAndNotify);
    CHECK(vpe_hold_gate_for_dpm(VpeModel::Vpe611, 0x0A640400) && !vpe_hold_gate_for_dpm(VpeModel::Vpe611, 0x0A640500));
    CHECK(!vpe_hold_gate_for_dpm(VpeModel::Vpe61, 0));
  }
}

bool same(const uint32_t* words, DwordWriter& w, std::initializer_list<uint32_t> want) {
  if (w.position() != want.size()) return false;
  uint32_t i = 0;
  for (uint32_t value : want) {
    if (words[i++] != value) return false;
  }
  return true;
}

void test_ring_commands() {
  uint32_t words[64] = {};
  {
    DwordWriter w(words);
    CHECK(vpe_nop(w, 3) && same(words, w, {0x00020000, 0, 0}));
    CHECK(!vpe_nop(w, 0) && !vpe_nop(w, 0x4001));
  }
  {
    DwordWriter w(words);
    CHECK(vpe_pad(w, 13) && same(words, w, {0x00020000, 0, 0}));
    DwordWriter z(words);
    CHECK(vpe_pad(z, 32) && z.position() == 0);
  }
  {
    DwordWriter w(words);
    CHECK(vpe_indirect(w, 5, 0x0000001234567820ull, 64, 0x0000000100003000ull));
    CHECK(same(words, w, {0x00050004, 0x34567820, 0x12, 64, 0x3000, 1}));
    CHECK(!vpe_indirect(w, 16, 0x20, 1, 0) && !vpe_indirect(w, 1, 0x10, 1, 0) && !vpe_indirect(w, 1, 0x20, 0, 0));
  }
  {
    DwordWriter w(words);
    CHECK(vpe_emit_fence(w, true, 0x0000000200001000ull, 0x0000000700000009ull, true, true));
    CHECK(same(words, w, {5, 0x1000, 2, 9, 5, 0x1004, 2, 7, 6, 0, 0xC, 0xABCD}));
    DwordWriter v(words);
    CHECK(vpe_emit_fence(v, false, 0x1000, 9, false, false) && same(words, v, {5, 0x1000, 0, 9}));
    CHECK(!vpe_fence(v, 0x1002, 1));
  }
  {
    DwordWriter w(words);
    CHECK(vpe_emit_reg_write(w, true, 0x1234, 0xAA));
    CHECK(vpe_emit_reg_wait(w, true, 0x1234, 0x10, 0xF0));
    CHECK(same(words, w, {0xB, 3, 7, 0x1234 << 2, 0xAA, 0xB, 6, 0x30000008, 0x1234 << 2, 0, 0x10, 0xF0, 10 | (0xFFFu << 16)}));
    DwordWriter v(words);
    CHECK(vpe_emit_reg_write(v, false, 0x10, 1) && same(words, v, {7, 0x40, 1}));
  }
  {
    DwordWriter w(words);
    CHECK(vpe_emit_pipeline_sync(w, 0x0000000300000040ull, 77));
    CHECK(same(words, w, {0xB0000008, 0x40, 3, 77, 0xFFFFFFFF, 4 | (0xFFFu << 16)}));
    VpePoll bad;
    bad.interval = 0x10000;
    CHECK(!vpe_poll_regmem(w, bad));
    bad.interval = 1;
    bad.memory = true;
    bad.address = 2;
    CHECK(!vpe_poll_regmem(w, bad));
  }
  {
    DwordWriter w(words);
    uint64_t at = 0;
    CHECK(vpe_cond_exe(w, 0x2000, &at) && at == 4);
    CHECK(w.patch(at, 12));
    CHECK(same(words, w, {9, 0x2000, 0, 1, 12}));
  }
  {
    DwordWriter w(words);
    CHECK(vpe_ring_test(w, 0x500) && same(words, w, {5, 0x500, 0, 0xDEADBEEF}));
    DwordWriter v(words);
    CHECK(vpe_test_ib(v, 0x500) && same(words, v, {5, 0x500, 0, 0xDEADBEEF, 0x00030000, 0, 0, 0}));
    CHECK(vpe_pred_exe(v, 1, 0x1FFF) && !vpe_pred_exe(v, 1, 0x2000));
  }
  {
    // A view too short for each command.
    uint32_t two[2] = {};
    DwordWriter a(two), b(two), c(two);
    CHECK(!vpe_indirect(a, 0, 0x20, 1, 0));
    CHECK(!vpe_emit_fence(b, true, 0x1000, 1, false, true));
    CHECK(!vpe_test_ib(c, 0x10));
  }
}

void test_user_commands() {
  uint32_t words[64] = {};
  uint32_t cd = 0;
  CHECK(vpe_count_down(VpeLevel::Vpe10, 0, 4, 1, &cd) && cd == 3);
  CHECK(vpe_count_down(VpeLevel::Vpe10, 3, 4, 1, &cd) && cd == 0);
  CHECK(!vpe_count_down(VpeLevel::Vpe10, 0, 17, 1, &cd));
  CHECK(vpe_count_down(VpeLevel::Vpe11, 0, 32, 1, &cd) && cd == 31);
  CHECK(vpe_count_down(VpeLevel::Vpe20, 0, 5, 2, &cd) && cd == 2);
  CHECK(vpe_count_down(VpeLevel::Vpe20, 3, 5, 2, &cd) && cd == 0);
  CHECK(!vpe_count_down(VpeLevel::Vpe10, 0, 4, 2, &cd) && !vpe_count_down(VpeLevel::Vpe20, 5, 5, 1, &cd));
  {
    DwordWriter w(words);
    const VpeDescriptorRef plane{0x0000000100000104ull, false, 1};
    const VpeDescriptorRef cfgs[2] = {{0x0000000100000200ull, true, 0}, {0x0000000100000300ull, false, 1}};
    CHECK(vpe_desc(w, VpeLevel::Vpe10, 3, plane, ArrayView<const VpeDescriptorRef>(cfgs, 2)));
    CHECK(same(words, w, {0x00030001, 0x105, 1, 1, 0x202, 1, 0x301, 1}));
    DwordWriter v(words);
    const VpeDescriptorRef plane2{0x0000000100000140ull, false, 0xA};
    const VpeDescriptorRef cfg2[1] = {{0x0000000100000180ull, true, 3}};
    CHECK(vpe_desc(v, VpeLevel::Vpe20, 200, plane2, ArrayView<const VpeDescriptorRef>(cfg2, 1)));
    CHECK(same(words, v, {0x00C80001, 0x14A, 1, 0, 0x1A3, 1}));
    CHECK(!vpe_desc(v, VpeLevel::Vpe10, 16, plane, ArrayView<const VpeDescriptorRef>(cfgs, 2)));
    CHECK(!vpe_desc(v, VpeLevel::Vpe20, 0, plane, ArrayView<const VpeDescriptorRef>(cfg2, 1)));   // 4-byte aligned on 2.0
    CHECK(!vpe_desc(v, VpeLevel::Vpe10, 0, plane, {}));
  }
  {
    DwordWriter w(words);
    VpePlane src[2] = {};
    src[0] = {0x0000000200001000ull, 1920, 0, 0, 1920, 1080, 0, 3, 1, 1};
    src[1] = {0x0000000200300000ull, 960, 0, 0, 960, 540, 1, 0, 0, 0};
    VpePlane dst[1] = {};
    dst[0] = {0x0000000300000000ull, 2048, 16, 8, 1280, 720, 2, 0, 2, 0};
    CHECK(vpe_plane_desc(w, VpeLevel::Vpe10, ArrayView<const VpePlane>(src, 2), ArrayView<const VpePlane>(dst, 1)));
    CHECK(same(words, w, {0x00010002,
                          (1u << 16) | (3u << 3) | 1, 0x1000, 2, 1919, 0, 1919 | (1079u << 16),
                          0x300000, 2, 959, 0, 959 | (1u << 13) | (539u << 16),
                          2, 0, 3, 2047, 16 | (8u << 16), 1279 | (2u << 13) | (719u << 16)}));
    DwordWriter v(words);
    CHECK(vpe_plane_desc(v, VpeLevel::Vpe20, ArrayView<const VpePlane>(src, 1), ArrayView<const VpePlane>(dst, 1)));
    CHECK(same(words, v, {0x00000002, (1u << 16) | (3u << 3) | 1, 0x1000, 2, 1919, 0, 1919 | (1079u << 16),
                          2, 0, 3, 2047 | (2u << 29), 16 | (8u << 16), 1279 | (719u << 16)}));
    VpePlane bad = src[0];
    bad.address += 0x10;
    CHECK(!vpe_plane_desc(v, VpeLevel::Vpe10, ArrayView<const VpePlane>(&bad, 1), ArrayView<const VpePlane>(dst, 1)));
    bad = src[0];
    bad.width = 0x2001;
    CHECK(!vpe_plane_desc(v, VpeLevel::Vpe10, ArrayView<const VpePlane>(&bad, 1), ArrayView<const VpePlane>(dst, 1)));
    VpePlane three[3] = {src[0], src[1], src[1]};
    CHECK(!vpe_plane_desc(v, VpeLevel::Vpe10, ArrayView<const VpePlane>(three, 3), ArrayView<const VpePlane>(dst, 1)));
    VpePlane swz = src[1];
    swz.swizzle = 1;   // only plane 0 carries a swizzle
    VpePlane pair[2] = {src[0], swz};
    CHECK(!vpe_plane_desc(v, VpeLevel::Vpe10, ArrayView<const VpePlane>(pair, 2), ArrayView<const VpePlane>(dst, 1)));
  }
  {
    DwordWriter w(words);
    VpeDirectConfig cfg(w);
    const uint32_t a[2] = {0x11, 0x22}, b[1] = {0x33};
    CHECK(cfg.packet(0x100, true, ArrayView<const uint32_t>(a, 2)));
    CHECK(cfg.packet(0x200, false, ArrayView<const uint32_t>(b, 1)));
    CHECK(cfg.finish());
    CHECK(same(words, w, {0x00040003, 1 | (0x100 << 2) | (1u << 20), 0x11, 0x22, 0x200 << 2, 0x33}));
    DwordWriter v(words);
    VpeDirectConfig empty(v);
    CHECK(!empty.finish());
    CHECK(!empty.packet(0x40000, false, ArrayView<const uint32_t>(b, 1)));
  }
  {
    DwordWriter w(words);
    const VpeIndirectDestination d[2] = {{0x10, 0, 0x11}, {0x20, 5, 0x21}};
    CHECK(vpe_indirect_config(w, 0x0000000400000040ull, 256, ArrayView<const VpeIndirectDestination>(d, 2)));
    CHECK(same(words, w, {0x10000103, 255, 0x40, 4, 0x40, 0, 0x44, 0x80, 5, 0x84}));
    CHECK(!vpe_indirect_config(w, 0x20, 256, ArrayView<const VpeIndirectDestination>(d, 2)));
    CHECK(!vpe_indirect_config(w, 0x40, (1u << 19) + 1, ArrayView<const VpeIndirectDestination>(d, 2)));
  }
  {
    DwordWriter w(words);
    CHECK(vpe_3dlut_config(w, VpeLevel::Vpe20, true, false, 0x0000000500000080ull, 1, 2, 4913));
    CHECK(same(words, w, {0x80000203, 0x80 | 0x20 | 2, 5, 4912}));
    CHECK(!vpe_3dlut_config(w, VpeLevel::Vpe10, true, false, 0x80, 0, 0, 1));
  }
  {
    DwordWriter w(words);
    vpe_firmware_message(w, kVpeMessageNewContext);
    CHECK(vpe_set_predication(w, true, 0x0000000600000008ull, 40));
    CHECK(vpe_timestamp(w, 0x0000000700000010ull));
    CHECK(vpe_query_resolve(w, 8, 0x100, 0x0000000800000200ull));
    vpe_collab_sync(w, 3u << 12);
    CHECK(same(words, w, {0x00010000, 0xBEEF0000, 0x80000109, 8, 6, 40, 0x20D, 0x10, 7, 0xF, 8, 0x100, 0, 0x200, 8, 0xC, 0x3000}));
    CHECK(!vpe_set_predication(w, false, 0x4, 1) && !vpe_timestamp(w, 0x4) && !vpe_query_resolve(w, 0, 0, 0));
  }
}

}  // namespace

int main() {
  test_versions();
  test_firmware();
  test_direct_load_20();
  test_load_611_and_psp();
  test_dpm();
  test_ring();
  test_power();
  test_ring_commands();
  test_user_commands();
  if (g_failed) {
    printf("AmdVideoVpeTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdVideoVpeTest: all passed\n");
  return 0;
}
