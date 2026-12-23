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

// Identification of the Mali CSF GPUs (MaliValhallCsf/MaliCsfGpuId) against docs/Hardware/Arm/MaliValhallCsf.md sections 1, 5.1, 5.6, 7.1:
// GPU_ID decoding (32-bit and the v15 wide form), the naming rules, Mesa's model rows, firmware names, the feature reads per architecture, the
// doorbell count and the coherency choice.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include "FakeMaliCsfGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfGpuId.hpp"

using namespace hardware;
using namespace hardware::mali_csf;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// A window whose register 0 answers a 32-bit and a 64-bit read differently (the v15 GPU_ID / GPU_WIDE_ID pair).
class WideIdSpace final : public driver::IRegisterSpace {
 public:
  uint32_t id32 = 0;
  uint64_t id64 = 0;
  uint32_t reads32 = 0, reads64 = 0;
  uint64_t read(uint64_t offset, uint8_t bytes) override {
    if (offset != 0) return 0;
    if (bytes == 8) return ++reads64, id64;
    return ++reads32, id32;
  }
  void write(uint64_t, uint8_t, uint64_t) override {}
  uint64_t length() const override { return 0x1000; }
};

GpuInfo info_with(uint64_t shader_present, uint64_t gpu_features, uint32_t core_features = 0) {
  GpuInfo info;
  info.shader_present = shader_present;
  info.gpu_features = gpu_features;
  info.core_features = core_features;
  return info;
}
GpuId id_of(uint32_t major, uint32_t minor, uint32_t prod, uint32_t rev = 0) { return decode_gpu_id(major << 28 | minor << 24 | rev << 20 | prod << 16); }

