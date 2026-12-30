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

// Host test of the PSP firmware load of a Navi 4x (docs/Hardware/AMD/Navi4x.md 8.1, 8.2; FirmwarePspSmu.md 6.2-6.4, 7.2, 8.6.1): the
// amd_fw device of the unit (segments, SMN pair, HDP flush, GTT buffers at the asked alignment through the unit's GART, refusals,
// allocation failure, slot exhaustion), the plan of the firmware buffer (every microcode ID, every missing part, duplicates, the copy),
// the 14.0.5 TOC file (truncation and bit flips), the file names read, and the whole load against a PSP model that reads the GART:
// bootloader stages, the ring, LOAD_TOC, SETUP_TMR, every LOAD_IP_FW with the image bytes it points at, AUTOLOAD_RLC, suspend, resume,
// stop, refusals and allocation failure at every point.
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <map>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdNavi4xFirmware.hpp"
#include "FakeAmdNavi4xPsp.hpp"
#include "FakeAmdNavi4xVram.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xPsp.hpp"

using namespace hardware::amd_navi4x;
namespace amd_fw = hardware::amd_fw;
namespace amd_core = hardware::amd_core;
using drivertest::DmaArena;
using drivertest::FakeNavi4xFirmwareSource;
using drivertest::FakeNavi4xGartView;
using drivertest::FakeNavi4xGpu;
using drivertest::FakeNavi4xPsp;
using drivertest::FakeNavi4xVram;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint32_t kFbBaseField = 0x8000;
constexpr uint32_t kVramMib = 16384;
constexpr uint64_t kApertureBytes = 4ull << 20;
constexpr IpVersion kMp0_3{14, 0, 3}, kMp0_5{14, 0, 5};

ConstByteView view(const std::vector<uint8_t>& bytes) { return ConstByteView(bytes.data(), bytes.size()); }

struct Rig {
  FakeNavi4xGpu gpu;
  FakeNavi4xVram vram{kApertureBytes};
  DmaArena arena{128ull << 20};
  HdpRemap hdp;
  AmdNavi4xMemory memory;
  FakeNavi4xGartView gart{memory};
  AmdNavi4xFwDevice device;

  Rig()
      : hdp(hdp_remap(gpu.mmio, 4096, false)),
        memory(gpu.mmio, vram, arena, hdp, false),
        device(gpu.mmio, arena, memory.gart(), hdp, fw_segments(gpu.mmio.bases()), uint64_t{kVramMib} << 20) {
    gpu.regs.poke(gpu.at(reg::kMmmcVmFbLocationBase), kFbBaseField);
    gpu.regs.poke(gpu.at(reg::kRccDev0Epf0RccConfigMemsize), kVramMib);
    CHECK(memory.init(IpVersion{12, 0, 1}, 0xC0, 0x10000) == MemoryStatus::kOk);
  }
};

// --- the firmware device

void test_segments_and_smn() {
  Rig rig;
  const SegmentBases& bases = rig.gpu.mmio.bases();
  uint32_t base = 0;
  CHECK(rig.device.segment_base(amd_fw::Ip::Mp0, 0, 0, &base) && base == bases.base[static_cast<uint32_t>(reg::Block::kMp0)][0]);
  CHECK(rig.device.segment_base(amd_fw::Ip::Mp1, 0, 7, &base) && base == bases.base[static_cast<uint32_t>(reg::Block::kMp1)][7]);
  CHECK(rig.device.segment_base(amd_fw::Ip::Gc, 0, 1, &base) && base == bases.base[0][1]);
  CHECK(!rig.device.segment_base(amd_fw::Ip::Mp0, 1, 0, &base));   // one instance only
  CHECK(!rig.device.segment_base(amd_fw::Ip::Mp0, 0, 1, &base));   // MP0 has one segment here
  CHECK(!rig.device.segment_base(amd_fw::Ip::Thm, 0, 0, &base));   // only from the discovery table
  CHECK(&rig.device.registers() == &rig.gpu.mmio.space());
  CHECK(rig.device.vram_bytes() == (uint64_t{kVramMib} << 20));

  // THM and PWR from a discovery table.
  amd_core::DiscoveryTable table;
  table.entries[0].hw_id = amd_core::kIpHardwareId[static_cast<uint32_t>(amd_core::Ip::kThm)];
  table.entries[0].base_count = 2;
  table.entries[0].base[0] = 0x16C00;
  table.entries[0].base[1] = 0x2400000;
  table.entry_count = 1;
  FwSegments segments = fw_segments(bases);
  fw_segments_add_discovery(segments, table);
  CHECK(segments.count[static_cast<uint32_t>(amd_fw::Ip::Thm)] == 2 && segments.base[static_cast<uint32_t>(amd_fw::Ip::Thm)][1] == 0x2400000);
  CHECK(segments.count[static_cast<uint32_t>(amd_fw::Ip::Pwr)] == 0);

  // SMN: index first (read back), then data.
  const uint64_t index = rig.gpu.at(reg::kBifBx0PcieIndex), data = rig.gpu.at(reg::kBifBx0PcieData);
  std::map<uint32_t, uint32_t> smn{{0x3B10090, 0x00685000}};
  rig.gpu.regs.define(data)
      .on_read([&](uint64_t) -> uint64_t { return smn[static_cast<uint32_t>(rig.gpu.regs.peek(index))]; })
      .on_write([&](uint64_t v) { smn[static_cast<uint32_t>(rig.gpu.regs.peek(index))] = static_cast<uint32_t>(v); });
  CHECK(rig.device.smn_read32(0x3B10090) == 0x00685000);
  rig.device.smn_write32(0x3010024, 0x55);
  CHECK(smn[0x3010024] == 0x55);
  CHECK(rig.gpu.regs.writes_to(index) == std::vector<uint64_t>({0x3B10090, 0x3010024}));
}

