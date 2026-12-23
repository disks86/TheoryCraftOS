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

// Host test of the identification of a Mali Valhall JM GPU (MaliValhallJmModel.*, docs/Hardware/Arm/MaliValhallJm.md sections 1, 5.4, 5.5, 7.2, 16)
// and of the generated register table (MaliValhallJmRegisters.hpp): GPU_ID decoding, the product mask, every revision of kbase's table and the
// fallbacks, the feature sets, the derived properties, the core-group mask, exception names and fault sources, the coherency choice.
#include <stdio.h>
#include <string.h>
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmGpuControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmModel.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmRegisters.hpp"

using namespace hardware::mali_valhall_jm;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t gpu_id(uint32_t arch_minor, uint32_t arch_rev, uint32_t product, uint32_t major, uint32_t minor, uint32_t status = 0) {
  return (9u << 28) | (arch_minor << 24) | (arch_rev << 20) | (product << 16) | (major << 12) | (minor << 4) | status;
}

void test_registers() {
  // Spot checks of the generated map against section 5 of the document.
  CHECK(reg::kGpuId == 0x000 && reg::kGpuCommand == 0x030 && reg::kL2Config == 0x048 && reg::kCoherencyEnable == 0x304 && reg::kL2MmuConfig == 0xF0C);
  CHECK(reg::kShaderPresent == 0x100 && reg::kStackPwrtrans == 0xE40 && reg::js_features(15) == 0xFC && reg::texture_features(3) == 0xBC);
  CHECK(reg::job_slot(0) == 0x1800 && reg::job_slot(2) == 0x1900 && reg::kJsCommandNext == 0x60 && reg::kJsFlushIdNext == 0x70);
  CHECK(reg::address_space(0) == 0x2400 && reg::address_space(7) == 0x25C0 && reg::kAsTranscfg == 0x30 && reg::kAsStatus == 0x28);
  CHECK(reg::kGpuCommandSoftReset == 1 && reg::kGpuCommandCleanInvCaches == 8 && reg::kGpuCommandSetProtectedMode == 9);
  CHECK(reg::kJsCommandHardStop1 == 7 && reg::kAsCommandFlushMem == 5);
  CHECK(reg::kJsConfigThreadPri.shift == 16 && reg::kJsConfigThreadPri.bits == 8 && reg::kJsConfigEndFlush.shift == 12);
  CHECK(reg::kTranscfgInaBitsShift == 6 && reg::kTranscfgPtwRaMask == (uint64_t{1} << 30) && reg::kTranscfgXreadableShift == 36);
  // The name table is sorted and has no duplicate offset.
  for (uint32_t i = 1; i < reg::kRegisterNameCount; ++i) CHECK(reg::kRegisterNames[i - 1].offset < reg::kRegisterNames[i].offset);
  CHECK(reg::kExceptionTranslationFault0 == 0xC0 && reg::kExceptionTranslationFault4 == 0xC4 && reg::kExceptionMemoryAttributeNoncache3 == 0xEF);
  CHECK(reg::kExceptionJobReadFault == 0x42 && reg::kExceptionTerminated == 0x04 && reg::kExceptionOutOfMemoryAfbc == 0x61);
}

void test_decode() {
  const GpuId id = decode_gpu_id(0x92045123);
  CHECK(id.arch_major == 9 && id.arch_minor == 2 && id.arch_rev == 0 && id.product_major == 4);
  CHECK(id.version_major == 5 && id.version_minor == 0x12 && id.version_status == 3);
  CHECK(id.product_id() == 0x9204 && id.masked_product_id() == 0x9004);
  CHECK(decode_gpu_id(0x90930000).masked_product_id() == 0x9003);   // MT8188
  CHECK(decode_gpu_id(0x07500000).masked_product_id() == 0x0750);   // bits 15:12 clear: unmasked
}

