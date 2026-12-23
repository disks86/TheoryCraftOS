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

// Identification of Mali Bifrost parts (MaliBifrostModel), the feature registers and what is derived from them (MaliBifrostProperties), the coherency
// choice and the configuration-register values, checked against the tables of docs/Hardware/Arm/MaliBifrost.md sections 1, 5, 7 and 16, and the
// generated register header against its generator.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "FakeDriverTime.hpp"
#include "FakeMaliBifrostGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostModel.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostProperties.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostRegisters.hpp"

using namespace hardware;
using namespace hardware::mali_bifrost;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

uint32_t id_of(uint32_t arch_major, uint32_t arch_minor, uint32_t product_major, uint16_t revision) {
  return FakeMaliBifrostGpu::gpu_id(arch_major, arch_minor, product_major, revision);
}

void test_gpu_id_fields() {
  const GpuIdFields id = decode_gpu_id(0x72121234);
  CHECK(id.arch_major == 7 && id.arch_minor == 2 && id.arch_revision == 1 && id.product_major == 2);
  CHECK(id.version_major == 1 && id.version_minor == 0x23 && id.version_status == 4);
  CHECK(id.product_id == 0x7212 && id.revision == 0x1234);
  CHECK(id.linux_product_id() == 0x7002);
  CHECK(id.mesa_key() == 0x070202);
  // Pre-Bifrost ids (bits 31:28 zero) are not masked.
  CHECK(decode_gpu_id(0x08600000).linux_product_id() == 0x0860);
  CHECK(revision_of(1, 2, 3) == 0x1023 && revision_of(0, 3) == 0x0030);
}

void test_every_product() {
  struct Case { uint32_t gpu_id; Product product; const char* name; bool exact; };
  const Case cases[] = {
      {id_of(6, 0, 0, 0x0010), Product::G71, "Mali-G71", true},
      {id_of(6, 2, 1, 0x0000), Product::G72, "Mali-G72", true},
      {id_of(7, 0, 0, 0x0000), Product::G51, "Mali-G51", true},
      {id_of(7, 2, 1, 0x0000), Product::G76, "Mali-G76", true},
      {id_of(7, 2, 2, 0x0000), Product::G52, "Mali-G52", true},
      {id_of(7, 4, 2, 0x1000), Product::G52R1, "Mali-G52 r1", true},
      {id_of(7, 0, 3, 0x0000), Product::G31, "Mali-G31", true},
      // 7.1.2 masks to 0x7002 (G52), but no Mesa key: G52's model data.
      {id_of(7, 1, 2, 0x0000), Product::G52, "Mali-G52", false},
      // The arch revision nibble does not take part in either id.
      {0x72310000, Product::G76, "Mali-G76", true},
  };
  for (const Case& c : cases) {
    const Identification found = identify(decode_gpu_id(c.gpu_id));
    CHECK(found.model != nullptr);
    if (!found.model) continue;
    CHECK(found.model->product == c.product);
    CHECK(strcmp(found.model->name, c.name) == 0);
    CHECK(found.mesa_exact == c.exact);
  }
  for (uint32_t bad : {0x00000000u, 0x08600000u, 0x60010000u ^ 0x00020000u /* 6.0.3 */, 0x90000000u, 0x70040000u, 0xFFFFFFFFu}) {
    CHECK(identify(decode_gpu_id(bad)).model == nullptr);
  }
  CHECK(model(Product::G31).linux_product_id == 0x7003);
  CHECK(strcmp(model(Product::G52R1).codename, "TGOX") == 0);
}

