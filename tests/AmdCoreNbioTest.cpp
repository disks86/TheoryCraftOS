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

// Host test of the amdgpu core's block list (AmdgpuCore.md 1.4, AmdgpuCore.IpBlocks.md) and NBIO programming (7.6, 6.9) against a register
// model: the block order on bare metal and on a VF, the SMC position by load method, optional and required blocks, UVD/VCE against VCN,
// harvested VCN; the generated NBIO layouts, the remap, apertures, doorbell ranges and S2A entries, the interrupt control, and the failure
// paths that must write nothing.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeAmdCoreDevice.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreBlocks.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreNbio.hpp"

using namespace hardware::amd_core;
using amdcoretest::FakeAmdCoreDevice;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void add(DiscoveryTable& t, Ip ip, IpVersion v) {
  IpEntry& e = t.entries[t.entry_count++];
  e.hw_id = kIpHardwareId[static_cast<uint32_t>(ip)];
  e.version = v;
}

DiscoveryTable navi31() {
  DiscoveryTable t;
  t.valid = true;
  add(t, Ip::kGc, IpVersion{11, 0, 0});
  add(t, Ip::kOsssys, IpVersion{6, 0, 0});
  add(t, Ip::kMp0, IpVersion{13, 0, 0});
  add(t, Ip::kMp1, IpVersion{13, 0, 0});
  add(t, Ip::kDce, IpVersion{3, 2, 0});
  add(t, Ip::kSdma0, IpVersion{6, 0, 0});
  add(t, Ip::kVcn, IpVersion{4, 0, 0});
  add(t, Ip::kNbio, IpVersion{4, 3, 0});
  return t;
}

std::vector<BlockGroup> groups(const BlockList& l) {
  std::vector<BlockGroup> g;
  for (const BlockEntry& b : l.view()) g.push_back(b.group);
  return g;
}

