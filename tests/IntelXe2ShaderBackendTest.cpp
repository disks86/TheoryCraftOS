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

// The shader back end of Xe2/Xe3 devices (Xe2Xe3.md 11.6, 1.6, 1.3): the EU unit's traits for each identified device, the shader
// stepping, Crescent Island without one, and a vertex and a fragment program compiled for each generation through the object the
// instance offers.
#include <stdio.h>
#include <stdlib.h>
#include <atomic>
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2ShaderBackend.hpp"

using namespace hardware;
using namespace hardware::intel_xe2;
namespace eu = hardware::intel_eu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct HeapAllocator final : allocators::IAllocator {
  std::atomic<int64_t> live{0};
  void* allocate(uint64_t size) override { return allocate_aligned(size, 16); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    void* p = aligned_alloc(alignment, (size + alignment - 1) / alignment * alignment);
    if (p) ++live;
    return p;
  }
  void deallocate(void* p) override {
    if (p) --live;
    free(p);
  }
};

uint32_t gmd(uint32_t arch, uint32_t release, uint32_t revision) { return (arch << 22) | (release << 14) | revision; }

// An identity as 7.1 step 7 reads it: `graphics` and `media` as major * 100 + minor.
Xe2Identity identity_of(uint16_t device, uint8_t revision, uint16_t graphics, uint16_t media) {
  Xe2PciId pci{};
  const PciMatch match = match_pci(kIntelVendor, device, 0x03, 0x00, true, &pci);
  CHECK(match == PciMatch::Match);
  Xe2Identity id;
  const IdentifyStatus status = identify(pci, revision, gmd(graphics / 100u, graphics % 100u, 0), gmd(media / 100u, media % 100u, 0), &id);
  CHECK(status == IdentifyStatus::Ok);
  return id;
}

void test_platform_and_stepping() {
  CHECK(eu_platform(Xe2Platform::LunarLake) == eu::Platform::LunarLake);
  CHECK(eu_platform(Xe2Platform::Battlemage) == eu::Platform::Battlemage);
  CHECK(eu_platform(Xe2Platform::PantherLake) == eu::Platform::PantherLake);
  CHECK(eu_platform(Xe2Platform::WildcatLake) == eu::Platform::WildcatLake);
  CHECK(eu_platform(Xe2Platform::NovaLakeS) == eu::Platform::NovaLakeU);
  CHECK(eu_platform(Xe2Platform::NovaLakeP) == eu::Platform::Unknown);
  CHECK(eu_platform(Xe2Platform::CrescentIsland) == eu::Platform::Unknown);
  CHECK(eu_platform(Xe2Platform::Count) == eu::Platform::Unknown);
  // 1.6: LNL and BMG 0 = A0, 1 = A1, 4 = B0; PTL 0 = A0, 4 = B0; NVL-P 0 = A0; anything else a release stepping.
  CHECK(eu_stepping(Xe2Platform::LunarLake, 0) == eu::kSteppingA0);
  CHECK(eu_stepping(Xe2Platform::LunarLake, 1) == 0x01);
  CHECK(eu_stepping(Xe2Platform::LunarLake, 4) == eu::kSteppingB0);
  CHECK(eu_stepping(Xe2Platform::LunarLake, 2) == eu::kSteppingProduction);
  CHECK(eu_stepping(Xe2Platform::Battlemage, 1) == 0x01);
  CHECK(eu_stepping(Xe2Platform::Battlemage, 8) == eu::kSteppingProduction);
  CHECK(eu_stepping(Xe2Platform::PantherLake, 4) == eu::kSteppingB0);
  CHECK(eu_stepping(Xe2Platform::PantherLake, 1) == eu::kSteppingProduction);
  CHECK(eu_stepping(Xe2Platform::NovaLakeP, 0) == eu::kSteppingA0);
  CHECK(eu_stepping(Xe2Platform::NovaLakeP, 4) == eu::kSteppingProduction);
  CHECK(eu_stepping(Xe2Platform::WildcatLake, 0) == eu::kSteppingProduction);
  CHECK(eu_stepping(Xe2Platform::NovaLakeS, 0) == eu::kSteppingProduction);
}

struct Case {
  uint16_t device;
  uint8_t revision;
  uint16_t graphics, media;
  eu::Generation generation;
  eu::Platform platform;
  uint8_t stepping;
  bool multiply;
};

constexpr Case kCases[] = {
    {0x6420, 0, 2004, 2000, eu::Generation::Xe2, eu::Platform::LunarLake, eu::kSteppingA0, false},
    {0x64A0, 4, 2004, 2000, eu::Generation::Xe2, eu::Platform::LunarLake, eu::kSteppingB0, false},
    {0xE20B, 1, 2001, 1301, eu::Generation::Xe2, eu::Platform::Battlemage, 0x01, false},
    {0xE220, 9, 2002, 1301, eu::Generation::Xe2, eu::Platform::Battlemage, eu::kSteppingProduction, false},
    {0xB080, 4, 3000, 3000, eu::Generation::Xe3, eu::Platform::PantherLake, eu::kSteppingB0, false},
    {0xB0B0, 0, 3001, 3000, eu::Generation::Xe3, eu::Platform::PantherLake, eu::kSteppingA0, false},
    {0xFD80, 0, 3003, 3002, eu::Generation::Xe3, eu::Platform::WildcatLake, eu::kSteppingProduction, false},
    {0xD741, 0, 3004, 3500, eu::Generation::Xe3, eu::Platform::NovaLakeU, eu::kSteppingProduction, false},
    {0xD740, 0, 3005, 3500, eu::Generation::Xe3, eu::Platform::NovaLakeU, eu::kSteppingProduction, false},
    {0xD750, 0, 3510, 3500, eu::Generation::Xe3P, eu::Platform::Unknown, eu::kSteppingA0, true},
};

