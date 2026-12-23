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

// Host test of the TTRX_3485 workaround of the Mali Valhall JM driver (MaliValhallJmDummyJob.*, docs/Hardware/Arm/MaliValhallJm.md section 8):
// the blob parser on a blob built here (Arm's real blob is not public), every truncated prefix and every single-bit flip, the refusals, the payloads
// mapped at their fixed addresses in a private context, the dummy-job sequence as an exact register order (WAIT_POWERUP, SERIALIZE,
// LOGICAL_SHADER_POWER), its failures (job failed, no completion, cores not powering), the step-6 rule through MaliValhallJmGpuControl::power_on(),
// and memory running out at every allocation of load().
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <memory>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeMaliValhallJmGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmChain.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmDummyJob.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmGpuControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmModel.hpp"

using namespace hardware::mali_valhall_jm;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::FakeMaliValhallJmGpu;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t MiB = uint64_t{1} << 20;
constexpr uint64_t kChainVa = 0x01000000;   // 16 MiB: below the addresses a VM hands out
constexpr uint64_t kDataVa = 0x01001000;
constexpr uint32_t kMarker = 0x00C0FFEE;

void put16(std::vector<uint8_t>& b, size_t at, uint16_t v) { b[at] = uint8_t(v); b[at + 1] = uint8_t(v >> 8); }
void put32(std::vector<uint8_t>& b, size_t at, uint32_t v) { for (int i = 0; i < 4; ++i) b[at + i] = uint8_t(v >> (8 * i)); }
void put64(std::vector<uint8_t>& b, size_t at, uint64_t v) { for (int i = 0; i < 8; ++i) b[at + i] = uint8_t(v >> (8 * i)); }

// Header (8) at 0, info (24) at 8, descriptors (24 each) at 32 and 56, the chain payload (256 bytes) at 80, the data payload (64 bytes) at 336.
// The last byte of the file is payload data, so every shorter prefix lacks something the parser checks.
std::vector<uint8_t> make_blob(uint64_t flags, uint32_t slot = 1) {
  std::vector<uint8_t> b(400, 0);
  put16(b, 0, kBlobSignature);
  put16(b, 2, kBlobVersion);
  put32(b, 4, 8);
  put64(b, 8, kChainVa);
  put32(b, 16, slot);
  put32(b, 20, 32);
  put64(b, 24, flags);
  // Descriptor 1: the chain.
  put64(b, 32, kChainVa);
  put32(b, 40, 256);
  put32(b, 44, 0x0F);
  put32(b, 48, 80);
  put32(b, 52, 56);
  // Descriptor 2: the data page.
  put64(b, 56, kDataVa);
  put32(b, 64, 64);
  put32(b, 68, 0x03);
  put32(b, 72, 336);
  put32(b, 76, 0);
  // The chain: one write value job storing kMarker at kDataVa.
  MaliValhallJmChainBuilder chain(ByteView(b.data() + 80, 256), kChainVa);
  if (chain.add_write_value(kDataVa, desc::WriteValueType::kImmediate32, kMarker) != ChainError::None) abort();
  for (size_t i = 336; i < 400; ++i) b[i] = uint8_t(i);
  return b;
}

struct Rig {
  static MmuSettings settings() {
    MmuSettings s;
    s.as_present = 0xFF;
    return s;
  }
  DmaArena arena{64 * MiB};
  FakeMaliValhallJmGpu gpu;
  FakeDriverTime time;
  MaliValhallJmMmu mmu;
  Rig() : gpu(FakeMaliValhallJmGpu::Config(), nullptr, &arena), mmu(gpu.registers(), time, settings()) {
    mmu.set_powered(true);
    mmu.reset();
    gpu.registers().poke(reg::kGpuIrqMask, 0x10081);
    gpu.registers().poke(reg::kJobIrqMask, 0x70007);
  }
};