void test_buffers() {
  Rig rig;
  const uint64_t baseline = rig.arena.live_device_allocations();   // the memory manager's scratch and dummy pages
  // 1 MiB aligned in the GPU's address space, zeroed, mapped page by page to the DMA memory.
  amd_fw::GpuBuffer a, b;
  CHECK(rig.device.allocate(0x1000, 0x1000, amd_fw::Placement::Gtt, &a));
  CHECK(rig.device.allocate(1u << 20, 1u << 20, amd_fw::Placement::Gtt, &b));
  CHECK(a.valid() && b.valid() && !a.in_vram && b.cpu.size() == (1u << 20) && (b.gpu_address & 0xFFFFF) == 0 && b.cookie != a.cookie);
  CHECK(std::all_of(b.cpu.data(), b.cpu.data() + b.cpu.size(), [](uint8_t v) { return v == 0; }));
  b.cpu[0x1234] = 0x5A;
  b.cpu[(1u << 20) - 1] = 0xA5;
  std::vector<std::string> errors;
  uint32_t* host = rig.gart.map(b.gpu_address, 1u << 20, errors);
  CHECK(host != nullptr && errors.empty());
  if (host) CHECK(reinterpret_cast<uint8_t*>(host)[0x1234] == 0x5A && reinterpret_cast<uint8_t*>(host)[(1u << 20) - 1] == 0xA5);
  CHECK(rig.device.live_buffers() == 2);
  // VRAM or GTT goes to GTT; VRAM only is refused; nonsense sizes are refused.
  amd_fw::GpuBuffer c;
  CHECK(rig.device.allocate(0x3000, 0x1000, amd_fw::Placement::VramOrGtt, &c) && !c.in_vram && c.cpu.size() == 0x3000);
  amd_fw::GpuBuffer refused;
  CHECK(!rig.device.allocate(0x1000, 0x1000, amd_fw::Placement::Vram, &refused) && !refused.valid());
  CHECK(!rig.device.allocate(0, 0x1000, amd_fw::Placement::Gtt, &refused));
  CHECK(!rig.device.allocate(0x1000, 0x3000, amd_fw::Placement::Gtt, &refused));   // not a power of two
  CHECK(!rig.device.allocate(1ull << 40, 0x1000, amd_fw::Placement::Gtt, &refused));
  // Release clears the GART entries.
  const uint64_t gpu = c.gpu_address;
  rig.device.release(c);
  CHECK(!c.valid() && rig.device.live_buffers() == 2);
  CHECK(rig.gart.map(gpu, 4, errors) == nullptr);
  rig.device.release(c);   // twice: ignored
  // Out of system memory: nothing kept.
  const uint64_t device_before = rig.arena.live_device_allocations();
  rig.arena.fail_after(0, true);
  CHECK(!rig.device.allocate(0x2000, 0x1000, amd_fw::Placement::Gtt, &refused));
  rig.arena.clear_failures();
  CHECK(rig.arena.live_device_allocations() == device_before && rig.device.live_buffers() == 2);
  // Out of slots.
  std::vector<amd_fw::GpuBuffer> many(AmdNavi4xFwDevice::kMaxBuffers);
  uint32_t got = 0;
  for (amd_fw::GpuBuffer& m : many) got += rig.device.allocate(0x1000, 0x1000, amd_fw::Placement::Gtt, &m);
  CHECK(got == AmdNavi4xFwDevice::kMaxBuffers - 2 && rig.device.live_buffers() == AmdNavi4xFwDevice::kMaxBuffers);
  for (amd_fw::GpuBuffer& m : many) rig.device.release(m);
  rig.device.release(a);
  rig.device.release(b);
  CHECK(rig.device.live_buffers() == 0 && rig.arena.live_device_allocations() == baseline);
  // HDP flush: the remapped memory flush register, then the read-back.
  rig.gpu.regs.clear_log();
  rig.device.hdp_flush();
  CHECK(rig.gpu.regs.writes_to(kHdpRemapHole) == std::vector<uint64_t>({0}));
  rig.device.hdp_invalidate();   // HDP 7: nothing written
  CHECK(rig.gpu.regs.writes_to(kHdpRemapHole).size() == 1);
}

// --- the plan

struct Files {
  std::vector<uint8_t> pfp = drivertest::navi4x_rs64_file(0x10), me = drivertest::navi4x_rs64_file(0x20), mec = drivertest::navi4x_rs64_file(0x30);
  std::vector<uint8_t> rlc = drivertest::navi4x_rlc_file(2, 0x40), imu = drivertest::navi4x_imu_file(0x50), sdma = drivertest::navi4x_sdma_file(0x60);
  std::vector<uint8_t> mes = drivertest::navi4x_mes_file(0x70), mes1 = drivertest::navi4x_mes_file(0x78), smu = drivertest::navi4x_smc_file(0x90);
  std::vector<uint8_t> sos = drivertest::navi4x_sos_file({{3, 0x40, 0x11}, {5, 0x30, 0x01003A00}, {2, 0x80, 0x22}, {7, 0x40, 0x33}, {1, 0x100, 0x3A0E20},
                                                         {4, 0x60, 0x44}});
  std::vector<uint8_t> toc = drivertest::navi4x_psp_toc_file(0xC0);

  PspFiles views(bool unified = false, bool v5 = false) const {
    PspFiles f;
    if (v5) f.toc = view(toc); else f.sos = view(sos);
    f.pfp = view(pfp); f.me = view(me); f.mec = view(mec); f.rlc = view(rlc); f.imu = view(imu); f.sdma = view(sdma);
    f.mes = view(mes); if (!unified) f.mes1 = view(mes1); f.smu = view(smu);
    return f;
  }
};

Gc12Firmware parsed(const Files& files) {
  Gc12Firmware gc;
  CHECK(parse_rs64(view(files.pfp), &gc.pfp) == amd_fw::HeaderError::None);
  CHECK(parse_rs64(view(files.me), &gc.me) == amd_fw::HeaderError::None);
  CHECK(parse_rs64(view(files.mec), &gc.mec) == amd_fw::HeaderError::None);
  CHECK(parse_rlc(view(files.rlc), &gc.rlc) == amd_fw::HeaderError::None);
  CHECK(parse_imu(view(files.imu), &gc.imu) == amd_fw::HeaderError::None);
  CHECK(parse_sdma(view(files.sdma), &gc.sdma) == amd_fw::HeaderError::None);
  CHECK(parse_mes(view(files.mes), &gc.mes[0]) == amd_fw::HeaderError::None);
  CHECK(parse_mes(view(files.mes1), &gc.mes[1]) == amd_fw::HeaderError::None);
  amd_fw::SmcHeader smc;
  CHECK(amd_fw::parse_smc(view(files.smu), &smc) == amd_fw::HeaderError::None);
  gc.smu = smc.payload;
  return gc;
}