void test_block_list() {
  using G = BlockGroup;
  DiscoveryTable t = navi31();
  HarvestState h;
  BlockList l;
  BlockListResult r = build_block_list(t, h, BlockListOptions{}, &l);
  CHECK(r.error == BlockListError::kNone);
  CHECK(groups(l) == std::vector<G>({G::kCommon, G::kGmc, G::kIh, G::kPsp, G::kSmu, G::kDisplay, G::kGc, G::kSdma, G::kMm, G::kMes}));
  CHECK(strcmp(l.find(G::kCommon)->implementation, "soc21_common") == 0);
  CHECK(strcmp(l.find(G::kGmc)->implementation, "gmc_v11_0") == 0);
  CHECK(strcmp(l.find(G::kIh)->implementation, "ih_v6_0") == 0);
  CHECK(strcmp(l.find(G::kPsp)->implementation, "psp_v13_0") == 0);
  CHECK(strcmp(l.find(G::kSmu)->implementation, "smu_v13_0") == 0);
  CHECK(strcmp(l.find(G::kDisplay)->implementation, "dm") == 0);
  CHECK(strcmp(l.find(G::kGc)->implementation, "gfx_v11_0") == 0);
  CHECK(strcmp(l.find(G::kSdma)->implementation, "sdma_v6_0") == 0);
  CHECK(strcmp(l.find(G::kMm)->implementation, "vcn_v4_0, jpeg_v4_0") == 0);
  CHECK(strcmp(l.find(G::kMes)->implementation, "mes_v11_0") == 0);
  CHECK(l.find(G::kRas) == nullptr);
  // A VF: PSP before IH.
  BlockListOptions vf;
  vf.virtual_function = true;
  CHECK(build_block_list(t, h, vf, &l).error == BlockListError::kNone);
  CHECK(groups(l)[2] == G::kPsp && groups(l)[3] == G::kIh);
  // Direct loading: the SMC after RAS (and after SDMA here, where there is no RAS).
  BlockListOptions direct;
  direct.load_method = FirmwareLoadMethod::kDirect;
  CHECK(build_block_list(t, h, direct, &l).error == BlockListError::kNone);
  CHECK(groups(l) == std::vector<G>({G::kCommon, G::kGmc, G::kIh, G::kPsp, G::kDisplay, G::kGc, G::kSdma, G::kSmu, G::kMm, G::kMes}));
  // Harvested VCN: no multimedia block.
  h.vcn_jpeg_disabled = true;
  CHECK(build_block_list(t, h, BlockListOptions{}, &l).error == BlockListError::kNone);
  CHECK(l.find(G::kMm) == nullptr);
  h = HarvestState{};
  // An unknown display version is left out; an unknown GC version stops the build at COMMON.
  t.entries[4].version = IpVersion{9, 9, 9};
  CHECK(build_block_list(t, h, BlockListOptions{}, &l).error == BlockListError::kNone);
  CHECK(l.find(G::kDisplay) == nullptr);
  t = navi31();
  t.entries[0].version = IpVersion{11, 9, 0};
  BlockList untouched;
  untouched.count = 3;
  r = build_block_list(t, h, BlockListOptions{}, &untouched);
  CHECK(r.error == BlockListError::kUnknownVersion && r.failed_group == G::kCommon && r.failed_ip == Ip::kGc);
  CHECK(r.failed_version.minor == 9 && untouched.count == 3);   // output untouched on failure
  t = navi31();
  t.entries[5].version = IpVersion{6, 9, 0};   // SDMA
  r = build_block_list(t, h, BlockListOptions{}, &l);
  CHECK(r.error == BlockListError::kUnknownVersion && r.failed_group == G::kSdma);
  // No GC at all.
  DiscoveryTable empty;
  CHECK(build_block_list(empty, h, BlockListOptions{}, &l).error == BlockListError::kNoGc);
  // An APU of the GC 11.5 generation: VPE, UMSCH_MM (on VCN 4.0.5), ISP.
  t = navi31();
  t.entries[0].version = IpVersion{11, 5, 0};
  t.entries[2].version = IpVersion{14, 0, 0};
  t.entries[3].version = IpVersion{14, 0, 0};
  t.entries[6].version = IpVersion{4, 0, 5};
  add(t, Ip::kVpe, IpVersion{6, 1, 0});
  add(t, Ip::kIsp, IpVersion{4, 1, 0});
  CHECK(build_block_list(t, h, BlockListOptions{}, &l).error == BlockListError::kNone);
  CHECK(groups(l) == std::vector<G>({G::kCommon, G::kGmc, G::kIh, G::kPsp, G::kSmu, G::kDisplay, G::kGc, G::kSdma, G::kMm, G::kMes, G::kVpe,
                                     G::kUmschMm, G::kIsp}));
  CHECK(strcmp(l.find(G::kMm)->implementation, "vcn_v4_0_5, jpeg_v4_0_5") == 0);
  CHECK(strcmp(l.find(G::kVpe)->implementation, "vpe_v6_1") == 0);
  // GC 9.4.3: RAS on MP0 13.0.6, no MES; GC 12.1: UALINK.
  t = navi31();
  t.entries[0].version = IpVersion{9, 4, 3};
  t.entries[1].version = IpVersion{4, 4, 2};
  t.entries[2].version = IpVersion{13, 0, 6};
  t.entries[3].version = IpVersion{13, 0, 6};
  t.entries[5].version = IpVersion{4, 4, 2};
  t.entries[6].version = IpVersion{4, 0, 3};
  CHECK(build_block_list(t, h, BlockListOptions{}, &l).error == BlockListError::kNone);
  CHECK(l.find(G::kRas) && !l.find(G::kMes));
  CHECK(strcmp(l.find(G::kGc)->implementation, "gfx_v9_4_3") == 0);
  CHECK(strcmp(l.find(G::kSdma)->implementation, "sdma_v4_4_2") == 0);
  t = navi31();
  t.entries[0].version = IpVersion{12, 1, 0};
  t.entries[1].version = IpVersion{7, 1, 0};
  t.entries[2].version = IpVersion{15, 0, 8};
  t.entries[3].version = IpVersion{15, 0, 8};
  t.entries[4].version = IpVersion{12, 1, 0};   // as DCE: not a DCE version -> no display
  t.entries[5].version = IpVersion{7, 1, 0};
  t.entries[6].version = IpVersion{5, 0, 1};
  CHECK(build_block_list(t, h, BlockListOptions{}, &l).error == BlockListError::kNone);
  CHECK(l.find(G::kUalink) && strcmp(l.find(G::kMes)->implementation, "mes_v12_1") == 0 && l.find(G::kRas));
  CHECK(strcmp(l.find(G::kCommon)->implementation, "soc_v1_0_common") == 0);
  // UVD 7.0 (Vega-style table): UVD and VCE rather than VCN.
  t = navi31();
  t.entries[0].version = IpVersion{9, 0, 1};
  t.entries[1].version = IpVersion{4, 0, 0};
  t.entries[2].version = IpVersion{9, 0, 0};
  t.entries[3].version = IpVersion{9, 0, 0};
  t.entries[5].version = IpVersion{4, 0, 0};
  t.entries[6].version = IpVersion{7, 0, 0};   // hardware ID 12 entry at a UVD version
  add(t, Ip::kVce, IpVersion{4, 0, 0});
  CHECK(build_block_list(t, h, BlockListOptions{}, &l).error == BlockListError::kNone);
  uint32_t mm = 0;
  for (const BlockEntry& b : l.view()) mm += b.group == G::kMm;
  CHECK(mm == 2);
  CHECK(find_implementation(G::kMm, Ip::kUvd, IpVersion{7, 0, 0}) != nullptr);
  CHECK(find_implementation(G::kMm, Ip::kUvd, IpVersion{7, 1, 0}) == nullptr);
  CHECK(find_implementation(G::kGc, Ip::kGc, IpVersion{11, 0, 3, 2, 1}) != nullptr);   // variant and sub-revision ignored
}

