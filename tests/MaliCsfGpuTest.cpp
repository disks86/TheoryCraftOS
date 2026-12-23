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

// GPU_CONTROL of the Mali CSF GPUs (MaliValhallCsf/MaliCsfGpuControl) against tests/FakeMaliCsfGpu.hpp: soft reset (7.2), L2 power on and off
// (7.3, 7.6) as exact write orders, the ASN hash, host cache flushes and FLUSH_PA_RANGE (15.5, 5.1), every timeout, a dead block, completions
// handed over by the interrupt thread, the live counters, fault decoding and a spot check of the generated register header.
#include <stdint.h>
#include <stdio.h>
#include <string>
#include "FakeDriverTime.hpp"
#include "FakeMaliCsfGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfGpuControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfRegisters.hpp"

using namespace hardware;
using namespace hardware::mali_csf;
using namespace drivertest;
using W = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

FakeMaliCsfGpu::Config config_for(uint32_t gpu_id) {
  FakeMaliCsfGpu::Config c;
  c.gpu_id = gpu_id;
  return c;
}

void test_generated_header() {
  // Spot values of the document's tables, so that a generator mistake shows.
  CHECK(reg::gpu::kGpuCmd == 0x30 && reg::gpu::kL2Pwron == 0x1A0 && reg::gpu::kCoherencyEnable == 0x304 && reg::gpu::kAsnHash == 0x2C0);
  CHECK(reg::gpu_kbase::kStackPwron == 0xE20 && reg::gpu_kbase::kIpaControl == 0x40000 && reg::mcu::kMcuStatus == 0x704);
  CHECK(reg::pwr::kPwrCmdarg == 0x830 && reg::pwr::kStackPwrtrans == 0xBD0 && reg::irq::kMmuIrqStatus == 0x200C && reg::as::kAsTranscfg == 0x30);
  CHECK(reg::kDoorbellBase == 0x80000 && reg::kDoorbellStride == 0x10000 && reg::kCsfGpuLatestFlushId == 0x10000);
  CHECK(reg::gpu_irq::kCleanCachesCompleted == (1u << 17) && reg::gpu_irq::kFlushPaRangeCompleted == (1u << 20) && reg::gpu_cmd::kFlushPaRange == 8);
  CHECK(reg::pwr_status::kDelegatedStack == (uint64_t{1} << 31) && reg::pwr_status::kInspectPending == (uint64_t{1} << 44));
  CHECK(reg::pwr_command::kInspect == 0xF0 && reg::pwr_command::kDomainStack == 15 && reg::pwr_irq::kCommandInvalid == (1u << 31));
  CHECK(reg::transcfg::kInaBitsShift == 6 && reg::transcfg::kPtwPbhaMask == (uint64_t{0xF} << 60) && reg::memattr::kMemoryTypeShift == 6);
  CHECK(reg::glb_req::kStateMask == (7u << 12) && reg::glb_req::kIdle == (1u << 26) && reg::csg_req::kProgressTimerEvent == (1u << 31));
  CHECK(reg::cs_req::kTilerOom == (1u << 26) && reg::cs_output::kHeapAddress == 0xD0 && reg::csg_input::kEndpointReq2 == 0x38);
  CHECK(reg::glb_input::kCoreEnMask == 0x18 && reg::glb_input::kDebugReq == 0xFFC && reg::glb_output::kFatalInfo == 0x20);
  CHECK(reg::ring_page::kExtract == 0x1000 && reg::ring_page::kHostExtract == 8 && reg::cs_output::kFatalTraceTask == 0xB8);
  CHECK(reg::discover::kMmuFeatures == 0x108 && reg::discover::kTextureFeatures == 0x360 && reg::kV15AsStride == 0x80);
  uint32_t entries = 0;
  for (const reg::RegisterInfo& r : reg::gpu::kRegisters) entries += r.offset == 0xB0 && r.count == 4 && r.bits == 32;
  for (const reg::RegisterInfo& r : reg::gpu::kRegisters) entries += r.offset == 0x1A0 && r.bits == 64 && r.access == reg::Access::WriteOnly;
  CHECK(entries == 2);
  CHECK(std::string(exception_name(0xC2)) == "TRANSLATION_FAULT" && std::string(exception_name(0x49)) == "CS_INSTR_INVALID");
  CHECK(std::string(exception_name(0x7A)) == "SW_FAULT_0" && std::string(exception_name(0x01)) == "unknown" && std::string(exception_name(0x41)) == "CS_UNRECOVERABLE");
}