void test_model_data() {
  struct Row { Product p; uint32_t color, depth; };
  const Row rows[] = {{Product::G71, 4096, 4096}, {Product::G72, 8192, 4096}, {Product::G51, 8192, 8192}, {Product::G31, 8192, 8192},
                      {Product::G76, 16384, 8192}, {Product::G52, 16384, 8192}, {Product::G52R1, 8192, 8192}};
  for (const Row& r : rows) {
    CHECK(model(r.p).data.color_tile_buffer_bytes == r.color);
    CHECK(model(r.p).data.depth_tile_buffer_bytes == r.depth);
  }
  // Anisotropic filtering: never on G71, from r0p3 on G72, from r1p1 on G51, always elsewhere.
  CHECK(!identify(decode_gpu_id(id_of(6, 0, 0, 0x0010))).anisotropic_filtering);
  CHECK(!identify(decode_gpu_id(id_of(6, 2, 1, revision_of(0, 2)))).anisotropic_filtering);
  CHECK(identify(decode_gpu_id(id_of(6, 2, 1, revision_of(0, 3)))).anisotropic_filtering);
  CHECK(identify(decode_gpu_id(id_of(6, 2, 1, revision_of(0, 3, 1)))).anisotropic_filtering);
  CHECK(!identify(decode_gpu_id(id_of(7, 0, 0, revision_of(1, 0)))).anisotropic_filtering);
  CHECK(identify(decode_gpu_id(id_of(7, 0, 0, revision_of(1, 1)))).anisotropic_filtering);
  CHECK(identify(decode_gpu_id(id_of(7, 0, 3, 0))).anisotropic_filtering);
}

void test_features() {
  const uint32_t g71 = identify(decode_gpu_id(id_of(6, 0, 0, 0x10))).features;
  CHECK(has(g71, Feature::JobchainDisambiguation) && has(g71, Feature::Aarch64Mmu) && has(g71, Feature::CoherencyReg) && has(g71, Feature::FlushReduction));
  CHECK(!has(g71, Feature::ProtectedDebugMode) && !has(g71, Feature::IdvsGroupSize) && !has(g71, Feature::TlsHashing));
  const uint32_t g76 = identify(decode_gpu_id(id_of(7, 2, 1, 0))).features;
  CHECK(has(g76, Feature::IdvsGroupSize) && has(g76, Feature::TlsHashing) && has(g76, Feature::ThreeBitExtRwL2MmuConfig) && has(g76, Feature::ProtectedDebugMode));
  // The G31/G52 disagreement.
  const GpuIdFields g31 = decode_gpu_id(id_of(7, 0, 3, 0)), g52 = decode_gpu_id(id_of(7, 2, 2, 0));
  CHECK(has(identify(g31, Reading::Linux).features, Feature::TlsHashing));
  CHECK(has(identify(g31, Reading::Linux).features, Feature::ThreeBitExtRwL2MmuConfig));
  CHECK(!has(identify(g31, Reading::Kbase).features, Feature::TlsHashing));
  CHECK(!has(identify(g52, Reading::Linux).features, Feature::TlsHashing));
  CHECK(has(identify(g52, Reading::Kbase).features, Feature::TlsHashing));
  CHECK(has(identify(g52, Reading::Kbase).features, Feature::ThreeBitExtRwL2MmuConfig));
  CHECK(has(identify(g52).features, Feature::IdvsGroupSize) && !has(identify(g31).features, Feature::IdvsGroupSize));
}

uint32_t list(std::initializer_list<Issue> issues) {
  uint32_t bits = 0;
  for (Issue i : issues) bits |= issue_bit(i);
  return bits;
}

