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

}  // namespace

int main() {
  test_segments_and_smn();
  test_buffers();
  test_plan();
  test_toc_file();
  test_file_set();
  test_load();
  test_load_v5_and_unified();
  test_load_failures();
  if (g_failed) {
    printf("AmdNavi4xPspTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi4xPspTest: all passed\n");
  return 0;
}