void test_traits() {
  for (const Case& c : kCases) {
    const Xe2Identity id = identity_of(c.device, c.revision, c.graphics, c.media);
    const Optional<eu::DeviceTraits> t = eu_device_traits(id);
    CHECK(t.has_value());
    if (!t.has_value()) continue;
    CHECK(t.value().generation == c.generation);
    CHECK(t.value().platform == c.platform);
    CHECK(t.value().stepping == c.stepping);
    CHECK(t.value().float64 && t.value().int64 && t.value().half_float);
    CHECK(t.value().dword_multiply == c.multiply);
    CHECK(!t.value().restricted_64bit);
  }
  // Crescent Island (35.11): no render engine, no back end.
  const Xe2Identity cri = identity_of(0x674C, 0, 3511, 3503);
  CHECK(!eu_device_traits(cri).has_value());
  // An identity that was not read.
  CHECK(!eu_device_traits(Xe2Identity()).has_value());
}

constexpr const char* kVertex =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..3]\nDCL TEMP[0]\n"
    "MUL TEMP[0], IN[0].xxxx, CONST[0]\nMAD TEMP[0], IN[0].yyyy, CONST[1], TEMP[0]\nMAD TEMP[0], IN[0].zzzz, CONST[2], TEMP[0]\n"
    "MAD OUT[0], IN[0].wwww, CONST[3], TEMP[0]\nMOV OUT[1], IN[1]\nEND\n";
constexpr const char* kFragment =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL TEMP[0]\nDCL CONST[0]\n"
    "UMUL TEMP[0].x, CONST[0].xxxx, CONST[0].yyyy\nMUL OUT[0], IN[0], CONST[0]\nEND\n";

bool compile(gpu::IShaderBackend& backend, HeapAllocator& heap, gpu::ShaderBackendStage stage, const char* text, eu::Generation g) {
  gpu::ShaderBinary bin(heap);
  gpu::ShaderSource src;
  src.stage = stage;
  src.text = StringView(text);
  const gpu::ShaderError error = backend.compile(src, gpu::ShaderOptions(), bin);
  if (error != gpu::ShaderError::None) {
    printf("  compile: %s: %s (line %u)\n", gpu::shader_error_name(error), bin.message, bin.line);
    return false;
  }
  bool ok = bin.code.size() > 0 && bin.code.size() % 8 == 0;
  ok &= bin.metadata.target[eu::shader_target::kGeneration] == static_cast<uint32_t>(g);
  // Xe2 and later dispatch fragment kernels at SIMD16 by default and vertex kernels at SIMD16 (ExecutionUnitIsa.md 18).
  ok &= bin.metadata.target[eu::shader_target::kDispatchSimd] == 16;
  ok &= bin.metadata.target[eu::shader_target::kPrefetchPadding] > 0;
  return ok;
}

void test_compile() {
  HeapAllocator heap;
  for (const Case& c : kCases) {
    const Xe2Identity id = identity_of(c.device, c.revision, c.graphics, c.media);
    IntelXe2ShaderCompiler compiler;
    CHECK(compiler.backend() == nullptr);
    CHECK(compiler.attach(heap, id));
    gpu::IShaderBackend* backend = compiler.backend();
    CHECK(backend != nullptr);
    if (!backend) continue;
    CHECK(compiler.eu_backend()->device().generation == c.generation);
    CHECK(backend->supports(gpu::ShaderBackendStage::Vertex));
    CHECK(backend->supports(gpu::ShaderBackendStage::Fragment));
    CHECK(!backend->supports(gpu::ShaderBackendStage::Compute));
    CHECK(backend->name()[0] == 'I');
    CHECK(compile(*backend, heap, gpu::ShaderBackendStage::Vertex, kVertex, c.generation));
    CHECK(compile(*backend, heap, gpu::ShaderBackendStage::Fragment, kFragment, c.generation));
    // A stage the back end does not compile is refused, a broken program is a parse error.
    gpu::ShaderBinary bin(heap);
    gpu::ShaderSource src;
    src.stage = gpu::ShaderBackendStage::Compute;
    src.text = StringView("COMP\nEND\n");
    CHECK(backend->compile(src, gpu::ShaderOptions(), bin) != gpu::ShaderError::None);
    src.stage = gpu::ShaderBackendStage::Fragment;
    src.text = StringView("FRAG\nMOV OUT[0], NOPE[0]\nEND\n");
    CHECK(backend->compile(src, gpu::ShaderOptions(), bin) != gpu::ShaderError::None);
    compiler.detach();
    CHECK(compiler.backend() == nullptr);
  }
  // Crescent Island: attach refuses and leaves none; a later attach for another device works on the same object.
  IntelXe2ShaderCompiler compiler;
  CHECK(!compiler.attach(heap, identity_of(0x674C, 0, 3511, 3503)));
  CHECK(compiler.backend() == nullptr);
  CHECK(compiler.attach(heap, identity_of(0x6420, 0, 2004, 2000)));
  CHECK(compiler.backend() != nullptr);
  CHECK(!compiler.attach(heap, Xe2Identity()));
  CHECK(compiler.backend() == nullptr);
  CHECK(heap.live.load() == 0);
}

}  // namespace

int main() {
  test_platform_and_stepping();
  test_traits();
  test_compile();
  if (g_failed) {
    printf("IntelXe2ShaderBackendTest: %d check(s) failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2ShaderBackendTest: all checks passed\n");
  return 0;
}