void test_parser() {
  const std::vector<uint8_t> blob = make_blob(kBlobWaitPowerup | kBlobSerialize);
  DummyJobBlob parsed;
  CHECK(parse_dummy_job_blob(ConstByteView(blob.data(), blob.size()), parsed) == BlobError::None);
  CHECK(parsed.chain == kChainVa && parsed.slot == 1 && parsed.flags == 3 && parsed.payload_count == 2);
  CHECK(parsed.payloads[0].gpu_address == kChainVa && parsed.payloads[0].bytes == 256 && parsed.payloads[0].map_flags == 0x0F);
  CHECK(parsed.payloads[0].data.data() == blob.data() + 80);
  CHECK(parsed.payloads[1].gpu_address == kDataVa && parsed.payloads[1].bytes == 64 && parsed.payloads[1].data.data() == blob.data() + 336);
  // Every truncated prefix is refused.
  for (size_t size = 0; size < blob.size(); ++size) {
    DummyJobBlob out;
    CHECK(parse_dummy_job_blob(ConstByteView(blob.data(), size), out) != BlobError::None);
  }
  // Every single-bit flip: never a crash; flips in the signature, the version, the flag bits above 2, the offsets of the info block and of the
  // descriptors' high bytes, and the payload addresses' low 12 bits are refused.
  std::vector<uint8_t> flipped = blob;
  uint32_t refused = 0;
  for (size_t byte = 0; byte < blob.size(); ++byte) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      flipped[byte] ^= uint8_t(1u << bit);
      DummyJobBlob out;
      const BlobError error = parse_dummy_job_blob(ConstByteView(flipped.data(), flipped.size()), out);
      flipped[byte] ^= uint8_t(1u << bit);
      refused += error != BlobError::None;
      const uint32_t bit_index = bit;
      auto in = [&](size_t first, size_t last) { return byte >= first && byte <= last; };
      // Signature and version; the high bytes of every offset and size (pointing past the 400-byte file); unknown flag bits; the low 12 bits of
      // a payload address (no longer page aligned).
      const bool must = in(0, 3) || in(6, 7) || in(22, 23) || (byte == 24 && bit_index >= 3) || in(25, 31) || (byte == 32) ||
                        (byte == 33 && bit_index < 4) || (byte == 56) || (byte == 57 && bit_index < 4) || in(42, 43) || in(50, 51) || in(54, 55) ||
                        in(66, 67) || in(74, 75) || in(78, 79);
      if (must) CHECK(error != BlobError::None);
    }
  }
  CHECK(refused > 100);
  // Specific refusals.
  std::vector<uint8_t> b = blob;
  put16(b, 2, 1);
  DummyJobBlob out;
  CHECK(parse_dummy_job_blob(ConstByteView(b.data(), b.size()), out) == BlobError::BadVersion);
  b = blob;
  put64(b, 24, 8);
  CHECK(parse_dummy_job_blob(ConstByteView(b.data(), b.size()), out) == BlobError::BadFlags);
  b = blob;
  put32(b, 76, 56);   // the second descriptor points at itself
  CHECK(parse_dummy_job_blob(ConstByteView(b.data(), b.size()), out) == BlobError::TooManyPayloads);
  b = blob;
  put64(b, 56, kDataVa + 8);
  CHECK(parse_dummy_job_blob(ConstByteView(b.data(), b.size()), out) == BlobError::BadPayload);
  b = blob;
  put32(b, 64, 0);
  CHECK(parse_dummy_job_blob(ConstByteView(b.data(), b.size()), out) == BlobError::BadPayload);
  b = blob;
  put32(b, 72, 0xFFFFFFF0u);   // offset + size wraps
  CHECK(parse_dummy_job_blob(ConstByteView(b.data(), b.size()), out) == BlobError::BadPayload);
  b = blob;
  put32(b, 20, 0);
  CHECK(parse_dummy_job_blob(ConstByteView(b.data(), b.size()), out) == BlobError::BadPayload);   // no payload
  b = blob;
  put16(b, 0, 0x4156);
  CHECK(parse_dummy_job_blob(ConstByteView(b.data(), b.size()), out) == BlobError::BadSignature);
  CHECK(strcmp(blob_error_name(BlobError::BadSlot), "workaround blob names an absent job slot") == 0);
  CHECK(kWorkaroundFirmwareName == StringView("valhall-1691526.wa"));
}

