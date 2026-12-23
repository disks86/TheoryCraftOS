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

// Identification and chip facts of the Gen7 unit (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md sections 1, 3, 9, 10, 11) and checks
// of the generated tables against values written out by hand from the documents.
#include <stdio.h>
#include <initializer_list>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Formats.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7GoldenState.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Layouts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Registers.hpp"

using namespace hardware::intel_gen7;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

PciIdentity gpu(uint16_t device, uint8_t revision = 0) {
  PciIdentity p;
  p.vendor = kIntelVendor;
  p.device = device;
  p.revision = revision;
  p.class_code = 0x03;
  p.subclass = 0x00;
  p.bus = 0;
  p.slot = 2;
  p.function = 0;
  return p;
}

void test_identify_ivy_bridge_and_bay_trail() {
  Gen7Variant v;
  CHECK(identify(gpu(0x0156), &v) == IdentifyResult::Ok && v.ivb() && v.tier == 1 && v.package == Package::IvbMobile && v.chip == Chip::IvbGt1);
  CHECK(identify(gpu(0x0166), &v) == IdentifyResult::Ok && v.tier == 2 && v.chip == Chip::IvbGt2 && v.package == Package::IvbMobile);
  CHECK(identify(gpu(0x015a), &v) == IdentifyResult::Ok && v.tier == 1 && v.package == Package::IvbDesktop);
  CHECK(identify(gpu(0x016a, 9), &v) == IdentifyResult::Ok && v.tier == 2 && !v.no_display && v.revision == 9);
  for (uint16_t id : {0x0f30, 0x0f31, 0x0f32, 0x0f33, 0x0155, 0x0157}) {
    CHECK(identify(gpu(id), &v) == IdentifyResult::Ok && v.byt() && v.chip == Chip::BayTrail && v.tier == 1);
  }
  // The Quanta board: the same ID with its subsystem has no display; another subsystem is a normal GT2.
  PciIdentity q = gpu(0x016a);
  q.subsystem_vendor = 0x152d;
  q.subsystem_device = 0x8990;
  CHECK(identify(q, &v) == IdentifyResult::Ok && v.no_display && v.chip == Chip::IvbGt2);
  q.subsystem_device = 0x8991;
  CHECK(identify(q, &v) == IdentifyResult::Ok && !v.no_display);
  PciIdentity q2 = gpu(0x0166);
  q2.subsystem_vendor = 0x152d;
  q2.subsystem_device = 0x8990;
  CHECK(identify(q2, &v) == IdentifyResult::Ok && !v.no_display);   // only device 0x016a
}

void test_identify_haswell() {
  Gen7Variant v;
  // Section 1: high byte 0x04 / 0x0a / 0x0c / 0x0d, tier in bits 7:4, low nibble 2, 6, a, b, e.
  uint32_t count = 0;
  for (uint16_t high : {0x04, 0x0a, 0x0c, 0x0d}) {
    for (uint16_t tier = 0; tier < 3; ++tier) {
      for (uint16_t low : {0x2, 0x6, 0xa, 0xb, 0xe}) {
        const uint16_t id = static_cast<uint16_t>((high << 8) | (tier << 4) | low);
        CHECK(identify(gpu(id), &v) == IdentifyResult::Ok);
        CHECK(v.hsw() && v.tier == tier + 1);
        const Package want = high == 0x04 ? Package::HswDesktop
                             : high == 0x0a ? (low == 0xe ? Package::HswUlx : Package::HswUlt)
                             : high == 0x0c ? Package::HswSdv : Package::HswCrw;
        CHECK(v.package == want);
        CHECK(v.chip == (tier == 0 ? Chip::HswGt1 : tier == 1 ? Chip::HswGt2 : Chip::HswGt3));
        ++count;
      }
    }
  }
  CHECK(count == 60);
  CHECK(doc::kPciIdCount == 60 + 6 + 6);   // Haswell, Ivy Bridge, Bay Trail (Mesa's two extra IDs included)
  // Neighbours that are not Gen7.
  for (uint16_t id : {0x0403, 0x0432, 0x0a0c, 0x0102, 0x0f34, 0x1602, 0x0000, 0xffff}) CHECK(identify(gpu(id), &v) == IdentifyResult::UnknownDevice);
}