void test_plan() {
  const Files files;
  const Gc12Firmware gc = parsed(files);
  PspPlan plan;
  CHECK(plan_psp_images(gc, ArrayView<const PspPlanImage>(), &plan) == PspPlanError::kNone);
  // 20 required images and the RLC v2.1/2.2 parts present in the file (cntl, gpm, IRAM, DRAM; SRM is absent).
  CHECK(plan.count == 24);
  struct Want {
    UcodeId id;
    ConstByteView bytes;
  };
  const Want wants[] = {
      {UcodeId::SdmaRs64, gc.sdma.code}, {UcodeId::CpRs64Pfp, gc.pfp.code}, {UcodeId::CpRs64Me, gc.me.code}, {UcodeId::CpRs64Mec, gc.mec.code},
      {UcodeId::CpRs64PfpP0Stack, gc.pfp.data}, {UcodeId::CpRs64PfpP1Stack, gc.pfp.data}, {UcodeId::CpRs64MeP0Stack, gc.me.data},
      {UcodeId::CpRs64MeP1Stack, gc.me.data}, {UcodeId::CpRs64MecP0Stack, gc.mec.data}, {UcodeId::CpRs64MecP1Stack, gc.mec.data},
      {UcodeId::CpRs64MecP2Stack, gc.mec.data}, {UcodeId::CpRs64MecP3Stack, gc.mec.data}, {UcodeId::CpMes, gc.mes[0].code},
      {UcodeId::CpMesData, gc.mes[0].data}, {UcodeId::CpMes1, gc.mes[1].code}, {UcodeId::CpMes1Data, gc.mes[1].data},
      {UcodeId::ImuI, gc.imu.iram}, {UcodeId::ImuD, gc.imu.dram}, {UcodeId::RlcRestoreListCntl, gc.rlc.save_restore_cntl.bytes},
      {UcodeId::RlcRestoreListGpmMem, gc.rlc.save_restore_gpm.bytes}, {UcodeId::RlcIram, gc.rlc.iram}, {UcodeId::RlcDram, gc.rlc.dram},
      {UcodeId::RlcG, gc.rlc.code}, {UcodeId::Smc, gc.smu},
  };
  for (const Want& w : wants) {
    const PspPlanImage* image = plan.find(w.id);
    CHECK(image != nullptr && image->bytes.data() == w.bytes.data() && image->bytes.size() == w.bytes.size() && !w.bytes.empty());
  }
  CHECK(plan.find(UcodeId::RlcRestoreListSrmMem) == nullptr);
  uint32_t end = 0;
  for (uint32_t i = 0; i < plan.count; ++i) {
    CHECK(plan.placement[i].offset % 4096 == 0 && plan.placement[i].offset >= end && plan.placement[i].bytes == plan.images[i].bytes.size());
    end = plan.placement[i].offset + plan.placement[i].bytes;
  }
  CHECK(plan.buffer_bytes >= end && plan.buffer_bytes % 4096 == 0);

  // RLC v2.0: no optional parts.
  const std::vector<uint8_t> rlc0 = drivertest::navi4x_rlc_file(0, 0x40);
  Gc12Firmware plain = gc;
  CHECK(parse_rlc(view(rlc0), &plain.rlc) == amd_fw::HeaderError::None);
  CHECK(plan_psp_images(plain, ArrayView<const PspPlanImage>(), &plan) == PspPlanError::kNone && plan.count == 20);

  // Every required part missing in turn.
  auto missing = [&](auto clear) {
    Gc12Firmware broken = gc;
    clear(broken);
    PspPlan p;
    p.count = 99;
    return plan_psp_images(broken, ArrayView<const PspPlanImage>(), &p) == PspPlanError::kMissingImage && p.count == 99;
  };
  CHECK(missing([](Gc12Firmware& g) { g.pfp.code = ConstByteView(); }));
  CHECK(missing([](Gc12Firmware& g) { g.me.data = ConstByteView(); }));
  CHECK(missing([](Gc12Firmware& g) { g.mec.data = ConstByteView(); }));
  CHECK(missing([](Gc12Firmware& g) { g.mes[1].code = ConstByteView(); }));
  CHECK(missing([](Gc12Firmware& g) { g.mes[0].data = ConstByteView(); }));
  CHECK(missing([](Gc12Firmware& g) { g.imu.dram = ConstByteView(); }));
  CHECK(missing([](Gc12Firmware& g) { g.sdma.code = ConstByteView(); }));
  CHECK(missing([](Gc12Firmware& g) { g.rlc.code = ConstByteView(); }));
  CHECK(missing([](Gc12Firmware& g) { g.smu = ConstByteView(); }));

  // Extra images: added; one with an ID already there, or an empty one, refused.
  const uint8_t vcn[100] = {7};
  const PspPlanImage extra[] = {{UcodeId::Vcn, ConstByteView(vcn, sizeof(vcn))}};
  CHECK(plan_psp_images(gc, ArrayView<const PspPlanImage>(extra, 1), &plan) == PspPlanError::kNone && plan.count == 25 &&
        plan.find(UcodeId::Vcn) != nullptr);
  const PspPlanImage twice[] = {{UcodeId::RlcG, ConstByteView(vcn, sizeof(vcn))}};
  CHECK(plan_psp_images(gc, ArrayView<const PspPlanImage>(twice, 1), &plan) == PspPlanError::kTooMany);
  const PspPlanImage empty[] = {{UcodeId::Vcn, ConstByteView()}};
  CHECK(plan_psp_images(gc, ArrayView<const PspPlanImage>(empty, 1), &plan) == PspPlanError::kMissingImage);

  // The copy: every image at its placement, zeros between, the loader's list.
  CHECK(plan_psp_images(gc, ArrayView<const PspPlanImage>(), &plan) == PspPlanError::kNone);
  std::vector<uint8_t> buffer(plan.buffer_bytes, 0xEE);
  std::vector<amd_fw::PspUcode> list(plan.count);
  CHECK(fill_psp_buffer(plan, ByteView(buffer.data(), buffer.size()), 0x10000000, ArrayView<amd_fw::PspUcode>(list.data(), list.size())) ==
        PspPlanError::kNone);
  std::vector<bool> covered(buffer.size(), false);
  for (uint32_t i = 0; i < plan.count; ++i) {
    const auto& at = plan.placement[i];
    CHECK(memcmp(buffer.data() + at.offset, plan.images[i].bytes.data(), at.bytes) == 0);
    CHECK(list[i].id == plan.images[i].id && list[i].gpu_address == 0x10000000 + at.offset && list[i].size == at.bytes);
    for (uint32_t k = 0; k < at.bytes; ++k) covered[at.offset + k] = true;
  }
  bool gaps_zero = true;
  for (size_t k = 0; k < buffer.size(); ++k) gaps_zero &= covered[k] || buffer[k] == 0;
  CHECK(gaps_zero);
  CHECK(fill_psp_buffer(plan, ByteView(buffer.data(), plan.buffer_bytes - 1), 0, ArrayView<amd_fw::PspUcode>(list.data(), list.size())) ==
        PspPlanError::kBufferTooSmall);
  CHECK(fill_psp_buffer(plan, ByteView(buffer.data(), buffer.size()), 0, ArrayView<amd_fw::PspUcode>(list.data(), list.size() - 1)) ==
        PspPlanError::kBufferTooSmall);
}

// --- the 14.0.5 TOC file

void test_toc_file() {
  const std::vector<uint8_t> good = drivertest::navi4x_psp_toc_file(0xC0);
  amd_fw::PspContainer c;
  CHECK(parse_psp_toc_file(view(good), &c) == amd_fw::HeaderError::None);
  const amd_fw::FirmwareImage& toc = c.image(amd_fw::PspImage::Toc);
  CHECK(toc.bytes.size() == 0x40 && toc.bytes.data() == good.data() + 0x100 && toc.version == 0x00140005);
  CHECK(!c.image(amd_fw::PspImage::Sos).present() && !c.image(amd_fw::PspImage::SysDrv).present());
  std::vector<uint8_t> v2 = good;
  v2[8] = 2;
  CHECK(parse_psp_toc_file(view(v2), &c) == amd_fw::HeaderError::BadVersion);
  // Every truncation fails (the size no longer matches); every header bit flip gives an error or a TOC inside the file.
  for (size_t length = 0; length < good.size(); ++length) {
    std::vector<uint8_t> cut(good.begin(), good.begin() + static_cast<long>(length));
    CHECK(parse_psp_toc_file(ConstByteView(cut.data(), cut.size()), &c) != amd_fw::HeaderError::None);
  }
  for (size_t bit = 0; bit < 32 * 8; ++bit) {
    std::vector<uint8_t> flipped = good;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    amd_fw::PspContainer f;
    if (parse_psp_toc_file(ConstByteView(flipped.data(), flipped.size()), &f) == amd_fw::HeaderError::None) {
      const ConstByteView t = f.image(amd_fw::PspImage::Toc).bytes;
      CHECK(!t.empty() && t.data() >= flipped.data() && t.data() + t.size() <= flipped.data() + flipped.size());
    }
  }
}