void test_decode() {
  const GpuId id = decode_gpu_id(0xA8671234);
  CHECK(id.arch_major == 10 && id.arch_minor == 8 && id.arch_rev == 6 && id.prod_major == 7);
  CHECK(id.ver_major == 1 && id.ver_minor == 0x23 && id.ver_status == 4 && !id.wide);
  CHECK(id.arch_id() == 0x0A0806 && id.product_id() == 0x0A080607 && id.mesa_product_id() == 0x0A0807);
  const GpuId wide = decode_gpu_wide_id(0xF0000000, 0x0F08'0203'0045'6789ull);
  CHECK(wide.wide && wide.arch_major == 15 && wide.arch_minor == 8 && wide.arch_rev == 2 && wide.prod_major == 3);
  CHECK(wide.ver_major == 0x45 && wide.ver_minor == 0x67 && wide.ver_status == 0x89 && wide.raw64 == 0x0F08'0203'0045'6789ull);
  CHECK(power_family(id_of(10, 8, 7)) == PowerFamily::GpuControl && power_family(id_of(13, 8, 0)) == PowerFamily::GpuControl);
  CHECK(power_family(id_of(14, 8, 0)) == PowerFamily::PwrControl && power_family(id_of(9, 2, 0)) == PowerFamily::Unsupported);
  CHECK(power_family(wide) == PowerFamily::Unsupported);
}

void test_read_id() {
  WideIdSpace space;
  GpuId id;
  space.id32 = 0;
  CHECK(read_gpu_id(space, &id) == Status::NotResponding);
  space.id32 = 0xFFFFFFFF;
  CHECK(read_gpu_id(space, &id) == Status::NotResponding);
  space.id32 = 0xC8001000;
  CHECK(read_gpu_id(space, &id) == Status::Ok && id.arch_major == 12 && !id.wide && space.reads64 == 0);
  space.id32 = 0xF0000000;
  space.id64 = 0x0F0E000100000000ull;
  CHECK(read_gpu_id(space, &id) == Status::Ok && id.wide && id.arch_major == 15 && id.arch_minor == 14 && id.prod_major == 1 && space.reads64 == 1);
  space.id64 = 0;
  CHECK(read_gpu_id(space, &id) == Status::NotResponding);
}

void test_names() {
  struct Case {
    uint32_t major, prod;
    uint64_t shaders, features;
    const char* name;
  };
  const Case cases[] = {
      {10, 2, 0xFF, 0, "Mali-G710"},           {10, 3, 1, 0, "Mali-G510"},          {10, 4, 1, 0, "Mali-G310"},
      {10, 7, 0x50005, 0, "Mali-G610"},        {11, 2, 0x3FF, 4, "Mali-G715-Immortalis"},
      {11, 2, 0x3FF, 0, "Mali-G715"},          {11, 2, 0x7F, 4, "Mali-G715"},       {11, 2, 0x3F, 4, "Mali-G615"},
      {11, 3, 0xFFFF, 4, "Mali-G615"},         {12, 0, 0x3FF, 4, "Mali-G720-Immortalis"}, {12, 0, 0x1FF, 4, "Mali-G720"},
      {12, 0, 0x3F, 0, "Mali-G720"},           {12, 0, 0x1F, 0, "Mali-G620"},       {12, 1, 0xFFF, 0, "Mali-G620"},
      {13, 0, 0xFFF, 4, "Mali-G925-Immortalis"}, {13, 0, 0xFFF, 0, "Mali-G725"},    {13, 0, 0x1F, 0, "Mali-G625"},
      {13, 1, 0x1, 0, "Mali-G625"},            {14, 0, 1, 0, "Mali-G1-Ultra"},      {14, 1, 1, 0, "Mali-G1-Premium"},
      {14, 3, 1, 0, "Mali-G1-Pro"},            {14, 2, 1, 0, "Mali-unknown"},       {9, 2, 1, 0, "Mali-unknown"},
  };
  for (const Case& c : cases) CHECK(std::string(gpu_name(id_of(c.major, 8, c.prod), info_with(c.shaders, c.features))) == c.name);
  CHECK(std::string(gpu_codename(id_of(10, 8, 7))) == "LODX" && std::string(gpu_codename(id_of(14, 8, 3))) == "LDRX" && gpu_codename(id_of(14, 8, 2)) == nullptr);
}

void test_models() {
  const ModelConstants* g610 = model_constants(id_of(10, 8, 7), info_with(0x50005, 0));
  CHECK(g610 && std::string(g610->name) == "Mali-G610" && g610->colour_tile_buffer_bytes == 32768 && g610->z_tile_buffer_bytes == 16384 && g610->fma_rate == 64);
  const uint32_t g310_colour[] = {16384, 16384, 16384, 32768, 32768};
  const uint8_t g310_texel[] = {2, 4, 4, 8, 8}, g310_fma[] = {16, 32, 48, 48, 64};
  for (uint32_t v = 0; v < 5; ++v) {
    const ModelConstants* m = model_constants(id_of(10, 12, 4), info_with(1, 0, v));
    CHECK(m && m->colour_tile_buffer_bytes == g310_colour[v] && m->texel_rate == g310_texel[v] && m->fma_rate == g310_fma[v]);
    CHECK(m && m->name[10] == static_cast<char>('1' + v));
  }
  CHECK(model_constants(id_of(10, 12, 4), info_with(1, 0, 5)) == nullptr);
  const ModelConstants* imm = model_constants(id_of(11, 8, 2), info_with(0x3FF, 4, 4));
  CHECK(imm && std::string(imm->name) == "Mali-G715-Immortalis" && imm->fma_rate == 64);
  const ModelConstants* g715 = model_constants(id_of(11, 8, 2), info_with(0x3FF, 0, 4));
  CHECK(g715 && std::string(g715->name) == "Mali-G715" && g715->fma_rate == 128);
  CHECK(model_constants(id_of(11, 8, 2), info_with(0x3FF, 0, 3)) == nullptr);   // variant 4 only
  const ModelConstants* g720 = model_constants(id_of(12, 8, 0), info_with(0xFF, 0, 4));
  CHECK(g720 && g720->colour_tile_buffer_bytes == 65536 && g720->z_tile_buffer_bytes == 32768);
  const ModelConstants* g725 = model_constants(id_of(13, 8, 0), info_with(0xFF, 0, 4));
  CHECK(g725 && g725->z_tile_buffer_bytes == 65536);
  const ModelConstants* pro1 = model_constants(id_of(14, 8, 3), info_with(1, 0, 1));
  CHECK(pro1 && pro1->texel_rate == 4 && pro1->fma_rate == 64);
  CHECK(model_constants(id_of(10, 8, 3), info_with(1, 0)) == nullptr);   // G510: not in Mesa's table
}

void test_firmware_names() {
  FirmwareName name;
  CHECK(firmware_name(id_of(10, 8, 7), &name) && name.equals("arm/mali/arch10.8/mali_csffw.bin"));
  CHECK(firmware_name(id_of(10, 12, 4), &name) && name.equals("arm/mali/arch10.12/mali_csffw.bin"));
  CHECK(firmware_name(id_of(14, 8, 0), &name) && name.equals("arm/mali/arch14.8/mali_csffw.bin"));
}

void test_doorbells_coherency() {
  CHECK(doorbell_count(0x200000) == 24 && doorbell_count(0x480000) == 64 && doorbell_count(0x90000) == 1);
  CHECK(doorbell_count(0x80000) == 0 && doorbell_count(0x8FFFF) == 0 && doorbell_count(0x490000) == 0 && doorbell_count(0) == 0);
  uint32_t protocol = 7;
  CHECK(choose_coherency(false, 0, &protocol) && protocol == 31);
  CHECK(choose_coherency(true, 1, &protocol) && protocol == 0);
  CHECK(choose_coherency(true, 3, &protocol) && protocol == 0);   // ACE is never chosen
  protocol = 7;
  CHECK(!choose_coherency(true, 2, &protocol) && protocol == 7);
}

void test_read_info() {
  // v10.8: CORE_FEATURES, GPU_FEATURES and PRFCNT_FEATURES are not read; PRESENT masks from GPU_CONTROL.
  FakeMaliCsfGpu::Config config;
  config.core_features = 0x44;
  config.gpu_features = 0x24;
  config.prfcnt_features = 2;
  {
    FakeMaliCsfGpu gpu(config);
    GpuId id;
    GpuInfo info;
    CHECK(read_gpu_id(gpu.registers(), &id) == Status::Ok);
    CHECK(read_gpu_info(gpu.registers(), id, 0, &info) == Status::Ok);
    CHECK(info.core_features == 0 && info.gpu_features == 0 && info.prfcnt_features == 0 && gpu.registers().read_count(0x008) == 0);
    CHECK(info.shader_present == 0x50005 && info.l2_present == 1 && info.tiler_present == 1 && info.shader_core_count() == 4);
    CHECK(info.va_bits() == 0x30 && info.pa_bits() == 0x28 && info.l2_line_bytes() == 64 && info.l2_slices() == 1 && info.ace_lite());
    CHECK(info.as_present == 0xFF && info.csf_id == config.csf_id && info.counter_block_bytes() == 256 && !info.shader_present_overridden);
    CHECK(info.tiler_bin_bytes_log2() == 9 && info.tiler_max_levels() == 8 && info.thread_max_registers() == 0x400 && info.thread_max_task_queue() == 4);
    CHECK(gpu.registers().violations().empty());
    // The nvmem override.
    CHECK(read_gpu_info(gpu.registers(), id, 0x1F, &info) == Status::Ok && info.shader_present == 0x1F && info.shader_present_overridden);
  }
  // v11.8.7: everything; the counter block size from PRFCNT_FEATURES.
  config.gpu_id = 0xB8720000;
  {
    FakeMaliCsfGpu gpu(config);
    GpuId id;
    GpuInfo info;
    CHECK(read_gpu_id(gpu.registers(), &id) == Status::Ok && id.arch_major == 11 && id.arch_rev == 7);
    CHECK(read_gpu_info(gpu.registers(), id, 0, &info) == Status::Ok);
    CHECK(info.core_features == 0x44 && info.gpu_features == 0x24 && info.ray_intersection() && info.ray_traversal() && info.prfcnt_features == 2);
    CHECK(info.counter_block_bytes() == 512 && info.core_variant() == 0x44);
  }
  // v11.8.6: no PRFCNT_FEATURES yet.
  config.gpu_id = 0xB8620000;
  {
    FakeMaliCsfGpu gpu(config);
    GpuId id;
    GpuInfo info;
    CHECK(read_gpu_id(gpu.registers(), &id) == Status::Ok && read_gpu_info(gpu.registers(), id, 0, &info) == Status::Ok);
    CHECK(info.prfcnt_features == 0 && gpu.registers().read_count(0x068) == 0);
  }
  // v14: PRESENT masks from PWR_CONTROL, GPU_CONTROL 0x100..0x260 untouched, no CSF_ID.
  config.gpu_id = 0xE8000000;
  config.shader_present = 0xFFF;
  config.l2_present = 1;
  {
    FakeMaliCsfGpu gpu(config);
    GpuId id;
    GpuInfo info;
    CHECK(read_gpu_id(gpu.registers(), &id) == Status::Ok && read_gpu_info(gpu.registers(), id, 0, &info) == Status::Ok);
    CHECK(info.shader_present == 0xFFF && info.l2_present == 1 && info.csf_id == 0);
    bool touched = false;
    for (const auto& access : gpu.registers().accesses()) touched |= (access.offset >= 0x100 && access.offset < 0x270) || access.offset == 0x1C;
    CHECK(!touched);
  }
  // Unsupported architectures are refused.
  GpuInfo info;
  FakeMaliCsfGpu gpu(config);
  CHECK(read_gpu_info(gpu.registers(), id_of(9, 2, 0), 0, &info) == Status::Unsupported);
  CHECK(read_gpu_info(gpu.registers(), decode_gpu_wide_id(0xF0000000, 0x0F08000000000000ull), 0, &info) == Status::Unsupported);
}

}  // namespace

int main() {
  test_decode();
  test_read_id();
  test_names();
  test_models();
  test_firmware_names();
  test_doorbells_coherency();
  test_read_info();
  if (g_failed) {
    printf("MaliCsfGpuIdTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliCsfGpuIdTest: all passed\n");
  return 0;
}