void test_identify() {
  // G57 r0p0: TTRX_3485, TTRX_3076, GPU2017_1336.
  Optional<Identity> g57 = identify(gpu_id(0, 0, 1, 0, 0));
  CHECK(g57.has_value() && g57->model->product == Product::G57 && strcmp(g57->model->name, "Mali-G57") == 0 && g57->listed_revision);
  CHECK(g57->has(Erratum::Ttrx3485) && g57->has(Erratum::Ttrx3076) && g57->has(Erratum::Gpu2017_1336) && g57->has(Erratum::Ttrx921));
  CHECK(g57->has(Erratum::Krakehw2151) && !g57->has(Erratum::Krakehw2321));
  CHECK(g57->has(Feature::CleanOnlySafe) && g57->has(Feature::IdvsGroupSize) && !g57->has(Feature::L2Config));
  CHECK(g57->model->counters == CounterLayout::G77 && g57->model->read_limit_shift == 7 && g57->model->write_limit_shift == 13);
  // G57 r0p1: no TTRX_3485. Status variants of r0p0 (3..5) keep the r0p0 set.
  CHECK(!identify(gpu_id(0, 0, 1, 0, 1))->has(Erratum::Ttrx3485));
  CHECK(identify(gpu_id(0, 0, 1, 0, 0, 5))->has(Erratum::Ttrx3485));
  // G57 r1p0 is not listed: the highest listed below (r0p1).
  Optional<Identity> g57_r1 = identify(gpu_id(0, 0, 1, 1, 0));
  CHECK(g57_r1.has_value() && !g57_r1->listed_revision && !g57_r1->has(Erratum::Ttrx3485) && g57_r1->has(Erratum::Ttrx3076));
  // G68 (arch 9.2, product 4): r1p0 has TTRX_3485, r1p1 not; r0p0 lies below every listed version: the lowest listed (r1p0).
  Optional<Identity> g68 = identify(gpu_id(2, 0, 4, 1, 0));
  CHECK(g68.has_value() && g68->model->product == Product::G68 && g68->has(Erratum::Ttrx3485) && g68->has(Feature::L2Config));
  CHECK(!g68->has(Erratum::Ttrx3076) && !g68->has(Erratum::Gpu2017_1336) && g68->has(Erratum::Krakehw2321));
  CHECK(g68->model->read_limit_shift == 5 && g68->model->write_limit_shift == 12 && g68->model->counters == CounterLayout::G78);
  CHECK(!identify(gpu_id(2, 0, 4, 1, 1))->has(Erratum::Ttrx3485));
  Optional<Identity> g68_r0 = identify(gpu_id(2, 0, 4, 0, 0));
  CHECK(g68_r0.has_value() && g68_r0->has(Erratum::Ttrx3485) && !g68_r0->listed_revision);
  // G78 r1p1 falls back to r1p0.
  Optional<Identity> g78 = identify(gpu_id(2, 0, 2, 1, 1));
  CHECK(g78.has_value() && g78->model->product == Product::G78 && !g78->listed_revision && !g78->has(Erratum::Ttrx3485));
  CHECK(identify(gpu_id(2, 0, 2, 0, 0))->has(Erratum::Ttrx3485));
  // G77 r0p0, r0p1 with TTRX_3485, r0p2 without.
  CHECK(identify(gpu_id(0, 0, 0, 0, 1))->has(Erratum::Ttrx3485) && !identify(gpu_id(0, 0, 0, 0, 2))->has(Erratum::Ttrx3485));
  CHECK(identify(gpu_id(0, 8, 0, 0, 2))->model->product == Product::G77);   // arch_rev does not take part
  // G78AE: KRAKEHW_2321 but not 2151.
  Optional<Identity> ae = identify(gpu_id(14, 4, 5, 0, 1));
  CHECK(ae.has_value() && ae->model->product == Product::G78Ae && ae->has(Erratum::Krakehw2321) && !ae->has(Erratum::Krakehw2151));
  // MT8192 (0x9003) and MT8188 (0x9093): a G57 with the G57 revisions.
  Optional<Identity> mt8188 = identify(0x90930000);
  CHECK(mt8188.has_value() && mt8188->model->product == Product::G57Mt8192 && mt8188->has(Erratum::Ttrx3485));
  CHECK(identify(0x90031010)->has(Erratum::Ttrx3076));
  // Software model: only the errata of every revision.
  Optional<Identity> model = identify(gpu_id(0, 8, 1, 0, 0), ImplementationTechnology::SoftwareModel);
  CHECK(model.has_value() && !model->has(Erratum::Ttrx3485) && model->has(Erratum::Ttrx3076));
  // Not ours.
  CHECK(!identify(0x72120000).has_value());   // Bifrost
  CHECK(!identify(0xA0070000).has_value());   // v10 (CSF)
  CHECK(!identify(gpu_id(0, 0, 6, 0, 0)).has_value());   // no product 6
  CHECK(!identify(0).has_value());
  // Names.
  CHECK(strcmp(erratum_name(Erratum::Gpu2017_1336), "GPU2017_1336") == 0 && strcmp(erratum_name(Erratum::Count), "unknown erratum") == 0);
  CHECK(technology_from(0x40000000) == ImplementationTechnology::Silicon && technology_from(0xC0000000) == ImplementationTechnology::SoftwareModel);
}