// --- the files read

void test_file_set() {
  DmaArena arena;
  FakeNavi4xFirmwareSource source;
  const Files files;
  FirmwareTarget target;
  target.chip = Chip::kNavi48;
  target.sdma = IpVersion{7, 0, 1};
  target.mp0 = kMp0_3;
  target.mp1 = IpVersion{14, 0, 3};
  target.device = 0x7550;
  target.pci_revision = 0xC0;
  auto put = [&](const char* name, const std::vector<uint8_t>& bytes) { source.files[name] = bytes; };
  put("amdgpu/psp_14_0_3_sos.bin", files.sos);
  put("amdgpu/gc_12_0_1_pfp.bin", files.pfp);
  put("amdgpu/gc_12_0_1_me.bin", files.me);
  put("amdgpu/gc_12_0_1_mec.bin", files.mec);
  put("amdgpu/gc_12_0_1_rlc.bin", files.rlc);
  put("amdgpu/gc_12_0_1_imu.bin", files.imu);
  put("amdgpu/sdma_7_0_1.bin", files.sdma);
  put("amdgpu/gc_12_0_1_mes.bin", files.mes);
  put("amdgpu/smu_14_0_3.bin", files.smu);

  PspFileSet set(arena);
  Image missing = Image::kPfp;
  CHECK(!set.read(source, target, false, &missing) && missing == Image::kMes1);
  put("amdgpu/gc_12_0_1_mes1.bin", files.mes1);
  CHECK(set.read(source, target, false, &missing));
  PspFiles v = set.views();
  CHECK(v.sos.size() == files.sos.size() && v.toc.empty() && v.ta.empty() && v.mes1.size() == files.mes1.size() &&
        v.smu.size() == files.smu.size() && v.pfp.size() == files.pfp.size());
  // The TA file is optional, read when there.
  put("amdgpu/psp_14_0_3_ta.bin", files.toc);
  CHECK(set.read(source, target, false, &missing) && set.views().ta.size() == files.toc.size());
  // Unified MES: the `_uni_mes` file, no `_mes1`.
  source.asked.clear();
  CHECK(!set.read(source, target, true, &missing) && missing == Image::kUniMes);
  put("amdgpu/gc_12_0_1_uni_mes.bin", files.mes);
  source.asked.clear();
  CHECK(set.read(source, target, true, &missing) && set.views().mes1.empty());
  CHECK(std::find(source.asked.begin(), source.asked.end(), "amdgpu/gc_12_0_1_mes1.bin") == source.asked.end());
  // Kicker board 0x7551 / 0xC8: kicker RLC, IMU, sOS, TA and SMU.
  target.device = 0x7551;
  target.pci_revision = 0xC8;
  source.asked.clear();
  CHECK(!set.read(source, target, false, &missing) && missing == Image::kPspSos);
  CHECK(source.asked[0] == "amdgpu/psp_14_0_3_sos_kicker.bin");
  // 14.0.5: the TOC file instead of `_sos`.
  target.device = 0x7550;
  target.pci_revision = 0xC0;
  target.mp0 = kMp0_5;
  source.asked.clear();
  CHECK(!set.read(source, target, false, &missing) && missing == Image::kPspToc && source.asked[0] == "amdgpu/psp_14_0_5_toc.bin");
  put("amdgpu/psp_14_0_5_toc.bin", files.toc);
  CHECK(set.read(source, target, false, &missing));
  CHECK(set.views().sos.empty() && set.views().toc.size() == files.toc.size());
}

// --- the load

struct LoadRig : Rig {
  amd_fw::PspRegisters regs;
  Files files;
  UniquePointer<FakeNavi4xPsp> psp_model;
  AmdNavi4xPsp psp;

  explicit LoadRig(IpVersion mp0 = kMp0_3) : psp(device, arena, gpu.time) {
    CHECK(amd_fw::resolve_psp_registers(device, amd_fw::IpVersion{mp0.major, mp0.minor, mp0.revision}, false, &regs));
    psp_model = UniquePointer<FakeNavi4xPsp>::make(arena, gpu, gart, regs);
  }
  FakeNavi4xPsp& model() { return *psp_model; }
};

PspStartConfig config(IpVersion mp0 = kMp0_3) {
  PspStartConfig c;
  c.mp0 = mp0;
  return c;
}

uint32_t fw_type(UcodeId id) { return amd_fw::psp_fw_type(amd_fw::IpVersion{14, 0, 3}, id); }