void test_errata() {
  using I = Issue;
  const uint32_t g71_s1 = list({I::I9435, I::I10682, I::I11054, I::T76x3953, I::Tmix7891, I::Tmix8042, I::Tmix8133, I::Tmix8138, I::Tmix8206, I::Tmix8343,
                                I::Tmix8463, I::Tmix8456, I::Tmix8438, I::Tsix2033, I::Ttrx921, I::Gpu2017_1336, I::Titanhw2710, I::Gpu2022Pro148, I::Titanhw2938});
  const uint32_t g71_r0p1 = (g71_s1 & ~issue_bit(I::T76x3953)) | issue_bit(I::Tmix7940);
  Identification f = identify(decode_gpu_id(id_of(6, 0, 0, 0x0001)));
  CHECK(f.issues == g71_s1 && f.revision_listed && f.errata_revision == 0x0001);
  f = identify(decode_gpu_id(id_of(6, 0, 0, 0x0002)));
  CHECK(f.issues == g71_r0p1 && f.revision_listed);
  f = identify(decode_gpu_id(id_of(6, 0, 0, 0x0010)));
  CHECK(f.issues == g71_r0p1 && f.revision_listed);
  // r0p1 status 3: matched with the status cleared.
  f = identify(decode_gpu_id(id_of(6, 0, 0, 0x0013)));
  CHECK(f.issues == g71_r0p1 && f.revision_listed && f.errata_revision == 0x0010);
  // r0p2: unlisted, the nearest older listed revision (r0p1).
  f = identify(decode_gpu_id(id_of(6, 0, 0, 0x0020)));
  CHECK(f.issues == g71_r0p1 && !f.revision_listed && f.errata_revision == 0x0010);
  // r0p0 status 0: older than every listed row: the oldest.
  f = identify(decode_gpu_id(id_of(6, 0, 0, 0x0000)));
  CHECK(!f.revision_listed && f.errata_revision == 0x0001);

  const uint32_t g72 = list({I::I9435, I::I10682, I::I11054, I::Tmix7891, I::Tmix8042, I::Tmix8133, I::Tsix2033, I::Ttrx921, I::Gpu2017_1336, I::Titanhw2710,
                             I::Gpu2022Pro148, I::Titanhw2938});
  CHECK(identify(decode_gpu_id(id_of(6, 2, 1, revision_of(0, 0, 1)))).issues == g72);
  CHECK(identify(decode_gpu_id(id_of(6, 2, 1, revision_of(0, 2)))).issues == g72);
  CHECK(identify(decode_gpu_id(id_of(6, 2, 1, revision_of(0, 3)))).issues == (g72 & ~issue_bit(I::I11054)));

  const uint32_t g51 = list({I::I9435, I::I11054, I::Tmix8133, I::Tsix1116, I::Tsix2033, I::Tsix1792, I::Ttrx921, I::Gpu2017_1336, I::Ttrx3464, I::Titanhw2710,
                             I::Gpu2022Pro148, I::Titanhw2938});
  CHECK(identify(decode_gpu_id(id_of(7, 0, 0, revision_of(0, 1)))).issues == g51);
  CHECK(identify(decode_gpu_id(id_of(7, 0, 0, revision_of(1, 0)))).issues == (g51 & ~issue_bit(I::Tsix1792)));
  CHECK(identify(decode_gpu_id(id_of(7, 0, 0, revision_of(1, 1)))).issues == (g51 & ~issue_bit(I::Tsix1792) & ~issue_bit(I::I11054)));

  const uint32_t g31 = list({I::I9435, I::Tmix8133, I::Tsix1116, I::Tsix2033, I::Ttrx921, I::Gpu2017_1336, I::Ttrx3464, I::Titanhw2710, I::Gpu2022Pro148, I::Titanhw2938});
  CHECK(identify(decode_gpu_id(id_of(7, 0, 3, 0))).issues == g31);
  CHECK(identify(decode_gpu_id(id_of(7, 2, 1, 0))).issues == (g31 | issue_bit(I::Tnox1194) | issue_bit(I::Krakehw2321)));
  CHECK(identify(decode_gpu_id(id_of(7, 2, 2, 0))).issues == (g31 | issue_bit(I::Tnox1194) | issue_bit(I::Krakehw2321)));
  // TGOX_R1_1234: kbase on G52 r1p0, Linux on G31 r1p0.
  const GpuIdFields g52r1 = decode_gpu_id(id_of(7, 4, 2, revision_of(1, 0)));
  CHECK(identify(g52r1, Reading::Kbase).issues == (g31 | issue_bit(I::TgoxR1_1234) | issue_bit(I::Krakehw2321)));
  CHECK(!has(identify(g52r1, Reading::Linux).issues, I::TgoxR1_1234));
  CHECK(has(identify(decode_gpu_id(id_of(7, 0, 3, revision_of(1, 0))), Reading::Linux).issues, I::TgoxR1_1234));
  CHECK(!has(identify(decode_gpu_id(id_of(7, 0, 3, revision_of(1, 0))), Reading::Kbase).issues, I::TgoxR1_1234));

  CHECK(strcmp(issue_name(I::Tmix8463), "TMIX_8463") == 0 && strcmp(issue_name(I::TgoxR1_1234), "TGOX_R1_1234") == 0);
  CHECK(strcmp(issue_name(I::Count), "unknown") == 0);
}