void test_properties() {
  RawFeatures raw;
  raw.l2_features = 0x07120206;     // bus 2^7 = 128 bits, slice 2^18, associativity 2, 64-byte lines
  raw.tiler_features = 0x809;       // kbase's model: 512-byte bins, 8 levels
  raw.mem_features = 0x101;         // two slices, coherent core groups
  raw.mmu_features = 0x2830;        // 48 VA bits, 40 PA bits
  raw.thread_features = 0x40046000; // silicon, task queue 4, 0x6000 registers
  raw.shader_present = 0b1011;      // a gap at core 2
  raw.as_present = 0xFF;
  raw.js_present = 0x7;
  raw.texture_features[0] = 0x00FE001E;
  GpuProperties p = derive_properties(raw);
  CHECK(p.l2_slices == 2 && p.bus_width_bits == 128 && p.l2_line_bytes == 64 && p.l2_slice_log2_bytes == 18);
  CHECK(p.tiler_bin_bytes == 512 && p.tiler_max_levels == 8 && p.afbc && p.compressed_formats == 0x00FE001E);
  CHECK(p.core_count == 3 && p.core_id_range == 4 && p.threads_per_core == 512 && p.max_workgroup_threads == 512);
  CHECK(p.max_tasks_per_core == 4 && p.registers_per_core == 0x6000 && p.tls_instances_per_core == 512 && p.thread_group_split == 0);
  CHECK(p.technology == ImplementationTechnology::Silicon && p.va_bits == 48 && p.pa_bits == 40 && p.coherent_core_groups);
  CHECK(p.address_spaces == 8 && p.job_slots == 3);
  raw.thread_max_threads = 1024;
  raw.thread_max_workgroup_size = 384;
  raw.thread_features = 0;
  raw.afbc_features = 1;
  p = derive_properties(raw);
  CHECK(p.threads_per_core == 1024 && p.max_workgroup_threads == 384 && p.max_tasks_per_core == 1 && p.registers_per_core == 1024 * 32);
  CHECK(!p.afbc && p.technology == ImplementationTechnology::Unspecified);
  raw.shader_present = 0;
  CHECK(derive_properties(raw).core_id_range == 0);
}

void test_core_groups() {
  CHECK(core_group_mask(0x1, 0xFF) == 0xFF);
  CHECK(core_group_mask(0x0, 0xFF) == 0xFF);
  CHECK(core_group_mask(0x11, 0xFF) == 0x0F);         // groups at bits 0 and 4: cores 0..3
  CHECK(core_group_mask(0x101, 0xFFFF) == 0xFF);
  CHECK(core_group_mask(0x110, 0xFFFF) == 0xF0);      // first L2 bit 4: cores 4..7
  // Linux's expression for a mask whose lowest bit is set.
  for (uint64_t l2 : {uint64_t{0x3}, uint64_t{0x5}, uint64_t{0x41}, uint64_t{0x1001}}) CHECK(core_group_mask(l2, ~uint64_t{0}) == (~(l2 - 1) & (l2 - 2)));
}