void test_load() {
  LoadRig rig;
  PspBootReport report;
  CHECK(rig.psp.start(rig.files.views(), config(), &report) == PspBootError::kNone);
  CHECK(report.error == PspBootError::kNone && report.status == amd_fw::PspStatus::Ok && rig.psp.running());
  FakeNavi4xPsp& m = rig.model();
  CHECK(m.errors.empty());
  // Bootloader: KDB, SPL, system driver, SoC driver, then the sOS (the images present), each from the 1 MiB-aligned private buffer.
  std::vector<uint32_t> stages;
  for (const auto& s : m.stages) stages.push_back(s.command);
  CHECK(stages == std::vector<uint32_t>({0x80000, 0x10000000, 0x10000, 0xB0000, 0x20000}));
  CHECK(!m.stages.empty() && m.stages[0].image.size() == 64 && m.stages[0].image[0] == 3 && m.stages.back().image[0] == 1);
  for (const auto& s : m.stages) CHECK((s.address & 0xFFFFF) == 0);
  CHECK(report.load.sos_version == m.sos_version);
  // The ring and the commands: the firmware reservation queries (sOS 0x3A0E20 >= 0x3A0E14 on 14.0.3), LOAD_TOC, every image, AUTOLOAD_RLC
  // right after RLC_G. MP0 14 has a boot-time TMR and RLC autoload, so SETUP_TMR is skipped (FirmwarePspSmu.md 7.2 step 9).
  CHECK(m.ring_creates == 1 && m.ring_size == 0x1000 && m.ring_alive);
  const std::vector<uint32_t> ids = m.ids();
  const auto pos = [&](uint32_t id) { return std::find(ids.begin(), ids.end(), id) - ids.begin(); };
  CHECK(pos(0x50) < pos(0x51) && pos(0x51) < pos(0x20) && pos(0x20) < pos(0x6) && pos(0x5) == static_cast<long>(ids.size()));
  CHECK(!rig.psp.psp() || rig.psp.psp()->ring_ready());
  const std::vector<uint32_t> types = m.loaded_types();
  CHECK(types.size() == 24);
  CHECK(!types.empty() && types[0] == fw_type(UcodeId::Smc));   // the SMU first with RLC autoload (7.2 step 10)
  for (UcodeId id : {UcodeId::SdmaRs64, UcodeId::CpRs64Pfp, UcodeId::CpRs64MecP3Stack, UcodeId::CpMes1Data, UcodeId::ImuD, UcodeId::RlcG,
                     UcodeId::RlcIram, UcodeId::RlcRestoreListGpmMem}) {
    CHECK(std::find(types.begin(), types.end(), fw_type(id)) != types.end());
    CHECK(report.load.loaded.has(id));
  }
  // AUTOLOAD_RLC follows the RLC_G load.
  size_t rlc_g = 0;
  for (size_t i = 0; i < m.commands.size(); ++i) {
    if (m.commands[i].id == 6 && m.commands[i].body[3] == fw_type(UcodeId::RlcG)) rlc_g = i;
  }
  CHECK(rlc_g + 1 < m.commands.size() && m.commands[rlc_g + 1].id == 0x21 && report.load.autoload_started);
  // Every LOAD_IP_FW points at the image's bytes in GTT.
  bool bytes_match = true;
  for (const auto& c : m.commands) {
    if (c.id != 6) continue;
    const uint64_t address = uint64_t{c.body[0]} | (uint64_t{c.body[1]} << 32);
    std::vector<std::string> errors;
    const uint8_t* host = reinterpret_cast<const uint8_t*>(rig.gart.map(address, c.body[2], errors));
    bytes_match &= host != nullptr && errors.empty();
    if (host && c.body[3] == fw_type(UcodeId::CpRs64Pfp)) bytes_match &= host[0] == 0x10 && host[0x3F] == 0x4F && c.body[2] == 0x40;
    if (host && c.body[3] == fw_type(UcodeId::Smc)) bytes_match &= host[0] == 0x90 && c.body[2] == 0x100;
  }
  CHECK(bytes_match);
  // HDCP and DTM are asked for, but there is no TA file: nothing started.
  CHECK(report.load.tas_loaded == 0);

  // Suspend: the ring destroyed (the TMR is the boot firmware's); resume loads everything again.
  const size_t before = m.commands.size();
  amd_fw::PspStatus status = amd_fw::PspStatus::Timeout;
  CHECK(rig.psp.suspend(&status) == PspBootError::kNone && status == amd_fw::PspStatus::Ok && !rig.psp.running());
  CHECK(m.commands.size() == before && m.ring_destroys == 1);   // no TMR of the driver's to destroy
  CHECK(rig.psp.suspend() == PspBootError::kNotReady);
  PspStartConfig again = config();
  again.resume = true;
  CHECK(rig.psp.start(rig.files.views(), again, &report) == PspBootError::kNone && m.ring_creates == 2);
  CHECK(m.stages.size() == 5);   // the sOS still runs: no bootloader stage again
  // Stop: the ring destroyed, every buffer given back.
  rig.psp.stop();
  CHECK(m.ring_destroys == 2 && rig.device.live_buffers() == 0);
}

// The video engines' loads after the boot (VideoCodecs.md 7.7 step 13, Sequences 6.5): LOAD_IP_FW of VCN0_RAM / VCN1_RAM / JPEG_RAM with the
// image's address and byte count, only while the PSP runs; the PSP's refusal reported; SET_MMHUB_ECO_SEC_LEVEL never sent.
void test_video_loads() {
  LoadRig rig;
  hardware::amd_video::AmdVideoPsp& video = rig.psp;
  // Not running: refused, nothing sent.
  CHECK(!video.load_dpg_sram(0, 0x100000, 64) && rig.psp.last_video_status() == amd_fw::PspStatus::NoRing);
  CHECK(!video.load_jpeg_dpg_sram(0, 0x100000, 40) && rig.psp.last_video_status() == amd_fw::PspStatus::NoRing);
  PspBootReport report;
  CHECK(rig.psp.start(rig.files.views(), config(), &report) == PspBootError::kNone);
  FakeNavi4xPsp& m = rig.model();
  const size_t before = m.commands.size();
  CHECK(video.load_dpg_sram(0, 0x0000000123456000ull, 0x120) && rig.psp.last_video_status() == amd_fw::PspStatus::Ok);
  CHECK(video.load_dpg_sram(1, 0x0000000123457000ull, 0x88));
  CHECK(video.load_jpeg_dpg_sram(0, 0x0000000123458000ull, 40));
  CHECK(m.commands.size() == before + 3);
  if (m.commands.size() == before + 3) {
    const auto& v0 = m.commands[before];
    CHECK(v0.id == 6 && v0.body[0] == 0x23456000u && v0.body[1] == 0x1 && v0.body[2] == 0x120 && v0.body[3] == 0x31);
    CHECK(m.commands[before + 1].body[3] == 0x32 && m.commands[before + 1].body[2] == 0x88);
    CHECK(m.commands[before + 2].body[3] == 0x80 && m.commands[before + 2].body[0] == 0x23458000u && m.commands[before + 2].body[2] == 40);
  }
  // Bad arguments: no instance 2 of VCN, no JPEG instance 1, no empty image, no address 0; nothing sent.
  CHECK(!video.load_dpg_sram(2, 0x100000, 64) && rig.psp.last_video_status() == amd_fw::PspStatus::BadArgument);
  CHECK(!video.load_dpg_sram(0, 0x100000, 0) && !video.load_dpg_sram(0, 0, 64));
  CHECK(!video.load_jpeg_dpg_sram(1, 0x100000, 40) && !video.load_jpeg_dpg_sram(0, 0x100000, 0));
  CHECK(m.commands.size() == before + 3);
  // The 5.3 security level is refused without a command.
  CHECK(!video.set_mmhub_eco_security_level() && rig.psp.last_video_status() == amd_fw::PspStatus::NotSupported);
  CHECK(m.commands.size() == before + 3);
  // The PSP refuses the image: false, CommandFailed.
  m.status_for = [](uint32_t id) { return id == 6 ? 0xFFFF0007u : 0u; };
  CHECK(!video.load_dpg_sram(0, 0x100000, 64) && rig.psp.last_video_status() == amd_fw::PspStatus::CommandFailed);
  m.status_for = [](uint32_t) { return 0u; };
  // After a suspend the ring is gone: refused again.
  CHECK(rig.psp.suspend() == PspBootError::kNone);
  CHECK(!video.load_dpg_sram(0, 0x100000, 64) && rig.psp.last_video_status() == amd_fw::PspStatus::NoRing);
  rig.psp.stop();
}