void test_properties_from_registers() {
  FakeDriverTime time;
  FakeMaliBifrostGpu::Config cfg;   // G52 r1p0
  cfg.shader_present = 0x5;         // a hole: cores 0 and 2
  FakeMaliBifrostGpu gpu(time, cfg);
  RawFeatures raw;
  read_raw_features(gpu.regs, true, &raw);
  CHECK(raw.gpu_id == cfg.gpu_id && raw.shader_present == 0x5 && raw.js_features[2] == 0x7E && raw.coherency_features == 1);
  // JS_FEATURES is read only for the slots present (3), and never beyond.
  CHECK(gpu.regs.read_count(reg::js_features(3)) == 0);
  Properties p;
  CHECK(decode_properties(raw, Reading::Linux, &p) == PropertiesError::None);
  CHECK(p.id.model && p.id.model->product == Product::G52R1);
  CHECK(p.l2_line_bytes == 64 && p.l2_bytes == (uint64_t{1} << 18) && p.bus_width_bits == 128);
  CHECK(p.tiler_bin_bytes == 512 && p.tiler_max_levels == 8);
  CHECK(p.l2_slices == 2 && p.core_groups_coherent);
  CHECK(p.va_bits == 0x30 && p.pa_bits == 0x28);
  // THREAD_* read 0: the v7 defaults.
  CHECK(p.max_threads == 768 && p.max_workgroup_size == 768 && p.registers_per_core == 768 * 32 && p.max_tasks_per_core == 1 && p.tls_instances_per_core == 768);
  CHECK(p.execution_engines == 2);
  CHECK(p.core_mask == 0x5 && p.core_count == 2 && p.core_id_range == 3);
  CHECK(p.address_space_count == 8 && p.job_slot_count == 3 && p.afbc);
  CHECK(threads_per_core(p, 32) == 768 && threads_per_core(p, 64) == 384);
  // (2 slices + fls(0x5) = 3 + 2) blocks x 256 bytes.
  CHECK(counter_dump_bytes(p) == 7 * 256);

  // v6 defaults and explicit thread registers.
  RawFeatures v6 = raw;
  v6.gpu_id = id_of(6, 0, 0, 0x10);
  Properties q;
  CHECK(decode_properties(v6, Reading::Linux, &q) == PropertiesError::None);
  CHECK(q.max_threads == 384 && q.registers_per_core == 384 * 64 && q.execution_engines == 0);
  v6.thread_max_threads = 256;
  v6.thread_features = 0x04000000u | 8192;   // 4 tasks, 8192 registers
  v6.thread_tls_alloc = 100;
  CHECK(decode_properties(v6, Reading::Linux, &q) == PropertiesError::None);
  CHECK(q.max_threads == 256 && q.registers_per_core == 8192 && q.max_tasks_per_core == 4 && q.tls_instances_per_core == 100);
  CHECK(threads_per_core(q, 64) == 128);
}

void test_properties_failures() {
  FakeDriverTime time;
  FakeMaliBifrostGpu gpu(time);
  RawFeatures raw;
  read_raw_features(gpu.regs, true, &raw);
  Properties p;
  RawFeatures r = raw;
  r.gpu_id = 0x08600000;   // Midgard T860
  CHECK(decode_properties(r, Reading::Linux, &p) == PropertiesError::NotBifrost);
  r = raw;
  r.shader_present = 0;
  CHECK(decode_properties(r, Reading::Linux, &p) == PropertiesError::NoShaderCores);
  r = raw;
  r.as_present = 0;
  CHECK(decode_properties(r, Reading::Linux, &p) == PropertiesError::NoAddressSpace);
  r = raw;
  r.js_present = 0x1;
  CHECK(decode_properties(r, Reading::Linux, &p) == PropertiesError::NoJobSlot);
  r = raw;
  r.tiler_present = 0;
  CHECK(decode_properties(r, Reading::Linux, &p) == PropertiesError::NoTiler);
  r = raw;
  r.l2_present = 0;
  CHECK(decode_properties(r, Reading::Linux, &p) == PropertiesError::NoL2);
  // Garbage feature registers must not shift out of range.
  r = raw;
  r.l2_features = 0xFFFFFFFF;
  r.tiler_features = 0xFFFFFFFF;
  CHECK(decode_properties(r, Reading::Linux, &p) == PropertiesError::None);
  CHECK(p.l2_line_bytes == 0x80000000u && p.bus_width_bits == 1u << 15 && p.tiler_bin_bytes == 0x80000000u);
  // A dead GPU (all ones): JS_PRESENT has 32 bits set, but at most 16 JS_FEATURES are read.
  gpu.regs.set_dead(true);
  read_raw_features(gpu.regs, true, &raw);
  CHECK(raw.js_features[15] == 0xFFFFFFFFu);
  CHECK(decode_properties(raw, Reading::Linux, &p) == PropertiesError::NotBifrost);
  for (PropertiesError e : {PropertiesError::None, PropertiesError::NotBifrost, PropertiesError::NoL2}) CHECK(properties_error_name(e)[0] != 0);
}

