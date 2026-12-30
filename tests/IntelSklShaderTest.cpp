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

// The shader compiler a Gen9 instance offers (docs/Hardware/DriverArchitecture.md 4.4; docs/Hardware/Intel/Gen9Skylake.md 1.2, 11.6):
//
//  - eu_stepping(): every stepping of 1.2 in the ExecutionUnitIsa unit's encoding, None and Future as production parts;
//  - eu_device_traits(): Gen9 for every platform, the LP parts named (no 32x32 multiply, the 64-bit restrictions: 11.6), the big-core parts
//    the generation's defaults, an identity of no Gen9 platform refused; checked for every device ID of the table of 1.1;
//  - the instance: no shader_backend() before start() or after stop(), the EU back end while the GT runs, on Skylake, Kaby Lake and
//    Broxton boards; vertex and fragment programs compiled to Gen9 kernels identical to the EU unit's own back end with the same traits,
//    the LP part's integer multiply lowered differently from the big core's; the refusals (no program, a parse error with its line, a stage
//    the back end does not have) passed through.
#include <stdio.h>
#include <string.h>
#include <utility>
#include "FakeIntelSklBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklInstance.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklShaders.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

using namespace hardware;
using namespace hardware::intel_skl;
using drivertest::FakeIntelSklBoard;
using hardware::driver::DriverHost;
using hardware::driver::DriverRegistry;
namespace eu = hardware::intel_eu;