void test_load_v5_and_unified() {
  LoadRig rig(kMp0_5);
  PspBootReport report;
  PspStartConfig c = config(kMp0_5);
  c.unified_mes = true;
  CHECK(rig.psp.start(rig.files.views(true, true), c, &report) == PspBootError::kNone);
  FakeNavi4xPsp& m = rig.model();
  CHECK(m.stages.empty());   // no `_sos`: no bootloader stage
  // LOAD_TOC with the TOC of the file (0x40 bytes).
  bool toc = false;
  for (const auto& cmd : m.commands) toc |= cmd.id == 0x20 && cmd.body[2] == 0x40;
  CHECK(toc);
  // Both MES pipes from the unified image.
  const std::vector<uint32_t> types = m.loaded_types();
  CHECK(std::count(types.begin(), types.end(), fw_type(UcodeId::CpMes)) == 1 && std::count(types.begin(), types.end(), fw_type(UcodeId::CpMes1)) == 1);
  rig.psp.stop();
  CHECK(rig.device.live_buffers() == 0);
}

void test_load_failures() {
  {
    LoadRig rig;
    PspBootReport report;
    CHECK(rig.psp.start(rig.files.views(), config(IpVersion{14, 0, 4}), &report) == PspBootError::kVersion);
    PspFiles bad = rig.files.views();
    std::vector<uint8_t> cut(rig.files.mec.begin(), rig.files.mec.end() - 1);
    bad.mec = view(cut);
    CHECK(rig.psp.start(bad, config(), &report) == PspBootError::kBadFile && report.file == Image::kMec);
    bad = rig.files.views();
    bad.mes1 = ConstByteView();
    CHECK(rig.psp.start(bad, config(), &report) == PspBootError::kBadFile && report.file == Image::kMes1);
    bad = rig.files.views();
    bad.sos = view(rig.files.pfp);
    CHECK(rig.psp.start(bad, config(), &report) == PspBootError::kBadFile && report.file == Image::kPspSos);
    bad = rig.files.views();
    bad.smu = ConstByteView();
    CHECK(rig.psp.start(bad, config(), &report) == PspBootError::kBadFile && report.file == Image::kSmu);
    CHECK(rig.device.live_buffers() == 0 && rig.model().stages.empty());
  }
  {
    // The ring refused: the load fails at the ring step, the firmware buffer is given back.
    LoadRig rig;
    rig.model().ring_status = 0x5;
    PspBootReport report;
    CHECK(rig.psp.start(rig.files.views(), config(), &report) == PspBootError::kLoad);
    CHECK(report.status == amd_fw::PspStatus::RingRejected && report.load.failed_step == amd_fw::PspLoadStep::Ring && !rig.psp.running());
    rig.psp.stop();
    CHECK(rig.device.live_buffers() == 0);
  }
  {
    // A LOAD_IP_FW answered with a non-zero status: a warning on bare metal, the load goes on.
    LoadRig rig;
    rig.model().status_for = [](uint32_t id) { return id == 6 ? 0x13u : 0u; };
    PspBootReport report;
    CHECK(rig.psp.start(rig.files.views(), config(), &report) == PspBootError::kNone && report.load.warning_count > 0);
    rig.psp.stop();
  }
  {
    // A bootloader that never answers.
    LoadRig rig;
    rig.model().bootloader_hangs = true;
    PspBootReport report;
    CHECK(rig.psp.start(rig.files.views(), config(), &report) == PspBootError::kLoad && report.load.failed_step == amd_fw::PspLoadStep::Bootloader);
    rig.psp.stop();
    CHECK(rig.device.live_buffers() == 0);
  }
  // Allocation failure at every point: an error each time, nothing kept after stop(); then success.
  for (uint32_t n = 0;; ++n) {
    LoadRig rig;
    const uint64_t device_before = rig.arena.live_device_allocations();
    rig.arena.fail_after(n);
    PspBootReport report;
    const PspBootError error = rig.psp.start(rig.files.views(), config(), &report);
    rig.arena.clear_failures();
    rig.psp.stop();
    CHECK(rig.device.live_buffers() == 0 && rig.arena.live_device_allocations() == device_before);
    if (error == PspBootError::kNone) break;
    CHECK(error == PspBootError::kNoMemory || error == PspBootError::kInit || error == PspBootError::kLoad);
    if (n > 64) {
      CHECK(false);
      break;
    }
  }
}

// --- step 1: GDDR6 memory training (FirmwarePspSmu 8.11) -------------------------------------------------------------------------------------

// Video memory as the training sees it: reads give a pattern of the offset (or what was written), every write is recorded.
struct TrainingVram final : amd_fw::IAmdFwVramAccess {
  struct Write {
    uint64_t offset;
    std::vector<uint8_t> bytes;
  };
  std::vector<Write> writes;
  std::vector<std::pair<uint64_t, uint64_t>> reads;
  std::map<uint64_t, std::vector<uint8_t>> contents;   // offset -> bytes the PSP "wrote"
  bool refuse_reads = false;
  bool read_vram(uint64_t offset, ByteView out) override {
    reads.push_back({offset, out.size()});
    if (refuse_reads) return false;
    auto found = contents.find(offset);
    for (uint64_t i = 0; i < out.size(); ++i) {
      out[i] = found != contents.end() && i < found->second.size() ? found->second[i] : static_cast<uint8_t>((offset + i) >> 12);
    }
    return true;
  }
  bool write_vram(uint64_t offset, ConstByteView in) override {
    writes.push_back({offset, std::vector<uint8_t>(in.data(), in.data() + in.size())});
    return true;
  }
};