void test_coherency() {
  CHECK(choose_coherency(false, 3).protocol == reg::kCoherencyNone && !choose_coherency(false, 3).warning);
  CHECK(choose_coherency(true, 3).protocol == reg::kCoherencyAce);
  CHECK(choose_coherency(true, 2).protocol == reg::kCoherencyAce);
  CHECK(choose_coherency(true, 1).protocol == reg::kCoherencyAceLite);
  const CoherencyChoice none = choose_coherency(true, 0);
  CHECK(none.protocol == reg::kCoherencyNone && none.warning);
  // Without COHERENCY_REG only ACE-Lite is assumed.
  FakeDriverTime time;
  FakeMaliBifrostGpu gpu(time);
  RawFeatures raw;
  read_raw_features(gpu.regs, false, &raw);
  CHECK(raw.coherency_features == reg::kCoherencyFeatureAceLite && gpu.regs.read_count(reg::kCoherencyFeatures) == 0);
  program_coherency(gpu.regs, reg::kCoherencyAceLite, true);
  CHECK(gpu.regs.peek(reg::kCoherencyEnable) == reg::kCoherencyAceLite);
  program_coherency(gpu.regs, reg::kCoherencyAce, false);
  CHECK(gpu.regs.writes_to(reg::kCoherencyEnable).size() == 1);
}

Properties props_for(uint32_t gpu_id, uint32_t coherency_features = 1, Reading reading = Reading::Linux) {
  FakeDriverTime time;
  FakeMaliBifrostGpu::Config cfg;
  cfg.gpu_id = gpu_id;
  cfg.coherency_features = coherency_features;
  FakeMaliBifrostGpu gpu(time, cfg);
  RawFeatures raw;
  read_raw_features(gpu.regs, true, &raw);
  Properties p;
  (void)decode_properties(raw, reading, &p);
  return p;
}

void test_config_values() {
  const ConfigOverrides none;
  // G71 r0p0 status 1: ACE-only coherency forces both advertised (0xC); T76X_3953 sets the tiler clock-gate override; 2-bit L2 limits.
  ConfigValues v = config_values(props_for(id_of(6, 0, 0, 0x0001), 2), reg::kCoherencyAce, none);
  CHECK(v.jm_config == 0xC && v.shader_config == 0);
  CHECK(v.tiler_mask == 1 && v.tiler_value == 1);
  CHECK(v.l2_mmu_mask == (reg::kL2MmuConfigLimitExternalReads2bit.mask() | reg::kL2MmuConfigLimitExternalWrites2bit.mask() | reg::kL2MmuConfigAllowSnoopDisparity));
  CHECK(v.l2_mmu_value == reg::kL2MmuConfigAllowSnoopDisparity);
  // G71 r0p1 with ACE-Lite: nothing forced, no tiler override.
  v = config_values(props_for(id_of(6, 0, 0, 0x0010), 3), reg::kCoherencyAceLite, none);
  CHECK(v.jm_config == 0 && v.tiler_mask == 0 && v.l2_mmu_value == 0);
  // G76: IDVS group size 0xF, TLS hashing, 3-bit limits.
  v = config_values(props_for(id_of(7, 2, 1, 0)), reg::kCoherencyNone, none);
  CHECK(v.jm_config == 0xFu << 16 && v.shader_config == 1u << 17);
  CHECK(v.l2_mmu_mask == (reg::kL2MmuConfigLimitExternalReads3bit.mask() | reg::kL2MmuConfigLimitExternalWrites3bit.mask()) && v.l2_mmu_value == 0);
  // G52 under the two readings.
  CHECK(config_values(props_for(id_of(7, 2, 2, 0)), 31, none).shader_config == 0);
  CHECK(config_values(props_for(id_of(7, 2, 2, 0), 1, Reading::Kbase), 31, none).shader_config == 1u << 17);
  // Overrides.
  ConfigOverrides o;
  o.has_idvs_group_size = true;
  o.idvs_group_size = 0x100;   // clamped
  CHECK(config_values(props_for(id_of(7, 2, 1, 0)), 31, o).jm_config == 0x3Fu << 16);
  o.has_jm = o.has_shader = o.has_tiler = o.has_mmu = true;
  o.jm = 0x11;
  o.shader = 0x22;
  o.tiler = 0x33;
  o.mmu = 0x44;
  o.amlogic_power_override = true;
  v = config_values(props_for(id_of(7, 2, 1, 0)), 31, o);
  CHECK(v.jm_config == 0x11 && v.shader_config == 0x22 && v.tiler_mask == 0xFFFFFFFF && v.tiler_value == 0x33 && v.l2_mmu_mask == 0xFFFFFFFF && v.l2_mmu_value == 0x44);
  CHECK(v.power_override && v.power_override1 == 0x00200FFF);
}