void test_identify_rejects() {
  Gen7Variant v;
  v.device_id = 0x1234;
  PciIdentity p = gpu(0x0166);
  p.vendor = 0x1002;
  CHECK(identify(p, &v) == IdentifyResult::NotIntel && v.device_id == 0x1234);
  p = gpu(0x0166);
  p.class_code = 0x04;
  CHECK(identify(p, &v) == IdentifyResult::NotDisplay);
  p = gpu(0x0166);
  p.subclass = 0x02;
  CHECK(identify(p, &v) == IdentifyResult::NotDisplay);
  p = gpu(0x0166);
  p.subclass = 0x80;
  CHECK(identify(p, &v) == IdentifyResult::Ok);
  p = gpu(0x0166);
  p.slot = 3;
  CHECK(identify(p, &v) == IdentifyResult::WrongLocation);
  p = gpu(0x0166);
  p.bus = 1;
  CHECK(identify(p, &v) == IdentifyResult::WrongLocation);
  p = gpu(0x0166);
  p.function = 1;
  CHECK(identify(p, &v) == IdentifyResult::WrongLocation);
  CHECK(strcmp(identify_result_name(IdentifyResult::UnknownDevice), "not a Gen7 device ID") == 0);
}

void test_facts() {
  Gen7Variant ivb, byt, hsw1, hsw3;
  CHECK(variant_of_device(0x0166, &ivb) && variant_of_device(0x0f31, &byt) && variant_of_device(0x0402, &hsw1) && variant_of_device(0x0d22, &hsw3));
  const Gen7Facts fi = facts(ivb), fb = facts(byt), f1 = facts(hsw1), f3 = facts(hsw3);
  CHECK(fi.graphics_version == 700 && fb.graphics_version == 700 && f1.graphics_version == 750);
  CHECK(!fi.engines.video_enhance && !fb.engines.video_enhance && f1.engines.video_enhance);
  CHECK(fi.llc && !fb.llc && f1.llc);
  CHECK(fi.ggtt_coherent && !fb.ggtt_coherent);
  CHECK(fi.rc6p && !fb.rc6p && !f1.rc6p);
  CHECK(fi.l3_parity_slices == 1 && fb.l3_parity_slices == 0 && f1.l3_parity_slices == 1 && f3.l3_parity_slices == 2);
  CHECK(fi.fence_count == 32 && fb.fence_count == 16 && f1.fence_count == 32);
  CHECK(fi.dma_address_bits == 40 && f1.dma_address_bits == 39);
  CHECK(fi.timestamp_hz == 12'500'000);
  CHECK(fi.push_constant_kib == 16 && f1.push_constant_kib == 16 && f3.push_constant_kib == 32);
  CHECK(fi.l3_high_priority_credits == 3 && f1.l3_high_priority_credits == 4);
  CHECK(fi.l3_general_priority_credits == 7 && fb.l3_general_priority_credits == 0xd && f1.l3_general_priority_credits == 0xc);

  // Section 3.
  CHECK(resources(ivb).eus == 12 && resources(ivb).threads_per_eu == 8 && resources(ivb).max_ps_threads == 172);
  CHECK(resources(byt).eus == 4 && resources(byt).l3_banks == 1);
  CHECK(resources(hsw3).eus == 40 && resources(hsw3).slices == 2 && resources(hsw3).max_ps_threads == 408);
  CHECK(compute_threads(ivb) == 64 && compute_threads(hsw3) == 280);
  // Section 11.
  CHECK(urb_limits(ivb).max_entries[0] == 704 && urb_limits(byt).max_entries[0] == 512 && urb_limits(hsw3).min_entries[0] == 64);
  CHECK(l3_configs(ivb).size() == 14 && l3_configs(byt).size() == 8 && l3_configs(hsw1).size() == 14);
  CHECK(l3_configs(byt)[0].ways[doc::kUrb] == 64 && l3_configs(byt)[0].ways[doc::kRo] == 32);
  for (const doc::L3Config& c : doc::kL3ConfigsIvbHsw) {
    uint32_t sum = 0;
    for (uint8_t w : c.ways) sum += w;
    CHECK(sum == 64);   // Ivy Bridge / Haswell L3: 64 ways per bank group in every configuration
  }
  // Section 10.
  CHECK(clear_parameters(byt).threads == 36 && !clear_parameters(byt).haswell_kernel);
  CHECK(clear_parameters(hsw3).threads == 280 && clear_parameters(hsw3).width == 1024 && clear_parameters(hsw3).haswell_kernel);

  const hardware::intel_mem::IntelMemDevice di = mem_device(ivb), db = mem_device(byt), dh = mem_device(hsw1);
  CHECK(di.platform == hardware::intel_mem::Platform::IvyBridge && di.graphics_version == 700);
  CHECK(db.platform == hardware::intel_mem::Platform::Valleyview);
  CHECK(dh.platform == hardware::intel_mem::Platform::Haswell && dh.graphics_version == 750 && !dh.has_edram);
  Gen7Variant crw = hsw3;
  crw.edram = true;
  CHECK(mem_device(crw).has_edram);
  ivb.edram = true;   // only Haswell has eDRAM
  CHECK(!mem_device(ivb).has_edram);
  CHECK(engine_set(ivb).video_enhance == 0 && engine_set(hsw1).video_enhance == 1 && engine_set(byt).copy == 1);
}