void test_training() {
  const uint64_t area = (uint64_t{kVramMib} << 20) - (64ull << 20);
  const uint64_t data = area + amd_fw::kGddr6TrainingDataOffset;
  std::vector<uint8_t> trained(amd_fw::kGddr6TrainingDataBytes);
  for (size_t i = 0; i < trained.size(); ++i) trained[i] = static_cast<uint8_t>(i ^ 0x5A);
  {
    // The load options follow the request (and need the VRAM access).
    PspStartConfig c = config();
    CHECK(!navi4x_psp_load_options(c).memory_training);
    c.training.enabled = true;
    CHECK(!navi4x_psp_load_options(c).memory_training);
    TrainingVram vram;
    c.training.vram = &vram;
    CHECK(navi4x_psp_load_options(c).memory_training);
  }
  {
    LoadRig rig;
    TrainingVram vram;
    FakeNavi4xPsp& m = rig.model();
    m.on_training = [&](const FakeNavi4xPsp::Training& t) {
      if (t.long_train) vram.contents[data] = trained;
    };
    PspStartConfig c = config();
    c.training.enabled = true;
    c.training.area_offset = area;
    c.training.vram = &vram;
    PspBootReport report;
    CHECK(rig.psp.start(rig.files.views(), c, &report) == PspBootError::kNone && m.errors.empty());
    // Long training before the bootloader stages: the BIST range read, then written back whole, then the training data saved.
    CHECK(m.trainings.size() == 1 && m.trainings[0].long_train && m.trainings[0].offset == area && m.stages.size() == 5);
    CHECK(report.training_operations == (amd_fw::kTrainLong | amd_fw::kTrainSave) && report.training_status == amd_fw::PspStatus::Ok);
    CHECK(vram.reads.size() == 2 && vram.reads[0] == std::make_pair(uint64_t{0}, amd_fw::kTrainingBistBytes) &&
          vram.reads[1] == std::make_pair(data, amd_fw::kGddr6TrainingDataBytes));
    CHECK(vram.writes.size() == 1 && vram.writes[0].offset == 0 && vram.writes[0].bytes.size() == amd_fw::kTrainingBistBytes &&
          vram.writes[0].bytes[0x123456] == static_cast<uint8_t>(0x123456 >> 12));
    CHECK(rig.psp.training_cache_valid() && rig.psp.training_cache().size() == trained.size() &&
          memcmp(rig.psp.training_cache().data(), trained.data(), trained.size()) == 0);

    // Resume: RESTORE (the cache written to the area) and SHORT.
    CHECK(rig.psp.suspend() == PspBootError::kNone);
    vram.writes.clear();
    vram.reads.clear();
    c.resume = true;
    CHECK(rig.psp.start(rig.files.views(), c, &report) == PspBootError::kNone);
    CHECK(m.trainings.size() == 2 && !m.trainings[1].long_train && vram.reads.empty());
    CHECK(vram.writes.size() == 1 && vram.writes[0].offset == data && vram.writes[0].bytes == trained);
    CHECK(report.training_operations == (amd_fw::kTrainShort | amd_fw::kTrainRestore));

    // A short training that fails: kLoad at the training step, the cache distrusted, so the next resume trains long again.
    CHECK(rig.psp.suspend() == PspBootError::kNone);
    m.training_status = 0x2;
    CHECK(rig.psp.start(rig.files.views(), c, &report) == PspBootError::kLoad);
    CHECK(report.load.failed_step == amd_fw::PspLoadStep::Training && report.training_step == amd_fw::TrainingStep::Command &&
          report.training_status == amd_fw::PspStatus::CommandFailed && !rig.psp.training_cache_valid());
    m.training_status = 0;
    CHECK(rig.psp.start(rig.files.views(), c, &report) == PspBootError::kNone && m.trainings.back().long_train);
    CHECK(report.training_operations == (amd_fw::kTrainLong | amd_fw::kTrainSave | amd_fw::kTrainRestore) && rig.psp.training_cache_valid());
    // Stop forgets the cache: the next cold start trains long.
    rig.psp.stop();
    CHECK(!rig.psp.training_cache_valid() && rig.device.live_buffers() == 0);
  }
  {
    // The BIST range cannot be read: the training stops before its command and the load fails at step 1.
    LoadRig rig;
    TrainingVram vram;
    vram.refuse_reads = true;
    PspStartConfig c = config();
    c.training.enabled = true;
    c.training.area_offset = area;
    c.training.vram = &vram;
    PspBootReport report;
    CHECK(rig.psp.start(rig.files.views(), c, &report) == PspBootError::kLoad && report.training_step == amd_fw::TrainingStep::BistSave);
    CHECK(rig.model().trainings.empty() && rig.model().stages.empty() && vram.writes.empty());
    rig.psp.stop();
    CHECK(rig.device.live_buffers() == 0);
  }
  {
    // An area that is not 1 MiB aligned: refused by the training's argument check, nothing read or written.
    LoadRig rig;
    TrainingVram vram;
    PspStartConfig c = config();
    c.training.enabled = true;
    c.training.area_offset = area + 0x1000;
    c.training.vram = &vram;
    PspBootReport report;
    CHECK(rig.psp.start(rig.files.views(), c, &report) == PspBootError::kLoad && report.training_step == amd_fw::TrainingStep::Arguments);
    CHECK(vram.reads.empty() && vram.writes.empty() && rig.model().trainings.empty());
    rig.psp.stop();
  }
  // Allocation failure at every point with training on (the cache, the BIST copy): an error each time, nothing kept; then success.
  for (uint32_t n = 0;; ++n) {
    LoadRig rig;
    TrainingVram vram;
    PspStartConfig c = config();
    c.training.enabled = true;
    c.training.area_offset = area;
    c.training.vram = &vram;
    const uint64_t device_before = rig.arena.live_device_allocations();
    rig.arena.fail_after(n);
    PspBootReport report;
    const PspBootError error = rig.psp.start(rig.files.views(), c, &report);
    rig.arena.clear_failures();
    rig.psp.stop();
    CHECK(rig.device.live_buffers() == 0 && rig.arena.live_device_allocations() == device_before);
    if (error == PspBootError::kNone) {
      CHECK(rig.model().trainings.size() == 1);
      break;
    }
    CHECK(error == PspBootError::kNoMemory || error == PspBootError::kInit || error == PspBootError::kLoad);
    if (n > 64) {
      CHECK(false);
      break;
    }
  }
}

}  // namespace

// --- the RAS TA (15.8; FirmwarePspSmu.md 8.9) ----------------------------------------------------------------------------------------------

// A v2 TA file (the same container layout as the `_sos` one: descriptors of type, version, offset, size): ASD, RAS, HDCP, DTM, each image
// filled with its type number.
std::vector<uint8_t> ta_file(bool with_ras) {
  std::vector<drivertest::Navi4xPspImage> images = {{1, 0x40, 0x51}, {4, 0x40, 0x54}, {5, 0x40, 0x55}};
  if (with_ras) images.push_back({3, 0x80, 0x53});
  return drivertest::navi4x_sos_file(images);
}

RasTaConfig ras_config() {
  RasTaConfig c;
  c.enabled = true;
  c.dynamic_boot_config = true;
  c.default_ecc_enabled = true;
  c.df = true;
  c.active_umc_mask = 0xFF;
  c.vram_type = 9;
  return c;
}

// The TA side of the model: what the RAS TA saw, and what it answers.
struct RasTaModel {
  uint64_t shared = 0;
  uint32_t session = 0;
  uint8_t dgpu = 0xFF, vram_type = 0xFF;
  uint32_t umc_mask = 0, image_first = 0, image_bytes = 0;
  std::vector<std::pair<uint32_t, uint32_t>> features;   // (block, error type) of each ENABLE_FEATURES
  uint32_t gecc_get = 0, gecc_set = 0, gecc_set_value = 0xFFFF, unloads = 0;
  uint32_t boot_config = 0;               // what BOOT_CFG Get answers (GECC off)
  uint32_t init_status = 0;               // ras_status after LOAD_TA
  uint32_t feature_status[2] = {0, 0};    // ras_status of the first and second ENABLE_FEATURES