void test_program_config() {
  FakeDriverTime time;
  FakeMaliBifrostGpu::Config cfg;
  cfg.l2_mmu_config_reset = 0xFFFFFFFF;
  cfg.tiler_config_reset = 0x40;
  FakeMaliBifrostGpu gpu(time, cfg);
  ConfigValues v;
  v.jm_config = 0x000F0000;
  v.shader_config = 0;   // not written
  v.tiler_mask = 1;
  v.tiler_value = 1;
  v.l2_mmu_mask = 0x3F000000;
  v.l2_mmu_value = 0;
  v.power_override = true;
  program_config(gpu.regs, v);
  CHECK(gpu.regs.writes_to(reg::kJmConfig) == std::vector<uint64_t>{0x000F0000});
  CHECK(gpu.regs.writes_to(reg::kShaderConfig).empty());
  CHECK(gpu.regs.peek(reg::kTilerConfig) == 0x41);
  CHECK(gpu.regs.peek(reg::kL2MmuConfig) == 0xC0FFFFFFu);
  CHECK(gpu.regs.wrote_in_order({{reg::kPwrKey, 0x2968A819}, {reg::kPwrOverride1, 0x00200FFF}}));
  CHECK(gpu.regs.violations().empty());
}

void test_generated_tables() {
  // Spot checks of the generated header against the Registers companion.
  CHECK(reg::kGpuId == 0x0000 && reg::kGpuCmd == 0x0030 && reg::kL2MmuConfig == 0x0F0C && reg::kCoherencyEnable == 0x0304);
  CHECK(reg::kJobIntRawstat == 0x1000 && reg::js(1, reg::kJsHeadLo) == 0x1880 && reg::js(0, reg::kJsCommandNext) == 0x1860);
  CHECK(reg::kMmuIntRawstat == 0x2000 && reg::as(1, reg::kAsTranstabLo) == 0x2440 && reg::as(0, reg::kAsStatus) == 0x2428);
  CHECK(reg::kGpuIrqResetCompleted == 0x100 && reg::kGpuIrqCleanCachesCompleted == 0x20000);
  CHECK(strcmp(reg::exception_name(0x40), "JOB_CONFIG_FAULT") == 0);
  CHECK(strcmp(reg::exception_name(0x01), "DONE") == 0 && strcmp(reg::exception_name(0xC1), "TRANSLATION_FAULT_1") == 0);
}

}  // namespace

int main() {
  test_gpu_id_fields();
  test_every_product();
  test_model_data();
  test_features();
  test_errata();
  test_properties_from_registers();
  test_properties_failures();
  test_coherency();
  test_config_values();
  test_program_config();
  test_generated_tables();
  if (g_failed) {
    printf("MaliBifrostModelTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliBifrostModelTest: all passed\n");
  return 0;
}