void test_run_serialized_with_wait() {
  Rig rig;
  MaliValhallJmDummyJob job(rig.arena, rig.gpu.registers(), rig.time, rig.mmu);
  const std::vector<uint8_t> blob = make_blob(kBlobWaitPowerup | kBlobSerialize);
  CHECK(job.load(ConstByteView(blob.data(), blob.size()), 0x7) == BlobError::None);
  CHECK(job.loaded() && job.slot() == 1);
  rig.gpu.registers().clear_log();
  { const DummyJobResult r = job.run(0x3); if (r != DummyJobResult::Ok) printf("run: %s\n", dummy_job_result_name(r)); CHECK(r == DummyJobResult::Ok); }
  const uint32_t base = reg::job_slot(1);
  const auto started = rig.gpu.started_chains();
  CHECK(started.size() == 2);
  const uint32_t as = started.empty() ? 0 : started[0].config & 0xF;
  CHECK(rig.gpu.registers().wrote_in_order({{reg::kGpuIrqMask, 0},
                                            {reg::kJobIrqMask, 0},
                                            {reg::kShaderPwron, 0x3},
                                            {base + reg::kJsHeadNext, static_cast<uint32_t>(kChainVa)},
                                            {base + reg::kJsHeadNext + 4, 0},
                                            {base + reg::kJsAffinityNext, 0x1},
                                            {base + reg::kJsAffinityNext + 4, 0},
                                            {base + reg::kJsConfigNext, (1u << 15) | as},
                                            {base + reg::kJsCommandNext, 1},
                                            {reg::kJobIrqClear, 1u << 1},
                                            {base + reg::kJsAffinityNext, 0x2},
                                            {base + reg::kJsCommandNext, 1},
                                            {reg::kJobIrqClear, 1u << 1},
                                            {reg::kGpuIrqMask, 0x10081},
                                            {reg::kJobIrqMask, 0x70007}}));
  CHECK(rig.gpu.registers().read_count(reg::kShaderReady) >= 1);   // WAIT_POWERUP polled
  CHECK(rig.gpu.registers().writes_to(reg::kShaderPwroff).empty());  // no LOGICAL_SHADER_POWER
  // The chain ran through the blob's own context and wrote its payload page (the driver's copy at kDataVa).
  uint32_t value = 0;
  CHECK(rig.gpu.gpu_read32(as, kDataVa, &value) && value == kMarker);
  CHECK(rig.gpu.gpu_read32(as, kDataVa + 4, &value) == true);
  // The descriptors were not written back (DISABLE_DESCRIPTOR_WR_BK): the header still reads 0.
  CHECK(rig.gpu.gpu_read32(as, kChainVa, &value) && value == 0);
  CHECK(rig.mmu.users(as) == 0);
  CHECK(rig.gpu.violations().empty());
}