  void attach(LoadRig& rig) {
    rig.model().on_command = [this, &rig](const FakeNavi4xPsp::Command& c, uint32_t* response) {
      std::vector<std::string> errors;
      if (c.id == 0x22) {   // BOOT_CFG: timestamp, sub-command, configuration, valid bits
        if (c.body[1] == 2) {
          ++gecc_get;
          response[16] = boot_config;
        } else if (c.body[1] == 1) {
          ++gecc_set;
          gecc_set_value = c.body[2];
        }
      } else if (c.id == 1 && c.body[2] == 0x80) {   // LOAD_TA of the 0x80-byte RAS image
        const uint64_t image = uint64_t{c.body[0]} | uint64_t{c.body[1]} << 32;
        shared = uint64_t{c.body[3]} | uint64_t{c.body[4]} << 32;
        session = response[1];
        image_bytes = c.body[2];
        const uint8_t* bytes = reinterpret_cast<const uint8_t*>(rig.gart.map(image, 0x80, errors));
        if (bytes) image_first = bytes[0];
        uint8_t* b = reinterpret_cast<uint8_t*>(rig.gart.map(shared, 2064, errors));
        if (b) {
          dgpu = b[16 + 1];
          umc_mask = uint32_t{b[24]} | uint32_t{b[25]} << 8 | uint32_t{b[26]} << 16 | uint32_t{b[27]} << 24;
          vram_type = b[16 + 12];
          b[8] = static_cast<uint8_t>(init_status);
        }
      } else if (c.id == 3 && session != 0 && c.body[0] == session) {   // INVOKE_CMD on the RAS session
        uint8_t* b = reinterpret_cast<uint8_t*>(rig.gart.map(shared, 2064, errors));
        if (b && c.body[1] == 0) {
          const uint32_t block = uint32_t{b[16]}, type = uint32_t{b[20]};
          b[8] = static_cast<uint8_t>(feature_status[features.size() < 2 ? features.size() : 1]);
          features.push_back({block, type});
        }
      } else if (c.id == 2 && session != 0 && c.body[0] == session) {
        ++unloads;
      }
    };
  }
};

void test_ras_ta() {
  const std::vector<uint8_t> with_ras = ta_file(true), without_ras = ta_file(false);
  {
    LoadRig rig;
    RasTaModel ta;
    ta.attach(rig);
    PspFiles files = rig.files.views();
    files.ta = view(with_ras);
    PspStartConfig c = config();
    c.ras = ras_config();
    PspBootReport report;
    CHECK(rig.psp.start(files, c, &report) == PspBootError::kNone && rig.model().errors.empty());
    CHECK(report.ras == RasTaState::kRunning && rig.psp.ras_ta() != nullptr);
    // GECC: off now, ECC on by default with UMC RAS: enabled for the next boot.
    CHECK(ta.gecc_get == 1 && ta.gecc_set == 1 && ta.gecc_set_value == 1 && report.gecc == amd_fw::GeccAction::Enable);
    // LOAD_TA with the RAS image and the init flags of a discrete GPU.
    CHECK(ta.image_bytes == 0x80 && ta.image_first == 3 && ta.dgpu == 1 && ta.umc_mask == 0xFF && ta.vram_type == 9);
    // The UMC and DF uncorrectable-error features (block 0 and 8, error type 4).
    CHECK(ta.features == (std::vector<std::pair<uint32_t, uint32_t>>{{0, 4}, {8, 4}}));
    CHECK(report.ras_features == (kRasFeatureUmc | kRasFeatureDf) && rig.psp.ras_features() == report.ras_features);
    // The loader still starts HDCP and DTM itself.
    CHECK(report.load.tas_loaded >= 2);
    // Suspend: the RAS TA unloaded first; resume starts it again (GECC already on: no Set).
    CHECK(rig.psp.suspend() == PspBootError::kNone && ta.unloads == 1 && rig.psp.ras_ta() == nullptr && rig.psp.ras_features() == 0);
    ta.boot_config = 1;
    ta.features.clear();
    c.resume = true;
    CHECK(rig.psp.start(files, c, &report) == PspBootError::kNone && report.ras == RasTaState::kRunning);
    CHECK(ta.gecc_get == 2 && ta.gecc_set == 1 && report.gecc == amd_fw::GeccAction::None && ta.features.size() == 2);
    rig.psp.stop();
    CHECK(ta.unloads == 2 && rig.device.live_buffers() == 0);
  }
  {   // Not asked for, no TA file, no RAS image: nothing loaded, the load itself fine.
    LoadRig rig;
    RasTaModel ta;
    ta.attach(rig);
    PspFiles files = rig.files.views();
    files.ta = view(with_ras);
    PspBootReport report;
    CHECK(rig.psp.start(files, config(), &report) == PspBootError::kNone && report.ras == RasTaState::kOff && ta.image_bytes == 0);
    rig.psp.stop();
    PspStartConfig c = config();
    c.ras = ras_config();
    CHECK(rig.psp.start(rig.files.views(), c, &report) == PspBootError::kNone && report.ras == RasTaState::kNoImage);
    rig.psp.stop();
    files.ta = view(without_ras);
    CHECK(rig.psp.start(files, c, &report) == PspBootError::kNone && report.ras == RasTaState::kNoImage && rig.psp.ras_ta() == nullptr);
    CHECK(ta.gecc_get == 0);   // the GECC step belongs to the RAS TA bring-up
  }
  {   // No dynamic boot configuration: no BOOT_CFG at all. The TA refuses its init: unloaded, RAS without the TA, the load fine.
    LoadRig rig;
    RasTaModel ta;
    ta.attach(rig);
    ta.init_status = 1;
    PspFiles files = rig.files.views();
    files.ta = view(with_ras);
    PspStartConfig c = config();
    c.ras = ras_config();
    c.ras.dynamic_boot_config = false;
    PspBootReport report;
    CHECK(rig.psp.start(files, c, &report) == PspBootError::kNone && rig.psp.running());
    CHECK(report.ras == RasTaState::kLoadFailed && report.ras_outcome.result == amd_fw::RasResult::TaStatus && ta.unloads == 1);
    CHECK(ta.gecc_get == 0 && ta.gecc_set == 0 && rig.psp.ras_ta() == nullptr && rig.psp.ras_features() == 0);
  }
  {   // The DF feature refused: UMC alone; without DF coverage only UMC is asked for.
    LoadRig rig;
    RasTaModel ta;
    ta.attach(rig);
    ta.feature_status[1] = 1;
    PspFiles files = rig.files.views();
    files.ta = view(with_ras);
    PspStartConfig c = config();
    c.ras = ras_config();
    PspBootReport report;
    CHECK(rig.psp.start(files, c, &report) == PspBootError::kNone && report.ras == RasTaState::kRunning);
    CHECK(report.ras_features == kRasFeatureUmc && ta.features.size() == 2 && report.ras_outcome.result == amd_fw::RasResult::TaStatus);
    CHECK(rig.psp.suspend() == PspBootError::kNone);
    ta.features.clear();
    ta.feature_status[1] = 0;
    c.ras.df = false;
    c.resume = true;
    CHECK(rig.psp.start(files, c, &report) == PspBootError::kNone && report.ras_features == kRasFeatureUmc && ta.features.size() == 1);
  }
}

int main() {
  test_segments_and_smn();
  test_buffers();
  test_plan();
  test_toc_file();
  test_file_set();
  test_load();
  test_load_v5_and_unified();
  test_video_loads();
  test_load_failures();
  test_training();
  test_ras_ta();
  if (g_failed) {
    printf("AmdNavi4xPspTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi4xPspTest: all passed\n");
  return 0;
}