constexpr uint32_t kNbioBases[] = {0x0000, 0x0014, 0x0D20, 0x10000, 0x0, 0x0};   // NBIO segments 0 to 5 (word units)

void test_nbio_tables() {
  CHECK(nbio_layout(IpVersion{4, 3, 0}) == &reg::kNbio43);
  CHECK(nbio_layout(IpVersion{7, 11, 3}) == &reg::kNbio711);
  CHECK(nbio_layout(IpVersion{6, 3, 1}) == &reg::kNbif631);
  CHECK(nbio_layout(IpVersion{2, 3, 2}) == &reg::kNbio23);
  CHECK(nbio_layout(IpVersion{7, 9, 0}) == nullptr);
  CHECK(nbio_ih_doorbell_count(IpVersion{2, 3, 0}) == 2 && nbio_ih_doorbell_count(IpVersion{7, 11, 5}) == 2);
  CHECK(nbio_ih_doorbell_count(IpVersion{6, 1, 0}) == 6);
  CHECK(nbio_ih_doorbell_count(IpVersion{7, 4, 0}) == 8 && nbio_ih_doorbell_count(IpVersion{7, 9, 0}) == 8);
  CHECK(nbio_ih_doorbell_count(IpVersion{5, 0, 0}) == 0);
  // The generated layouts carry the document's offsets and fields.
  CHECK(reg::kNbio72.doorbell_aper_en.segment == 2 && reg::kNbio72.doorbell_aper_en.offset == 0x00C0);
  CHECK(!reg::kNbio61.doorbell_aper_en.present() && !reg::kNbio70.selfring_cntl.present());
  CHECK(reg::kNbio77.interrupt_cntl.segment == 5 && reg::kNbio77.interrupt_cntl.offset == 0x8E11);
  CHECK(reg::kNbio711.remap_hdp_mem_flush.segment == 5 && reg::kNbio711.remap_hdp_mem_flush.offset == 0x8E4D);
  CHECK(reg::kNbio43.s2a_entry1.offset == 0x4F7641 && reg::kNbio43.s2a_entry1_range_offset.shift == 7 &&
        reg::kNbio43.s2a_entry1_range_offset.bits == 10 && reg::kNbio43.s2a_entry1_awaddr_31_28_value.shift == 28);
  CHECK(reg::kNbio77.csdma_range_size.bits == 8 && reg::kNbio77.vcn0_range_offset.shift == 2);
  CHECK(reg::kNbio61.interrupt_cntl_ih_req_nonsnoop_en.shift == 3);
}