void test_soft_reset() {
  FakeDriverTime time;
  FakeMaliCsfGpu gpu(config_for(0xA8670000), &time);
  GpuId id = decode_gpu_id(0xA8670000);
  MaliCsfGpuControl control(gpu.registers(), time, id);
  CHECK(control.soft_reset() == Status::Ok);
  CHECK(gpu.registers().wrote_exactly({{0x24, 0x100}, {0x30, 0x101}, {0x24, 0x100}}));
  CHECK(gpu.soft_resets == 1 && time.total_delay_us() >= 200 && time.total_delay_us() < 1000);
  CHECK((gpu.registers().peek(0x20) & 0x100) == 0);
  // Timeout: the GPU never says it is done.
  gpu.reset_never = true;
  const uint64_t before = time.total_delay_us();
  CHECK(control.soft_reset() == Status::Timeout);
  CHECK(time.total_delay_us() - before >= kResetTimeoutUs);
  // The interrupt thread cleared the bit first and handed it over.
  time.at(500, [&] { control.note_interrupt_bits(1u << 8); });
  CHECK(control.soft_reset() == Status::Ok);
  // A block without power: all-ones is not a completion.
  gpu.registers().set_dead(true);
  CHECK(control.soft_reset() == Status::NotResponding);
  CHECK(gpu.registers().violations().empty());
}

void test_l2_power() {
  FakeDriverTime time;
  {
    FakeMaliCsfGpu gpu(config_for(0xA8670000), &time);
    MaliCsfGpuControl control(gpu.registers(), time, decode_gpu_id(0xA8670000));
    L2Config config;
    CHECK(control.l2_power_on(config) == Status::Ok);
    CHECK(gpu.registers().wrote_exactly({{0x304, 31}, {0x1A0, 1}, {0x1A4, 0}}));
    CHECK(gpu.read64(0x160) == 1 && !control.asn_hash_skipped());
    // ASN hash before v11: skipped, the L2 still comes up.
    config.asn_hash = true;
    config.asn_hash_values[0] = 0xB;
    config.asn_hash_values[1] = 0xE;
    config.coherency = 0;
    gpu.registers().clear_log();
    CHECK(control.l2_power_on(config) == Status::Ok && control.asn_hash_skipped());
    CHECK(gpu.registers().writes_to(0x2C0).empty() && gpu.registers().writes_to(0x48).empty() && gpu.registers().writes_to(0x304).back() == 0);
    // Off: PWROFF = L2_PRESENT, READY back to 0.
    gpu.registers().clear_log();
    CHECK(control.l2_power_off() == Status::Ok);
    CHECK(gpu.registers().wrote_exactly({{0x1E0, 1}, {0x1E4, 0}}) && gpu.read64(0x160) == 0);
    // A coherency value the hardware does not take.
    config.coherency = 1;
    CHECK(control.l2_power_on(config) == Status::InvalidArgument);
    // Timeouts: the transition never ends / PWRTRANS stays busy (nothing written then).
    config.coherency = 31;
    gpu.l2_never = true;
    const uint64_t before = time.total_delay_us();
    CHECK(control.l2_power_on(config) == Status::Timeout && time.total_delay_us() - before >= kL2TimeoutUs);
    gpu.l2_never = false;
    gpu.l2_trans_stuck = true;
    gpu.registers().clear_log();
    CHECK(control.l2_power_on(config) == Status::Timeout && gpu.registers().writes_to(0x1A0).empty());
    CHECK(control.l2_power_off() == Status::Timeout && gpu.registers().writes_to(0x1E0).empty());
    CHECK(gpu.registers().violations().empty());
  }
  {
    // v13 with the MT8196 hash: ASN_HASH[0..2], then L2_CONFIG bit 24 (read-modify-write), before the power-up.
    FakeMaliCsfGpu gpu(config_for(0xD8000000), &time);
    gpu.registers().poke(0x48, 0x00120000);
    MaliCsfGpuControl control(gpu.registers(), time, decode_gpu_id(0xD8000000));
    L2Config config;
    config.coherency = 0;
    config.asn_hash = true;
    config.asn_hash_values[0] = 0xB;
    config.asn_hash_values[1] = 0xE;
    config.asn_hash_values[2] = 0x0;
    CHECK(control.l2_power_on(config) == Status::Ok && !control.asn_hash_skipped());
    CHECK(gpu.registers().wrote_exactly({{0x304, 0}, {0x2C0, 0xB}, {0x2C4, 0xE}, {0x2C8, 0}, {0x48, 0x01120000}, {0x1A0, 1}, {0x1A4, 0}}));
  }
  {
    // L2_PRESENT 0: the block is not there; v14 parts power through PWR_CONTROL.
    FakeMaliCsfGpu::Config c = config_for(0xA8670000);
    c.l2_present = 0;
    FakeMaliCsfGpu gpu(c, &time);
    MaliCsfGpuControl control(gpu.registers(), time, decode_gpu_id(0xA8670000));
    CHECK(control.l2_power_on(L2Config{}) == Status::NotResponding && control.l2_power_off() == Status::NotResponding);
    MaliCsfGpuControl v14(gpu.registers(), time, decode_gpu_id(0xE8000000));
    CHECK(v14.l2_power_on(L2Config{}) == Status::Unsupported && v14.l2_power_off() == Status::Unsupported);
  }
}