namespace {

constexpr const char* kVertex =
    "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..3]\nDCL TEMP[0]\n"
    "MUL TEMP[0], IN[0].xxxx, CONST[0]\nMAD TEMP[0], IN[0].yyyy, CONST[1], TEMP[0]\nMAD TEMP[0], IN[0].zzzz, CONST[2], TEMP[0]\n"
    "MAD OUT[0], IN[0].wwww, CONST[3], TEMP[0]\nMOV OUT[1], IN[0]\nEND\n";
constexpr const char* kFragment =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\nDCL TEMP[0]\n"
    "TEX TEMP[0], IN[0], SAMP[0], 2D\nMUL OUT[0], TEMP[0], IN[0].wwww\nEND\n";
// A 32x32 integer multiply: one MUL on the big core, lowered on the LP parts (11.6).
constexpr const char* kMultiply =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nMOV OUT[0], IN[0]\nUMUL OUT[1], IN[0], IN[1]\nEND\n";

bool same_code(const gpu::ShaderBinary& a, const gpu::ShaderBinary& b) {
  const ConstByteView x = a.code.view(), y = b.code.view();
  if (x.size() != y.size()) return false;
  for (size_t i = 0; i < x.size(); ++i)
    if (x[i] != y[i]) return false;
  return true;
}

gpu::ShaderError compile(const gpu::IShaderBackend& backend, gpu::ShaderBackendStage stage, const char* text, gpu::ShaderBinary& out) {
  gpu::ShaderSource source;
  source.stage = stage;
  source.text = StringView(text);
  return backend.compile(source, gpu::ShaderOptions{}, out);
}

void test_steppings() {
  CHECK(eu_stepping(Stepping::None) == eu::kSteppingProduction);
  CHECK(eu_stepping(Stepping::Future) == eu::kSteppingProduction);
  CHECK(eu_stepping(Stepping::A0) == eu::kSteppingA0);
  CHECK(eu_stepping(Stepping::B0) == eu::kSteppingB0);
  CHECK(eu_stepping(Stepping::C0) == 0x20 && eu_stepping(Stepping::D0) == 0x30 && eu_stepping(Stepping::D1) == 0x31);
  CHECK(eu_stepping(Stepping::E0) == 0x40 && eu_stepping(Stepping::F0) == 0x50 && eu_stepping(Stepping::G0) == 0x60);
  CHECK(eu_stepping(Stepping::H0) == 0x70 && eu_stepping(Stepping::I1) == 0x81 && eu_stepping(Stepping::J0) == 0x90);
  // Ascending with the stepping order, so the EU unit's "before" comparisons agree with this unit's.
  for (uint32_t s = static_cast<uint32_t>(Stepping::A0); s < static_cast<uint32_t>(Stepping::Future); ++s)
    CHECK(eu_stepping(static_cast<Stepping>(s)) < eu_stepping(static_cast<Stepping>(s + 1)));
  // Out of range: a production part.
  CHECK(eu_stepping(static_cast<Stepping>(200)) == eu::kSteppingProduction);
}

void test_traits() {
  uint32_t lp = 0, big = 0;
  for (uint32_t i = 0; i < kDeviceCount; ++i) {
    IntelSklIdentity identity;
    CHECK(identify(kDeviceTable[i].device_id, 0x2, &identity));
    const Optional<eu::DeviceTraits> traits = eu_device_traits(identity);
    CHECK(traits.has_value());
    if (!traits.has_value()) continue;
    const eu::DeviceTraits& t = traits.value();
    CHECK(t.generation == eu::Generation::Gen9);
    CHECK(t.stepping == eu_stepping(identity.stepping));
    CHECK(t.half_float && t.float64 && t.int64);
    if (identity.lp()) {
      ++lp;
      CHECK(t.platform == (identity.broxton() ? eu::Platform::Broxton : eu::Platform::GeminiLake));
      CHECK(!t.dword_multiply && t.restricted_64bit);
    } else {
      ++big;
      CHECK(t.platform == eu::Platform::Unknown);
      CHECK(t.dword_multiply && !t.restricted_64bit);
    }
  }
  CHECK(lp > 0 && big > 0);
  // An identity identify() never makes.
  IntelSklIdentity none;
  CHECK(!eu_device_traits(none).has_value());
  none.platform = intel_mem::Platform::IceLake;
  CHECK(!eu_device_traits(none).has_value());
}

IntelSklInstance* start_on(FakeIntelSklBoard& board, DriverRegistry& registry, DriverHost& host) {
  register_intel_skl(registry);
  return static_cast<IntelSklInstance*>(host.bind_pci(board.pci().info()));
}

void test_instance(uint16_t device_id, uint8_t revision, bool lp) {
  FakeIntelSklBoard board(device_id, revision);
  DriverRegistry registry;
  register_intel_skl(registry);
  const driver::DriverDescription* d = registry.by_name("intel-skl");
  CHECK(d != nullptr);
  if (!d) return;
  UniquePointer<driver::IDriverInstance> owned = d->create(board.context());
  CHECK(owned);
  if (!owned) return;
  IntelSklInstance* instance = static_cast<IntelSklInstance*>(owned.get());
  // Nothing before start().
  CHECK(instance->shader_backend() == nullptr);
  CHECK(instance->start());
  gpu::IShaderBackend* backend = instance->shader_backend();
  CHECK(backend != nullptr);
  if (!backend) return;
  CHECK(strcmp(backend->name(), eu::IntelEuShaderBackend(board.arena(), eu::default_device_traits(eu::Generation::Gen9)).name()) == 0);
  CHECK(backend->supports(gpu::ShaderBackendStage::Vertex) && backend->supports(gpu::ShaderBackendStage::Fragment));
  CHECK(!backend->supports(gpu::ShaderBackendStage::Compute) && !backend->supports(gpu::ShaderBackendStage::Geometry));

  const Optional<eu::DeviceTraits> traits = eu_device_traits(instance->identity());
  CHECK(traits.has_value());
  if (!traits.has_value()) return;
  const eu::IntelEuShaderBackend reference(board.arena(), traits.value());
  for (const auto& [stage, text] : {std::pair{gpu::ShaderBackendStage::Vertex, kVertex}, std::pair{gpu::ShaderBackendStage::Fragment, kFragment},
                                    std::pair{gpu::ShaderBackendStage::Vertex, kMultiply}}) {
    gpu::ShaderBinary out(board.arena()), expected(board.arena());
    CHECK(compile(*backend, stage, text, out) == gpu::ShaderError::None);
    CHECK(compile(reference, stage, text, expected) == gpu::ShaderError::None);
    CHECK(out.code.size() > 0 && same_code(out, expected));
    CHECK(out.metadata.stage == stage && out.metadata.code_bytes == out.code.size());
    CHECK(out.metadata.target[eu::shader_target::kGeneration] == static_cast<uint32_t>(eu::Generation::Gen9));
    CHECK(out.metadata.target[eu::shader_target::kDispatchSimd] == 8);
  }
  // 11.6: the LP parts have no 32x32 multiply in one instruction, so their kernel differs from the big core's.
  {
    gpu::ShaderBinary out(board.arena()), big(board.arena());
    const eu::IntelEuShaderBackend big_core(board.arena(), eu::default_device_traits(eu::Generation::Gen9));
    CHECK(compile(*backend, gpu::ShaderBackendStage::Vertex, kMultiply, out) == gpu::ShaderError::None);
    CHECK(compile(big_core, gpu::ShaderBackendStage::Vertex, kMultiply, big) == gpu::ShaderError::None);
    CHECK(same_code(out, big) == !lp);
    if (lp) CHECK(out.code.size() > big.code.size());
  }
  // The refusals pass through.
  {
    gpu::ShaderBinary out(board.arena());
    CHECK(compile(*backend, gpu::ShaderBackendStage::Vertex, "", out) == gpu::ShaderError::BadArgument);
    CHECK(compile(*backend, gpu::ShaderBackendStage::Fragment, "FRAG\nDCL OUT[0], COLOR\nBOGUS OUT[0]\nEND\n", out) == gpu::ShaderError::Parse);
    CHECK(out.line == 3);
    CHECK(compile(*backend, gpu::ShaderBackendStage::Compute, "VERT\nEND\n", out) == gpu::ShaderError::BadArgument);
    CHECK(compile(*backend, gpu::ShaderBackendStage::Vertex, kFragment, out) != gpu::ShaderError::None);
  }
  // Nothing after stop(); a second start offers it again.
  instance->stop();
  CHECK(instance->shader_backend() == nullptr);
  CHECK(instance->start());
  CHECK(instance->shader_backend() != nullptr);
  instance->stop();
  CHECK(instance->shader_backend() == nullptr);
  CHECK(board.arena().live_device_allocations() == 0);
}

void test_through_host() {
  FakeIntelSklBoard board(0x1912, 0x7);   // SKL GT2
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  driver::IDriverInstance* base = instance;
  CHECK(base->shader_backend() != nullptr && base->graphics_device() != nullptr);   // (J11: the 3D device runs on the same back end)
  host.stop_all();
}

}  // namespace

int main() {
  test_steppings();
  test_traits();
  test_instance(0x1912, 0x7, false);   // SKL GT2
  test_instance(0x5912, 0x2, false);   // KBL GT2
  test_instance(0x5A84, 0xA, true);    // APL (Broxton)
  test_through_host();
  if (g_failed) {
    printf("IntelSklShaderTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelSklShaderTest: all passed\n");
  return 0;
}