void test_nbio_programming() {
  FakeAmdCoreDevice dev(0x20000);
  drivertest::FakeDriverTime time;
  AmdCoreMmio mmio(dev.bar, time);
  AmdCoreNbio nbio(mmio, reg::kNbio77, ArrayView<const uint32_t>(kNbioBases, 4));
  const uint32_t s2 = 0x0D20;
  // Remap.
  CHECK(nbio.remap_hdp(0x7F000) == NbioStatus::kOk);
  CHECK(dev.bar.peek((s2 + 0x012D) * 4) == 0x7F000 && dev.bar.peek((s2 + 0x012E) * 4) == 0x7F004);
  dev.bar.clear_log();
  CHECK(nbio.remap_hdp(0x7F002) == NbioStatus::kBadValue);
  CHECK(nbio.remap_hdp(0x80000) == NbioStatus::kBadValue);   // beyond bits 18:2
  CHECK(dev.bar.write_count() == 0);
  // Doorbell aperture (read-modify-write of bit 0).
  dev.bar.poke((s2 + 0x00C0) * 4, 0xF0);
  CHECK(nbio.enable_doorbell_aperture(true) == NbioStatus::kOk);
  CHECK(dev.bar.peek((s2 + 0x00C0) * 4) == 0xF1);
  CHECK(nbio.enable_doorbell_aperture(false) == NbioStatus::kOk);
  CHECK(dev.bar.peek((s2 + 0x00C0) * 4) == 0xF0);
  // Self-ring aperture: bases, then CNTL = EN | MODE.
  dev.bar.clear_log();
  CHECK(nbio.set_selfring_aperture(true, 0x12'3456'7000ull) == NbioStatus::kOk);
  CHECK(dev.bar.wrote_exactly({{(s2 + 0x00F4) * 4, 0x34567000}, {(s2 + 0x00F3) * 4, 0x12}, {(s2 + 0x00F5) * 4, 0x3}}));
  CHECK(nbio.set_selfring_aperture(false, 0) == NbioStatus::kOk);
  CHECK(dev.bar.peek((s2 + 0x00F5) * 4) == 0);
  // Doorbell ranges in segment 3 (OFFSET at bit 2, SIZE at 16); NEED_DEDUCT (bit 21 of VCN0) is kept.
  const uint32_t vcn0 = 0x10000 + 0x4F0AF3;
  dev.smn[uint64_t{vcn0} * 4] = 1u << 21;   // beyond the BAR: reached through the PCIE pair
  CHECK(nbio.set_doorbell_range(DoorbellRange::kVcn0, 0x100, 8) == NbioStatus::kOk);
  CHECK(dev.smn[uint64_t{vcn0} * 4] == ((1u << 21) | (0x100u << 2) | (8u << 16)));
  CHECK(nbio.set_doorbell_range(DoorbellRange::kVcn0, 0, 0) == NbioStatus::kOk);   // disable: SIZE 0, OFFSET kept
  CHECK(dev.smn[uint64_t{vcn0} * 4] == ((1u << 21) | (0x100u << 2)));
  const uint32_t csdma = 0x10000 + 0x4F0AFB;
  CHECK(nbio.set_doorbell_range(DoorbellRange::kCsdma, 0x3FF, 0xFF) == NbioStatus::kOk);   // 8-bit size on CSDMA
  CHECK(dev.smn[uint64_t{csdma} * 4] == ((0x3FFu << 2) | (0xFFu << 16)));
  dev.bar.clear_log();
  CHECK(nbio.set_doorbell_range(DoorbellRange::kSdma0, 0x400, 2) == NbioStatus::kBadValue);   // offset needs 11 bits
  CHECK(nbio.set_doorbell_range(DoorbellRange::kSdma0, 0x10, 32) == NbioStatus::kBadValue);   // size needs 6 bits
  CHECK(nbio.set_doorbell_range(DoorbellRange::kSdma1, 0x10, 2) == NbioStatus::kAbsent);      // no SDMA1 range on 7.7
  CHECK(nbio.set_doorbell_range(DoorbellRange::kMmsch0, 0x10, 2) == NbioStatus::kAbsent);
  CHECK(dev.bar.write_count() == 0);
  // IH: two doorbells through BIF_IH_DOORBELL_RANGE.
  CHECK(nbio.set_ih_doorbells(0x0C, nbio_ih_doorbell_count(IpVersion{7, 7, 0}), true) == NbioStatus::kOk);
  CHECK(dev.smn[uint64_t{0x10000 + 0x4F0AF2} * 4] == ((0x0Cu << 2) | (2u << 16)));
  CHECK(nbio.set_s2a_ih(0x0C, true) == NbioStatus::kAbsent);
  CHECK(nbio.set_s2a_sdma0(0x10, 2) == NbioStatus::kAbsent);
  // Interrupt control (7.7: segment 5, which these bases do not cover).
  CHECK(nbio.program_interrupt_control(0x1000) == NbioStatus::kAbsent);
  AmdCoreNbio nbio5(mmio, reg::kNbio77, ArrayView<const uint32_t>(kNbioBases, 6));
  dev.bar.poke(uint64_t{0x8E11} * 4, 0xFFFF);
  CHECK(nbio5.program_interrupt_control(0xAB'CDEF'0100ull) == NbioStatus::kOk);
  CHECK(dev.bar.peek(uint64_t{0x8E12} * 4) == 0xABCDEF01u);
  CHECK(dev.bar.peek(uint64_t{0x8E11} * 4) == (0xFFFFu & ~1u & ~8u));
  dev.bar.clear_log();
  CHECK(nbio5.program_interrupt_control(0x1080) == NbioStatus::kBadValue);           // not 256-byte aligned
  CHECK(nbio5.program_interrupt_control(uint64_t{1} << 40) == NbioStatus::kBadValue);   // does not fit
  CHECK(dev.bar.write_count() == 0);
  CHECK(nbio5.memsize_word() == s2 + 0x00C3);
  AmdCoreNbio none(mmio, reg::kNbio77, ArrayView<const uint32_t>(kNbioBases, 2));
  CHECK(none.memsize_word() == reg::kAbsent);
  // A base that would wrap.
  const uint32_t huge[] = {0, 0, 0xFFFFFF00u};
  AmdCoreNbio wrap(mmio, reg::kNbio77, ArrayView<const uint32_t>(huge, 3));
  CHECK(wrap.remap_hdp(0x7F000) == NbioStatus::kAbsent);
}