void test_exceptions() {
  CHECK(strcmp(exception_name(0x00), "OK") == 0 && strcmp(exception_name(0x03), "STOPPED") == 0);
  CHECK(strcmp(exception_name(0xC2), "TRANSLATION_FAULT_2") == 0 && strcmp(exception_name(0xC7), "TRANSLATION_FAULT_IDENTITY") == 0);
  CHECK(strcmp(exception_name(0x42), "JOB_READ_FAULT") == 0 && strcmp(exception_name(0x1C2), "TRANSLATION_FAULT_2") == 0);
  CHECK(strcmp(exception_name(0x07), "UNKNOWN_EXCEPTION") == 0 && strcmp(exception_name(0x7F), "UNKNOWN") == 0);
  CHECK(!exception_is_fault(0x01) && !exception_is_fault(0x3F) && exception_is_fault(0x40) && exception_is_fault(0xC0));
  CHECK(exception_is_translation_fault(0xC0) && exception_is_translation_fault(0xC4) && exception_is_translation_fault(0xC7) && !exception_is_translation_fault(0xC8));
  CHECK(strcmp(access_type_name(0x200), "read") == 0 && strcmp(access_type_name(0x300), "write") == 0 && strcmp(access_type_name(0x100), "execute") == 0);
}

void test_fault_sources() {
  // Shader core 5, uTLB 0, requester 8 (lsc), a read: source = 5 << 9 | 8 << 4.
  FaultSource s = decode_fault_source(((5u << 9) | (8u << 4)) << 16 | 0x2C0);
  CHECK(s.core_id == 5 && !s.utlb && s.requester == 8 && strcmp(s.unit, "shader core") == 0 && strcmp(s.requester_name, "lsc") == 0);
  s = decode_fault_source(((5u << 9) | (0u << 4)) << 16 | 0x3C0);   // write, requester 0: pcb
  CHECK(strcmp(s.requester_name, "pcb") == 0);
  s = decode_fault_source(((5u << 9) | (0u << 4)) << 16 | 0x2C0);   // read, requester 0: ic
  CHECK(strcmp(s.requester_name, "ic") == 0);
  s = decode_fault_source(((51u << 9) | (1u << 8)) << 16);
  CHECK(strcmp(s.unit, "tiler") == 0 && s.utlb && strcmp(s.requester_name, "polygon-list writer") == 0);
  s = decode_fault_source(((62u << 9) | (1u << 4)) << 16);
  CHECK(strcmp(s.unit, "job manager") == 0 && strcmp(s.requester_name, "pcm") == 0);
  CHECK(strcmp(decode_fault_source((47u << 9) << 16).unit, "L2 slice 0") == 0 && strcmp(decode_fault_source((41u << 9) << 16).unit, "L2 slice 3") == 0);
  CHECK(strcmp(decode_fault_source((46u << 9) << 16).unit, "performance-monitor block") == 0 && strcmp(decode_fault_source((55u << 9) << 16).unit, "MMU") == 0);
  CHECK(strcmp(decode_fault_source((40u << 9) << 16).unit, "unknown unit") == 0);
}

void test_coherency() {
  CHECK(select_coherency(false, {}, 0x3).protocol == kCoherencyNone);
  CHECK(select_coherency(true, {}, 0x1).protocol == kCoherencyAceLite);
  CHECK(select_coherency(true, {}, 0x2).protocol == kCoherencyAceLite);   // ACE-Lite counts as offered when ACE is
  CHECK(select_coherency(true, {}, 0x0).protocol == kCoherencyNone);
  CHECK(select_coherency(false, Optional<uint32_t>(1u), 0x3).protocol == kCoherencyAce);
  CHECK(select_coherency(false, Optional<uint32_t>(31u), 0x3).protocol == kCoherencyNone);
  // Broken overrides: ACE not offered, an unknown value, dma-coherent with ACE.
  CoherencyChoice c = select_coherency(false, Optional<uint32_t>(1u), 0x1);
  CHECK(c.override_refused && c.protocol == kCoherencyNone);
  CHECK(select_coherency(false, Optional<uint32_t>(5u), 0x3).override_refused);
  c = select_coherency(true, Optional<uint32_t>(1u), 0x3);
  CHECK(c.override_refused && c.protocol == kCoherencyAceLite);
  CHECK(!select_coherency(true, Optional<uint32_t>(0u), 0x3).override_refused);
}

}  // namespace

int main() {
  test_registers();
  test_decode();
  test_identify();
  test_properties();
  test_core_groups();
  test_exceptions();
  test_fault_sources();
  test_coherency();
  if (g_failed) {
    printf("MaliValhallJmModelTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("MaliValhallJmModelTest: all passed\n");
  return 0;
}