void test_generated_tables() {
  using namespace hardware::intel_gen7;
  // Registers companion against section 5 of the main document.
  CHECK(reg::kGen7L3sqcreg1 == 0xb010 && reg::kGen7L3cntlreg2 == 0xb020 && reg::kGen7L3cntlreg3 == 0xb024);
  CHECK(reg::kHswScratch1 == 0xb038 && reg::kHswRowChicken3 == 0xe49c && reg::kGen7HalfSliceChicken1 == 0xe100);
  CHECK(reg::kGen6Gdrst == 0x941c && reg::kFpgaDbg == 0x42300 && reg::kClaimEr == 0x182028 && reg::kVlvGunitClockGate == 0x182060);
  CHECK(reg::kMchSskpd == 0x145d10 && reg::kGen6RpStateCap == 0x145998);
  CHECK(reg::kRingPpDirBase == 0x228 && reg::kRingModeGen7 == 0x29c && reg::kRingPsmiCtl == 0x50 && reg::kRingMiMode == 0x9c);
  CHECK(reg::gen7_l3log(1, 31) == 0xb070 + 0x200 + 124 && reg::gen7_l3cderrst1(1) == 0xb208 && reg::gen7_so_write_offset(3) == 0x528c);
  CHECK(reg::kParserRowCount == 71);
  uint32_t blitter = 0;
  for (const reg::ParserRow& r : reg::kParserRows) blitter += r.table == reg::ParserTable::Gen7Blitter;
  CHECK(blitter > 0);

  // Commands companion.
  CHECK(layout::gen7::pipe_control::kHeader == 0x7a000000 && layout::gen7::pipe_control::kTlbInvalidate.mask() == (1u << 18));
  CHECK(layout::gen7::mi_set_context::kLogicalContextAddress.shift == 12);
  CHECK(layout::gen75::mi_batch_buffer_start::kNonPrivileged.mask() == (1u << 13));
  CHECK(layout::Field{1, 4, 3}.place(5) == 0x50 && layout::Field{1, 4, 3}.take(0x5f) == 5 && !layout::Field{1, 4, 3}.fits(8));
  CHECK(layout::kGeneratedFieldCount == 1910);

  // GoldenState companion.
  CHECK(golden::kBatchDwords == 240 && golden::kRelocationCount == 4);
  CHECK(golden::kRelocations[0] == 0x000c && golden::kRelocations[3] == 0x01ec);
  CHECK(golden::kBatchCommands[0].offset == 0);
  for (uint32_t r : golden::kRelocations) CHECK(r % 4 == 0 && r / 4 < golden::kBatchDwords);
  // The batch ends with MI_BATCH_BUFFER_END (padding may follow).
  bool end = false;
  for (uint32_t d : golden::kBatch) end |= d == 0x05000000u;
  CHECK(end);
  CHECK(golden::kClearKernelIvbDwords == 208 && golden::kClearKernelHswDwords == 208);
  CHECK(memcmp(golden::kClearKernelIvb, golden::kClearKernelHsw, sizeof(golden::kClearKernelIvb)) != 0);

  // Formats companion: in order, R8G8B8A8_UNORM renders everywhere.
  bool found = false;
  uint32_t last = 0;
  for (uint32_t i = 0; i < formats::kFormatCount; ++i) {
    const formats::Format& f = formats::kFormats[i];
    if (i > 0) CHECK(f.value > last);
    last = f.value;
    if (strcmp(f.name, "R8G8B8A8_UNORM") == 0) {
      found = true;
      CHECK(f.bits_per_block == 32 && f.block_width == 1 && f.chips[formats::kRenderTarget] == formats::kAll);
    }
  }
  CHECK(found);
}

}  // namespace

int main() {
  test_identify_ivy_bridge_and_bay_trail();
  test_identify_haswell();
  test_identify_rejects();
  test_facts();
  test_generated_tables();
  if (g_failed) {
    printf("IntelGen7PlatformTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen7PlatformTest: all passed\n");
  return 0;
}