void test_nbio_s2a() {
  FakeAmdCoreDevice dev(0x20000);
  drivertest::FakeDriverTime time;
  AmdCoreMmio mmio(dev.bar, time);
  const uint32_t bases[] = {0, 0x14, 0xD20, 0x10000};
  AmdCoreNbio nbio(mmio, reg::kNbio43, ArrayView<const uint32_t>(bases, 4));
  const uint64_t e1 = uint64_t{0x10000 + 0x4F7641} * 4, e2 = uint64_t{0x10000 + 0x4F7642} * 4;
  dev.smn[e1] = 1u << 6;   // FENCE_ENABLE kept
  CHECK(nbio.set_ih_doorbells(0x0C, 8, true) == NbioStatus::kOk);
  CHECK(dev.smn[e1] == ((1u << 6) | 1u | (0x0Cu << 7) | (8u << 17)));
  CHECK(nbio.set_s2a_ih(0x0C, false) == NbioStatus::kOk);
  CHECK(dev.smn[e1] == ((1u << 6) | (0x0Cu << 7)));
  CHECK(nbio.set_s2a_sdma0(0xE0, 16) == NbioStatus::kOk);
  CHECK(dev.smn[e2] == (1u | (0xEu << 1) | (0xE0u << 7) | (16u << 17) | (3u << 28)));
  CHECK(nbio.set_s2a_sdma0(0, 0) == NbioStatus::kOk);
  CHECK(dev.smn[e2] == ((0xEu << 1) | (0xE0u << 7) | (3u << 28)));
  dev.bar.clear_log();
  CHECK(nbio.set_s2a_sdma0(0x400, 2) == NbioStatus::kBadValue);
  CHECK(nbio.set_s2a_sdma0(0x10, 256) == NbioStatus::kBadValue);
  CHECK(dev.bar.write_count() == 0);
  CHECK(nbio.set_doorbell_range(DoorbellRange::kIh, 0x0C, 8) == NbioStatus::kAbsent);   // no BIF ranges on 4.3
  // NBIF 6.3: S2A for the IH, no SDMA entry (that is NBIO 4.3 only).
  AmdCoreNbio nbif(mmio, reg::kNbif631, ArrayView<const uint32_t>(bases, 4));
  CHECK(nbif.set_ih_doorbells(0x0C, 8, true) == NbioStatus::kOk);
  CHECK(dev.bar.peek(uint64_t{0xD20 + 0x01CC} * 4) == (1u | (0x0Cu << 7) | (8u << 17)));
  CHECK(nbif.set_s2a_sdma0(0xE0, 16) == NbioStatus::kAbsent);
}

}  // namespace

int main() {
  test_block_list();
  test_nbio_tables();
  test_nbio_programming();
  test_nbio_s2a();
  if (g_failed) {
    printf("AmdCoreNbioTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdCoreNbioTest: all passed\n");
  return 0;
}