void test_flushes() {
  FakeDriverTime time;
  FakeMaliCsfGpu gpu(config_for(0xC8000000), &time);   // v12
  MaliCsfGpuControl control(gpu.registers(), time, decode_gpu_id(0xC8000000));
  CHECK(control.flush_caches(kFlushCleanInvalidate, kFlushCleanInvalidate, kFlushNone) == Status::Ok);
  CHECK(gpu.registers().wrote_exactly({{0x24, 1u << 17}, {0x30, 0x3304}, {0x24, 1u << 17}}));
  CHECK(control.flush_caches(kFlushClean, kFlushClean, kFlushInvalidate) == Status::Ok && gpu.flushes.back() == 0x21104);
  CHECK(control.flush_caches(4, 0, 0) == Status::InvalidArgument);
  gpu.flush_never = true;
  const uint64_t before = time.total_delay_us();
  CHECK(control.flush_caches(kFlushClean, kFlushClean, kFlushNone) == Status::Timeout && time.total_delay_us() - before >= kFlushTimeoutUs);
  gpu.flush_never = false;
  // FLUSH_PA_RANGE: clear bit 20, ARG0 and ARG1 LO/HI, the command, wait.
  gpu.registers().clear_log();
  CHECK(control.flush_pa_range(0x1'2345'6000, 0x1'2345'6FFF, kFlushCleanInvalidate, true, true, false) == Status::Ok);
  CHECK(gpu.registers().wrote_exactly({{0x24, 1u << 20}, {0xD0, 0x23456000}, {0xD4, 1}, {0xD8, 0x23456FFF}, {0xDC, 1}, {0x30, 0x6308}, {0x24, 1u << 20}}));
  CHECK(control.flush_pa_range(0x2000, 0x1FFF, 3, true, true, true) == Status::InvalidArgument);
  CHECK(control.flush_pa_range(0x2000, 0x2FFF, 4, true, true, true) == Status::InvalidArgument);
  gpu.pa_flush_never = true;
  CHECK(control.flush_pa_range(0x2000, 0x2FFF, 1, true, false, false) == Status::Timeout);
  MaliCsfGpuControl v11(gpu.registers(), time, decode_gpu_id(0xB8000000));
  CHECK(v11.flush_pa_range(0x2000, 0x2FFF, 1, true, false, false) == Status::Unsupported);
  CHECK(gpu.registers().violations().empty());
}

void test_interrupts_counters_faults() {
  FakeDriverTime time;
  FakeMaliCsfGpu gpu(config_for(0xA8670000), &time);
  MaliCsfGpuControl control(gpu.registers(), time, decode_gpu_id(0xA8670000));
  gpu.raise_gpu_irq(0xFFFF);
  control.enable_interrupts();
  CHECK(gpu.registers().wrote_exactly({{0x24, 0x20103}, {0x28, 0x20103}}));
  CHECK(gpu.registers().read32(0x2C) == (0xFFFFu & ~0x103u & 0x20103u));
  control.mask_interrupts();
  CHECK(gpu.registers().peek(0x28) == 0);
  // A live counter whose low half carries between the two high reads: HI, LO, HI, then LO, HI again.
  gpu.registers().define(0x94).script({1, 2, 2});
  gpu.registers().define(0x90).script({0xFFFFFFFF, 5});
  CHECK(control.read_counter(0x90) == ((uint64_t{2} << 32) | 5));
  gpu.registers().define(0x9C).script({7, 7});
  gpu.registers().define(0x98).script({0x1234});
  CHECK(control.read_counter(0x98) == ((uint64_t{7} << 32) | 0x1234));
  // GPU_FAULTSTATUS: exception C3, write access, address valid, JASID 5 valid, source 0x1234.
  gpu.registers().poke(0x3C, 0x12345EC3);
  gpu.set64(0x40, 0xDEAD'BEEF'0000ull);
  const GpuFault fault = control.read_fault();
  CHECK(fault.exception == 0xC3 && fault.access == 2 && fault.address_valid && fault.jasid_valid && fault.jasid == 5 && fault.source == 0x1234);
  CHECK(fault.address == 0xDEAD'BEEF'0000ull && std::string(exception_name(fault.exception)) == "TRANSLATION_FAULT");
  CHECK(gpu.registers().violations().empty());
}

}  // namespace

int main() {
  test_generated_header();
  test_soft_reset();
  test_l2_power();
  test_flushes();
  test_interrupts_counters_faults();
  if (g_failed) {
    printf("MaliCsfGpuTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliCsfGpuTest: all passed\n");
  return 0;
}