void test_logical_shader_power_and_power_on_rule() {
  Rig rig;
  MaliValhallJmDummyJob job(rig.arena, rig.gpu.registers(), rig.time, rig.mmu);
  const std::vector<uint8_t> blob = make_blob(kBlobLogicalShaderPower);
  CHECK(job.load(ConstByteView(blob.data(), blob.size()), 0x7) == BlobError::None);
  // Through the GPU control's power-on.
  MaliValhallJmGpuControl control(rig.gpu.registers(), rig.time);
  RawFeatures raw;
  control.read_features(raw);
  const Optional<Identity> identity = identify(raw.gpu_id, technology_from(raw.thread_features));
  CHECK(identity.has_value());
  if (!identity.has_value()) return;
  control.set_identity(*identity, raw);
  control.set_shader_power(&job);
  job.set_shader_present(control.shader_present());
  CHECK(control.soft_reset() == ResetResult::Soft);
  rig.gpu.registers().clear_log();
  CHECK(control.power_on() == PowerResult::Ok);
  CHECK(job.runs() == 1);
  // The run covered every present core (0x1F, without SERIALIZE: one run), powered them off, cleared the GPU bits; then the plain write.
  CHECK(rig.gpu.registers().wrote_in_order({{reg::kShaderPwron, 0x1F},
                                            {reg::job_slot(1) + reg::kJsAffinityNext, 0x1F},
                                            {reg::kShaderPwroff, 0x1F},
                                            {reg::kGpuIrqClear, 0xFFFFFFFFu},
                                            {reg::kShaderPwron, 0x1F}}));
  CHECK(rig.gpu.registers().peek(reg::kShaderReady) == 0x1F);
  // A second power-on without a reset: plain.
  CHECK(control.power_off() == PowerResult::Ok);
  CHECK(control.power_on() == PowerResult::Ok);
  CHECK(job.runs() == 1);
  // After a reset the sequence runs again. (The reset unprogrammed every AS: the MMU forgets its assignments before the cores power on, as the
  // device's full reset does, so that the blob's context is programmed afresh.)
  CHECK(control.soft_reset() == ResetResult::Soft);
  rig.mmu.reset();
  CHECK(control.power_on() == PowerResult::Ok);
  CHECK(job.runs() == 2);
  CHECK(rig.gpu.violations().empty());

  // Without LOGICAL_SHADER_POWER every power-on is the sequence.
  Rig other;
  MaliValhallJmDummyJob every(other.arena, other.gpu.registers(), other.time, other.mmu);
  const std::vector<uint8_t> plain_blob = make_blob(0);
  CHECK(every.load(ConstByteView(plain_blob.data(), plain_blob.size()), 0x7) == BlobError::None);
  CHECK(every.shaders_on(0x3) && every.shaders_on(0x3));
  CHECK(every.runs() == 2);
  // Not loaded: a plain write.
  Rig third;
  MaliValhallJmDummyJob none(third.arena, third.gpu.registers(), third.time, third.mmu);
  CHECK(none.shaders_on(0x7) && none.runs() == 0);
  CHECK(third.gpu.registers().writes_to(reg::kShaderPwron).size() == 1 && third.gpu.registers().writes_to(reg::kShaderPwron)[0] == 0x7);
}

