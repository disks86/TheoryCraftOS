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

// Host test: Midgard identification (docs/Hardware/Arm/MaliMidgard.md sections 1 and 5.1): the generated tables against facts read from the
// document by hand, GPU_ID decoding, errata selection by both rules, the feature-register decoding and the core-group masks.
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardIdentity.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardRegisters.hpp"

using namespace hardware::mali_midgard;

static int g_failed = 0;
#define CHECK(condition)                                              \
  do {                                                                \
    if (!(condition)) {                                               \
      printf("FAILED line %d: %s\n", __LINE__, #condition);           \
      ++g_failed;                                                     \
    }                                                                 \
  } while (0)

static void test_register_offsets() {
  // Spot checks against the Registers companion, typed in by hand.
  CHECK(reg::kGpuId == 0x000);
  CHECK(reg::kGpuIrqRawstat == 0x020 && reg::kGpuIrqClear == 0x024 && reg::kGpuIrqMask == 0x028 && reg::kGpuIrqStatus == 0x02C);
  CHECK(reg::kGpuCommand == 0x030);
  CHECK(reg::kPwrKey == 0x050 && reg::kPwrOverride1 == 0x058);
  CHECK(reg::kThreadMaxThreads == 0x0A0);
  CHECK(reg::kJs0Features == 0x0C0);
  CHECK(reg::kShaderPresentLo == 0x100 && reg::kTilerPresentLo == 0x110 && reg::kL2PresentLo == 0x120);
  CHECK(reg::kShaderPwronLo == 0x180 && reg::kL2PwronLo == 0x1A0);
  CHECK(reg::kShaderPwrtransLo == 0x200);
  CHECK(reg::kShaderConfig == 0xF04);
  CHECK(reg::slot_base(0) == 0x1800 && reg::slot_base(2) == 0x1900);
  CHECK(reg::as_base(0) == 0x2400 && reg::as_base(7) == 0x25C0);
  CHECK(reg::kAsCommand == 0x18 && reg::kAsStatus == 0x28);
  CHECK(reg::kGpuIrqAll == 0x00030781);
  CHECK(reg::kGpuIrqResetCompleted == 0x100);
  CHECK(reg::kGpuCommandSoftReset == 1 && reg::kGpuCommandHardReset == 2);
  CHECK(reg::kAsCommandUpdate == 1 && reg::kAsCommandLock == 2 && reg::kAsCommandUnlock == 3 && reg::kAsCommandFlushPt == 4 && reg::kAsCommandFlushMem == 5);
  CHECK(reg::kShaderConfig_LsPausebufferDisable.shift == 16 && reg::kShaderConfig_LsAttrCheckDisable.shift == 18);
  CHECK(desc::JobHeader::kType.shift == 1 && desc::JobHeader::kType.bits == 7);
}

static void test_products() {
  CHECK(tables::kProductCount == 8);
  const tables::ProductInfo* t600 = find_product(0x6956);
  CHECK(t600 && t600->product == 0x0600 && t600->architecture == 4);
  CHECK(find_product(0x0600) == t600);
  const tables::ProductInfo* t720 = find_product(0x0720);
  CHECK(t720 && t720->architecture == 4 && !t720->hierarchical_tiling);
  const tables::ProductInfo* t760 = find_product(0x0750);
  CHECK(t760 && t760->architecture == 5 && t760->hierarchical_tiling);
  CHECK(find_product(0x0820) && !find_product(0x0820)->hierarchical_tiling);
  CHECK(find_product(0x0830) && !find_product(0x0830)->hierarchical_tiling);
  CHECK(find_product(0x0860) && find_product(0x0880));
  // Not Midgard: Bifrost and Valhall ids (0xF000 set) and Utgard-sized junk.
  CHECK(find_product(0x6000) == nullptr);
  CHECK(find_product(0x9000) == nullptr);
  CHECK(find_product(0x0000) == nullptr);
  CHECK(find_product(0xFFFF) == nullptr);
  CHECK(find_product(0x0700) == nullptr);
  const char* compatible = "arm,mali-t860";
  CHECK(find_product_by_compatible(compatible, static_cast<uint32_t>(strlen(compatible))) == find_product(0x0860));
  CHECK(find_product_by_compatible("arm,mali-t86", 12) == nullptr);
  CHECK(find_product_by_compatible(nullptr, 0) == nullptr);
  for (const tables::ProductInfo& p : tables::kProducts) {
    CHECK(p.compatible_count >= 1);
    CHECK(p.architecture == 4 || p.architecture == 5);
    CHECK((((p.features >> static_cast<uint32_t>(Feature::kV4)) & 1) != 0) == (p.architecture == 4));
  }
}

static void test_gpu_id_fields() {
  const GpuIdFields f = split_gpu_id(0x07501011);
  CHECK(f.reported_product == 0x0750 && f.major == 1 && f.minor == 1 && f.status == 1);
  CHECK(f.revision() == 0x1011);
  const GpuIdFields g = split_gpu_id(0xFFFFFFFF);
  CHECK(g.major == 15 && g.minor == 255 && g.status == 15);
}

static void test_errata() {
  Identity id;
  CHECK(!identify(0x60000000, &id));     // Bifrost: refused
  CHECK(!identify(0x00000000, &id));
  CHECK(!identify(0x08600000, nullptr));
  // Every row of Arm's table selects itself exactly and gets 9435 on top.
  for (const tables::RevisionInfo& r : tables::kRevisions) {
    Identity x;
    CHECK(identify(r.gpu_id, &x));
    CHECK(x.errata_source == ErrataSource::kKbaseExact);
    CHECK(x.revision_label == r.label);
    CHECK(x.has(Issue::kI9435));
    IssueSet expected = r.issues;
    expected.add(Issue::kI9435);
    CHECK(x.issues == expected);
  }
  // T600 legacy id, a revision kbase does not list: mainline base set and 9435.
  Identity t600;
  CHECK(identify(0x69560100, &t600));
  CHECK(t600.product_id() == 0x0600 && t600.v4());
  CHECK(t600.has(Issue::kI9435));
  // T760: a status nibble the mainline table stores only cleared selects the cleared entry.
  Identity t760;
  CHECK(identify(0x0750003F, &t760));
  CHECK(t760.product_id() == 0x0750 && t760.v5());
  CHECK(t760.errata_source == ErrataSource::kMainlineStatus || t760.errata_source == ErrataSource::kKbaseExact);
  // A revision far beyond any entry: base set only.
  Identity late;
  CHECK(identify(0x0750F0F0, &late));
  CHECK(late.errata_source == ErrataSource::kBaseOnly);
  CHECK(late.has(Issue::kI9435));
  // The mainline T600 r0p0_15dev0 entry is stored with a status: it matches 0x0001 exactly and nothing else.
  bool found_exact = false;
  for (const tables::MainlineRevision& m : tables::kMainlineRevisions)
    if (m.product == 0x0600 && m.exact_only) found_exact = true;
  CHECK(found_exact);
  // MSAA: T760 r0 limited to 8.
  Identity t760r0, t760r1;
  CHECK(identify(0x07500000, &t760r0) && identify(0x07501000, &t760r1));
  CHECK(t760r0.max_samples() <= 8);
  CHECK(t760r1.max_samples() == t760r1.product->max_msaa);
  // Features: disambiguation only on v5.
  Identity t860;
  CHECK(identify(0x08602000, &t860));
  CHECK(t860.job_chain_disambiguation());
  CHECK(!t600.job_chain_disambiguation());
  CHECK(t600.has(Feature::kV4) && !t860.has(Feature::kV4));
}

static void test_exceptions() {
  CHECK(tables::kExceptionCount == 45);
  CHECK(find_exception(0x00) && strcmp(find_exception(0x00)->name, "NOT_STARTED / OK") == 0);
  CHECK(find_exception(0xC0) && find_exception(0xC0)->klass == tables::ExceptionClass::kMmu);
  CHECK(find_exception(0x05) && strcmp(find_exception(0x05)->name, "KABOOM") == 0);
  CHECK(find_exception(0x01) && strcmp(find_exception(0x01)->name, "DONE") == 0);
  CHECK(find_exception(0x40) != nullptr);
  CHECK(exception_is_fault(0x40) && !exception_is_fault(0x3F));
  CHECK(exception_is_translation_fault(0xC0) && exception_is_translation_fault(0xC7) && !exception_is_translation_fault(0xC8));
  CHECK(mmu_fault_class(0xC1) == MmuFaultClass::kTranslation);
  CHECK(mmu_fault_class(0xCB) == MmuFaultClass::kPermission);
  CHECK(mmu_fault_class(0xD0) == MmuFaultClass::kTranstabBus);
  CHECK(mmu_fault_class(0xD8) == MmuFaultClass::kAccessFlag);
  CHECK(mmu_fault_class(0xBF) == MmuFaultClass::kNotMmu && mmu_fault_class(0xF0) == MmuFaultClass::kNotMmu);
  CHECK(strcmp(exception_name(0xC2), "TRANSLATION_FAULT") == 0 || find_exception(0xC2) != nullptr);
  CHECK(strcmp(exception_name(0x7F), "UNKNOWN_EXCEPTION") == 0 || find_exception(0x7F) != nullptr);
  for (uint32_t code = 0; code < 256; ++code) CHECK(exception_name(static_cast<uint8_t>(code)) != nullptr);
}

static void test_features() {
  FeatureRegisters r;
  r.l2_features = 0x07120206;
  r.tiler_features = 0x0809;
  r.mem_features = 0x0301;
  r.mmu_features = 0x2830;
  r.thread_features = 0;
  r.thread_max_threads = 0;
  r.thread_max_workgroup_size = 0;
  r.thread_max_barrier_size = 0;
  r.texture_features[0] = 0x2;
  r.texture_features[2] = 0x80000000;
  r.texture_features[3] = 0xFFFFFFFF;   // read, ignored
  r.js_present = 0x5;
  r.js_features[0] = 0x206;
  r.js_features[1] = 0xFFFFFFFF;          // slot 1 absent: ignored
  r.js_features[2] = 0x16;
  r.shader_present = 0xF0F;
  r.l2_present = 0x101;
  r.tiler_present = 1;
  const Features f = decode_features(r);
  CHECK(f.l2_line_log2 == 6 && f.l2_associativity == 2 && f.l2_size_log2 == 0x12 && f.l2_bus_width_log2 == 7);
  CHECK(f.tiler_bin_log2 == 9 && f.tiler_max_levels == 8);
  CHECK(f.groups_l2_coherent && f.l2_slices == 4);
  CHECK(f.va_bits == 0x30 && f.pa_bits == 0x28);
  CHECK(f.max_threads == 256 && f.max_workgroup_size == 256 && f.max_barrier_size == 256);
  CHECK(f.registers_per_core == 1024 && f.max_tasks_per_core == 4 && f.thread_group_split == 10);
  CHECK(f.texture_format_supported(1) && !f.texture_format_supported(0) && f.texture_format_supported(95) && !f.texture_format_supported(96));
  CHECK(f.slot_accepts(0, 9) && f.slot_accepts(0, 1) && !f.slot_accepts(0, 4));
  CHECK(!f.slot_accepts(1, 1));
  CHECK(!f.slot_accepts(16, 1) && !f.slot_accepts(0, 32));
  CHECK(f.core_count == 8 && f.core_id_range == 12 && f.core_groups == 2);
  // Threads per core: 1024 registers / roundup(regs to 4, 8, 16), capped by max_threads.
  CHECK(f.threads_per_core(1) == 256);
  CHECK(f.threads_per_core(5) == 128);
  CHECK(f.threads_per_core(16) == 64);
  CHECK(f.threads_per_core(64) == 64);
  // Non-zero fields are taken as they are.
  FeatureRegisters r2;
  r2.thread_features = 0xC1080200u;   // tech 3, split 1, tasks 8, regs 0x200
  r2.thread_max_threads = 512;
  r2.tiler_features = 0x0300;
  const Features g = decode_features(r2);
  CHECK(g.implementation_technology == 3 && g.thread_group_split == 1 && g.max_tasks_per_core == 8 && g.registers_per_core == 0x200);
  CHECK(g.max_workgroup_size == 512 && g.tiler_max_levels == 3);
  CHECK(g.core_count == 0 && g.core_id_range == 0);
  // Bit flips over every word of the register set never break decoding (no division by zero, no out-of-range index).
  for (uint32_t bit = 0; bit < 32; ++bit) {
    FeatureRegisters flipped = r;
    flipped.thread_features ^= 1u << bit;
    flipped.js_present ^= 1u << bit;
    flipped.tiler_features ^= 1u << bit;
    const Features h = decode_features(flipped);
    CHECK(h.registers_per_core != 0 && h.threads_per_core(16) <= h.max_threads);
  }
}

static void test_core_groups() {
  uint64_t l2 = 0;
  CHECK(usable_core_mask(0xF, 0x1, &l2) == 0xF && l2 == 0x1);
  CHECK(usable_core_mask(0xF0F, 0x101, &l2) == 0x00F && l2 == 0x1);   // the cores below the second L2 bit
  CHECK(core_group_mask(0xF0F, 0x101, 0) == 0x00F);
  CHECK(core_group_mask(0xF0F, 0x101, 1) == 0xF00);
  CHECK(core_group_mask(0xF0F, 0x101, 2) == 0);
  CHECK(core_group_mask(0xF, 0x1, 0) == 0xF);
  FeatureRegisters r;
  r.shader_present = 0xF0F;
  r.l2_present = 0x101;
  r.mem_features = 1;
  Features f = decode_features(r);
  CHECK(coherent_group_count(f) == 2 && coherent_group_mask(f, 1) == 0xF00);
  r.mem_features = 0;
  f = decode_features(r);
  CHECK(coherent_group_count(f) == 8 && coherent_group_mask(f, 0) == 0x1 && coherent_group_mask(f, 4) == 0x100 && coherent_group_mask(f, 8) == 0);
}

int main() {
  test_register_offsets();
  test_products();
  test_gpu_id_fields();
  test_errata();
  test_exceptions();
  test_features();
  test_core_groups();
  if (g_failed) {
    printf("MaliMidgardIdentityTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliMidgardIdentityTest: all passed\n");
  return 0;
}