void test_failures() {
  // The job fails.
  {
    Rig rig;
    MaliValhallJmDummyJob job(rig.arena, rig.gpu.registers(), rig.time, rig.mmu);
    const std::vector<uint8_t> blob = make_blob(kBlobLogicalShaderPower);
    CHECK(job.load(ConstByteView(blob.data(), blob.size()), 0x7) == BlobError::None);
    rig.gpu.fail_at.push_back({kChainVa, 0x58});
    CHECK(job.run(0x1) == DummyJobResult::JobFailed);
    CHECK(rig.gpu.registers().writes_to(reg::kShaderPwroff).empty());   // step 5 only after success
    CHECK(rig.gpu.registers().peek(reg::kGpuIrqMask) == 0x10081 && rig.gpu.registers().peek(reg::kJobIrqMask) == 0x70007);
    CHECK(!job.shaders_on(0x1));
  }
  // The job never finishes: 100 tries of 10 us.
  {
    Rig rig;
    MaliValhallJmDummyJob job(rig.arena, rig.gpu.registers(), rig.time, rig.mmu);
    const std::vector<uint8_t> blob = make_blob(0);
    CHECK(job.load(ConstByteView(blob.data(), blob.size()), 0x7) == BlobError::None);
    rig.gpu.hang_at.push_back(kChainVa);
    const uint64_t before = rig.time.now_us();
    CHECK(job.run(0x1) == DummyJobResult::JobTimeout);
    CHECK(rig.time.now_us() - before == kDummyJobTries * kDummyPollUs);
    CHECK(rig.gpu.registers().peek(reg::kJobIrqMask) == 0x70007);
    // The hung chain left the NEXT registers when it started: a second run queues behind it and times out too; a third finds NEXT taken.
    CHECK(job.run(0x1) == DummyJobResult::JobTimeout);
    CHECK(job.run(0x1) == DummyJobResult::SlotBusy);   // the chain queued by the second run is still waiting in NEXT
  }
  // The cores do not power on (WAIT_POWERUP), or do not power off (LOGICAL_SHADER_POWER).
  {
    Rig rig;
    MaliValhallJmDummyJob job(rig.arena, rig.gpu.registers(), rig.time, rig.mmu);
    const std::vector<uint8_t> blob = make_blob(kBlobWaitPowerup | kBlobLogicalShaderPower);
    CHECK(job.load(ConstByteView(blob.data(), blob.size()), 0x7) == BlobError::None);
    rig.gpu.shader_power_stuck = true;
    const uint64_t before = rig.time.now_us();
    CHECK(job.run(0x1) == DummyJobResult::PowerTimeout);
    CHECK(rig.time.now_us() - before >= kDummyPowerTimeoutUs);
    CHECK(rig.gpu.started_chains().empty());
    rig.gpu.shader_power_stuck = false;
    rig.gpu.power_off_stuck = true;
    CHECK(job.run(0x1) == DummyJobResult::PowerOffTimeout);
    CHECK(rig.gpu.registers().peek(reg::kGpuIrqMask) == 0x10081);
  }
  // No address space for the blob's context.
  {
    DmaArena arena(64 * MiB);
    FakeMaliValhallJmGpu::Config config;
    config.as_present = 0x1;
    FakeMaliValhallJmGpu gpu(config, nullptr, &arena);
    FakeDriverTime time;
    MmuSettings settings;
    settings.as_present = 0x1;
    MaliValhallJmMmu mmu(gpu.registers(), time, settings);
    mmu.set_powered(true);
    mmu.reset();
    MaliValhallJmVm other(arena, mmu);
    CHECK(other.initialize());
    const Optional<uint32_t> held = mmu.acquire(other);   // the only AS, in use
    CHECK(held.has_value());
    MaliValhallJmDummyJob job(arena, gpu.registers(), time, mmu);
    const std::vector<uint8_t> blob = make_blob(0);
    CHECK(job.load(ConstByteView(blob.data(), blob.size()), 0x7) == BlobError::None);
    CHECK(job.run(0x1) == DummyJobResult::NoAddressSpace);
    if (held.has_value()) mmu.release(*held);
    CHECK(job.run(0x1) == DummyJobResult::Ok);
  }
  // A slot that is not present; a payload address the VM cannot hold.
  {
    Rig rig;
    MaliValhallJmDummyJob job(rig.arena, rig.gpu.registers(), rig.time, rig.mmu);
    const std::vector<uint8_t> blob = make_blob(0, 2);
    CHECK(job.load(ConstByteView(blob.data(), blob.size()), 0x3) == BlobError::BadSlot);
    std::vector<uint8_t> high = make_blob(0);
    put64(high, 56, uint64_t{1} << 48);   // beyond the 48-bit VA space
    CHECK(job.load(ConstByteView(high.data(), high.size()), 0x7) == BlobError::MapFailed);
    CHECK(!job.loaded());
    std::vector<uint8_t> overlap = make_blob(0);
    put64(overlap, 56, kChainVa);   // both payloads at one address
    MaliValhallJmDummyJob second(rig.arena, rig.gpu.registers(), rig.time, rig.mmu);
    CHECK(second.load(ConstByteView(overlap.data(), overlap.size()), 0x7) == BlobError::MapFailed);
    CHECK(strcmp(dummy_job_result_name(DummyJobResult::JobFailed), "dummy job failed") == 0);
  }
}

void test_allocation_failures() {
  const std::vector<uint8_t> blob = make_blob(0);
  Rig rig;
  const uint64_t device_before = rig.arena.live_device_allocations(), heap_before = rig.arena.live_heap_allocations();
  bool succeeded = false;
  for (uint32_t n = 0; n < 64 && !succeeded; ++n) {
    {
      MaliValhallJmDummyJob job(rig.arena, rig.gpu.registers(), rig.time, rig.mmu);
      rig.arena.fail_after(n);
      const BlobError error = job.load(ConstByteView(blob.data(), blob.size()), 0x7);
      rig.arena.clear_failures();
      CHECK(error == BlobError::None || error == BlobError::OutOfMemory);
      if (error == BlobError::None) {
        succeeded = true;
        CHECK(job.run(0x1) == DummyJobResult::Ok);
      } else {
        CHECK(!job.loaded());
      }
    }
    CHECK(rig.arena.live_device_allocations() == device_before && rig.arena.live_heap_allocations() == heap_before);
  }
  CHECK(succeeded);
}

}  // namespace

int main() {
  test_parser();
  test_run_serialized_with_wait();
  test_logical_shader_power_and_power_on_rule();
  test_failures();
  test_allocation_failures();
  if (g_failed) {
    printf("MaliValhallJmDummyJobTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("MaliValhallJmDummyJobTest: all passed\n");
  return 0;
}
