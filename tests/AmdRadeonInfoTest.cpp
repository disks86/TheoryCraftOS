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

// The INFO request (RadeonKmsCore/AmdRadeonInfo) against docs/Hardware/AMD/RadeonKmsCore.md section 17 and the Uapi companion: the
// answer of every request on families that answer it, -EINVAL on families that do not, the input requests, 64-bit and array answers,
// the Hyper-Z/CMASK grants, the READ_REG whitelist of each generation, faults on unreadable or unwritable value pointers, a truncated
// request, bit flips of the request number, threads racing for the Hyper-Z grant, and the GEM_VA checks (truncation, bit flips).
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <map>
#include <thread>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonInfo.hpp"

using namespace hardware::amd_radeon;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t kValue = 0x10000;

class Memory final : public IAmdRadeonUserMemory {
 public:
  uint8_t bytes[256] = {};
  bool readable = true, writable = true;
  bool copy_from_user(uint64_t address, ByteView out) override {
    if (!readable || address < kValue || address - kValue > sizeof(bytes) - out.size()) return false;
    if (!out.empty()) memcpy(out.data(), bytes + (address - kValue), out.size());
    return true;
  }
  bool copy_to_user(uint64_t address, ConstByteView in) override {
    if (!writable || address < kValue || address - kValue > sizeof(bytes) - in.size()) return false;
    if (!in.empty()) memcpy(bytes + (address - kValue), in.data(), in.size());
    return true;
  }
  void set(uint32_t value) {
    memset(bytes, 0xee, sizeof(bytes));
    memcpy(bytes, &value, 4);
  }
  uint32_t word(uint32_t index = 0) const {
    uint32_t value = 0;
    memcpy(&value, bytes + 4 * index, 4);
    return value;
  }
  uint64_t dword64() const {
    uint64_t value = 0;
    memcpy(&value, bytes, 8);
    return value;
  }
};

class State final : public IAmdRadeonInfoState {
 public:
  bool accel = true;
  bool sensor = true;
  bool ready[kRingCount] = {};
  std::map<uint32_t, uint32_t> crtcs{{31, 0}, {32, 1}};
  std::vector<uint32_t> register_reads;
  bool accel_working() override { return accel; }
  uint64_t gpu_clock_counter() override { return 0x123456789abcull; }
  uint64_t bytes_moved() override { return 0x100000000ull; }
  uint64_t vram_usage() override { return 0x200000000ull; }
  uint64_t gtt_usage() override { return 0x300000000ull; }
  bool temperature(int32_t* millicelsius) override {
    *millicelsius = 45500;
    return sensor;
  }
  uint32_t current_sclk_10khz() override { return 80000; }
  uint32_t current_mclk_10khz() override { return 120000; }
  uint32_t reset_counter() override { return 3; }
  bool ring_ready(RingIndex ring) override { return ready[static_cast<uint32_t>(ring)]; }
  bool crtc_from_object(uint32_t id, uint32_t* index) override {
    auto found = crtcs.find(id);
    if (found == crtcs.end()) return false;
    *index = found->second;
    return true;
  }
  uint32_t read_register(uint32_t offset) override {
    register_reads.push_back(offset);
    return 0xabc00000 | offset;
  }
};

std::vector<uint8_t> request(uint32_t number, uint64_t pointer = kValue) {
  std::vector<uint8_t> out(16);
  memcpy(out.data(), &number, 4);
  memcpy(out.data() + 8, &pointer, 8);
  return out;
}

CsError ask(AmdRadeonInfo& info, Memory& memory, uint32_t number, uint32_t input = 0, uint64_t client = 1) {
  memory.set(input);
  const std::vector<uint8_t> bytes = request(number);
  return info.query(ConstByteView(bytes.data(), bytes.size()), memory, client);
}

AmdRadeonInfoFacts facts() {
  AmdRadeonInfoFacts f;
  f.num_gb_pipes = 3;
  f.num_z_pipes = 2;
  f.tile_config = 0x1234;
  f.max_backends = 4;
  f.max_backends_per_se = 4;
  f.max_shader_engines = 2;
  f.evergreen_num_ses = 1;
  f.max_tile_pipes = 8;
  f.backend_map = 0x76543210;
  f.max_pipes = 5;
  f.max_sh_per_se = 2;
  f.active_cus = 28;
  f.backend_enable_mask = 0xff;
  for (uint32_t i = 0; i < 32; ++i) f.tile_mode_array[i] = 0x1000 + i;
  for (uint32_t i = 0; i < 16; ++i) f.macrotile_mode_array[i] = 0x2000 + i;
  f.reference_clock_10khz = 2700;
  f.max_sclk_10khz = 100000;
  f.vce_fw_version = 0x40;
  f.vce_fb_version = 0x41;
  f.fastfb_working = true;
  return f;
}

void answers() {
  State state;
  Memory memory;
  const AmdRadeonChip tahiti(Family::Tahiti, flag::kPcie, 0x6798);
  AmdRadeonInfo info(tahiti, facts(), state);
  CHECK(ask(info, memory, info::kDeviceId) == CsError::Ok && memory.word() == 0x6798 && memory.bytes[4] == 0xee);
  CHECK(ask(info, memory, info::kNumGbPipes) == CsError::Ok && memory.word() == 3);
  CHECK(ask(info, memory, info::kNumZPipes) == CsError::Ok && memory.word() == 2);
  CHECK(ask(info, memory, info::kAccelWorking) == CsError::Ok && memory.word() == 1);
  CHECK(ask(info, memory, info::kAccelWorking2) == CsError::Ok && memory.word() == 1);
  CHECK(ask(info, memory, info::kTilingConfig) == CsError::Ok && memory.word() == 0x1234);
  CHECK(ask(info, memory, info::kClockCrystalFreq) == CsError::Ok && memory.word() == 27000);
  CHECK(ask(info, memory, info::kNumBackends) == CsError::Ok && memory.word() == 8);
  CHECK(ask(info, memory, info::kNumTilePipes) == CsError::Ok && memory.word() == 8);
  CHECK(ask(info, memory, info::kFusionGartWorking) == CsError::Ok && memory.word() == 1);
  CHECK(ask(info, memory, info::kBackendMap) == CsError::Ok && memory.word() == 0x76543210);
  CHECK(ask(info, memory, info::kVaStart) == CsError::Ok && memory.word() == 8u << 20);
  CHECK(ask(info, memory, info::kIbVmMaxSize) == CsError::Ok && memory.word() == 65536);
  CHECK(ask(info, memory, info::kMaxPipes) == CsError::Ok && memory.word() == 5);
  CHECK(ask(info, memory, info::kTimestamp) == CsError::Ok && memory.dword64() == 0x123456789abcull && memory.bytes[8] == 0xee);
  CHECK(ask(info, memory, info::kMaxSe) == CsError::Ok && memory.word() == 2);
  CHECK(ask(info, memory, info::kMaxShPerSe) == CsError::Ok && memory.word() == 2);
  CHECK(ask(info, memory, info::kFastfbWorking) == CsError::Ok && memory.word() == 1);
  CHECK(ask(info, memory, info::kSiTileModeArray) == CsError::Ok && memory.word(0) == 0x1000 && memory.word(31) == 0x101f && memory.word(32) == 0xeeeeeeee);
  CHECK(ask(info, memory, info::kCikMacrotileModeArray) == CsError::Invalid);   // Bonaire and later
  CHECK(ask(info, memory, info::kSiCpDmaCompute) == CsError::Ok && memory.word() == 1);
  CHECK(ask(info, memory, info::kSiBackendEnabledMask) == CsError::Ok && memory.word() == 0xff);
  CHECK(ask(info, memory, info::kMaxSclk) == CsError::Ok && memory.word() == 1000000);
  CHECK(ask(info, memory, info::kVceFwVersion) == CsError::Ok && memory.word() == 0x40);
  CHECK(ask(info, memory, info::kVceFbVersion) == CsError::Ok && memory.word() == 0x41);
  CHECK(ask(info, memory, info::kNumBytesMoved) == CsError::Ok && memory.dword64() == 0x100000000ull);
  CHECK(ask(info, memory, info::kVramUsage) == CsError::Ok && memory.dword64() == 0x200000000ull);
  CHECK(ask(info, memory, info::kGttUsage) == CsError::Ok && memory.dword64() == 0x300000000ull);
  CHECK(ask(info, memory, info::kActiveCuCount) == CsError::Ok && memory.word() == 28);
  CHECK(ask(info, memory, info::kCurrentGpuTemp) == CsError::Ok && memory.word() == 45500);
  state.sensor = false;
  CHECK(ask(info, memory, info::kCurrentGpuTemp) == CsError::Ok && memory.word() == 0);
  CHECK(ask(info, memory, info::kCurrentGpuSclk) == CsError::Ok && memory.word() == 800);
  CHECK(ask(info, memory, info::kCurrentGpuMclk) == CsError::Ok && memory.word() == 1200);
  CHECK(ask(info, memory, info::kVaUnmapWorking) == CsError::Ok && memory.word() == 1);
  CHECK(ask(info, memory, info::kGpuResetCounter) == CsError::Ok && memory.word() == 3);
  CHECK(ask(info, memory, 0x27) == CsError::Invalid && ask(info, memory, 0xffffffff) == CsError::Invalid);

  // Inputs.
  CHECK(ask(info, memory, info::kCrtcFromId, 32) == CsError::Ok && memory.word() == 1);
  CHECK(ask(info, memory, info::kCrtcFromId, 33) == CsError::Invalid);
  state.ready[static_cast<uint32_t>(RingIndex::Dma1)] = true;
  CHECK(ask(info, memory, info::kRingWorking, cs::kRingDma) == CsError::Ok && memory.word() == 1);
  CHECK(ask(info, memory, info::kRingWorking, cs::kRingGfx) == CsError::Ok && memory.word() == 0);
  state.ready[static_cast<uint32_t>(RingIndex::Gfx)] = true;
  CHECK(ask(info, memory, info::kRingWorking, cs::kRingCompute) == CsError::Ok && memory.word() == 1);
  CHECK(ask(info, memory, info::kRingWorking, cs::kRingUvd) == CsError::Ok && memory.word() == 0);
  state.ready[static_cast<uint32_t>(RingIndex::Vce1)] = true;
  CHECK(ask(info, memory, info::kRingWorking, cs::kRingVce) == CsError::Ok && memory.word() == 1);
  CHECK(ask(info, memory, info::kRingWorking, 5) == CsError::Invalid);
  CHECK(ask(info, memory, info::kReadReg, 0x8010) == CsError::Ok && memory.word() == 0xabc08010);
  CHECK(ask(info, memory, info::kReadReg, 0x8008) == CsError::Ok);   // SI adds 0x8008
  CHECK(ask(info, memory, info::kReadReg, 0x8038) == CsError::Invalid);   // CIK only
  CHECK(ask(info, memory, info::kReadReg, 0x0) == CsError::Invalid && ask(info, memory, info::kReadReg, 0x8011) == CsError::Invalid);
  CHECK(state.register_reads == (std::vector<uint32_t>{0x8010, 0x8008}));   // a refused offset is never read

  // Faults: the input cannot be read, or the answer cannot be written.
  memory.readable = false;
  CHECK(ask(info, memory, info::kCrtcFromId, 31) == CsError::Fault && ask(info, memory, info::kWantHyperz, 1) == CsError::Fault &&
        ask(info, memory, info::kRingWorking, 0) == CsError::Fault && ask(info, memory, info::kReadReg, 0x8010) == CsError::Fault);
  CHECK(ask(info, memory, info::kDeviceId) == CsError::Ok);   // no input needed
  memory.readable = true;
  memory.writable = false;
  CHECK(ask(info, memory, info::kDeviceId) == CsError::Fault && ask(info, memory, info::kSiTileModeArray) == CsError::Fault);
  memory.writable = true;
  {  // An answer that would run past the readable/writable end faults.
    std::vector<uint8_t> bytes = request(info::kSiTileModeArray, kValue + 200);
    CHECK(info.query(ConstByteView(bytes.data(), bytes.size()), memory, 1) == CsError::Fault);
    bytes = request(info::kTimestamp, kValue + 252);
    CHECK(info.query(ConstByteView(bytes.data(), bytes.size()), memory, 1) == CsError::Fault);
  }
  // Truncated requests, and client 0.
  const std::vector<uint8_t> whole = request(info::kDeviceId);
  for (size_t length = 0; length < whole.size(); ++length) {
    CHECK(info.query(ConstByteView(whole.data(), length), memory, 1) == CsError::Invalid);
  }
  CHECK(info.query(ConstByteView(whole.data(), whole.size()), memory, 0) == CsError::Invalid);
  // Bit flips of the request number: every result is Ok, Invalid or (for flips into the input requests) as the input allows.
  for (uint32_t bit = 0; bit < 32; ++bit) {
    const CsError error = ask(info, memory, info::kDeviceId ^ (1u << bit), 0);
    CHECK(error == CsError::Ok || error == CsError::Invalid);
  }
}

void families() {
  State state;
  Memory memory;
  const AmdRadeonInfoFacts f = facts();
  {  // R300: nothing of R600 and later; MAX_SE and ACTIVE_CU_COUNT answer 1.
    const AmdRadeonChip r300(Family::R300, flag::kAgp, 0x4144);
    AmdRadeonInfo info(r300, f, state);
    for (uint32_t number : {info::kTilingConfig, info::kNumBackends, info::kNumTilePipes, info::kBackendMap, info::kVaStart, info::kIbVmMaxSize,
                            info::kMaxPipes, info::kTimestamp, info::kMaxShPerSe, info::kSiTileModeArray, info::kCikMacrotileModeArray,
                            info::kSiBackendEnabledMask}) {
      CHECK(ask(info, memory, number) == CsError::Invalid);
    }
    CHECK(ask(info, memory, info::kMaxSe) == CsError::Ok && memory.word() == 1);
    CHECK(ask(info, memory, info::kActiveCuCount) == CsError::Ok && memory.word() == 1);
    CHECK(ask(info, memory, info::kReadReg, 0x8010) == CsError::Invalid);
    CHECK(!read_reg_allowed(r300, 0x8010));
  }
  {  // R600 class: backends from max_backends, MAX_SE 1, the short whitelist.
    const AmdRadeonChip rv770(Family::RV770, flag::kPcie, 0x9440);
    AmdRadeonInfo info(rv770, f, state);
    CHECK(ask(info, memory, info::kNumBackends) == CsError::Ok && memory.word() == 4);
    CHECK(ask(info, memory, info::kMaxSe) == CsError::Ok && memory.word() == 1);
    CHECK(ask(info, memory, info::kVaStart) == CsError::Invalid);
    CHECK(read_reg_allowed(rv770, 0xf6bc) && !read_reg_allowed(rv770, 0x8018) && !read_reg_allowed(rv770, 0x0ec4));
  }
  {  // Evergreen: the first "accel working" query answers no; MAX_SE from num_ses.
    AmdRadeonInfoFacts ef = f;
    ef.evergreen_num_ses = 2;
    const AmdRadeonChip cypress(Family::Cypress, flag::kPcie, 0x6898);
    AmdRadeonInfo info(cypress, ef, state);
    CHECK(ask(info, memory, info::kAccelWorking) == CsError::Ok && memory.word() == 0);
    CHECK(ask(info, memory, info::kAccelWorking2) == CsError::Ok && memory.word() == 1);
    CHECK(ask(info, memory, info::kMaxSe) == CsError::Ok && memory.word() == 2);
    CHECK(read_reg_allowed(cypress, 0x8018) && read_reg_allowed(cypress, 0x0ec4) && !read_reg_allowed(cypress, 0xd834));
    const AmdRadeonChip palm(Family::Palm, flag::kIgp, 0x9802);
    AmdRadeonInfo palm_info(palm, ef, state);
    CHECK(ask(palm_info, memory, info::kAccelWorking) == CsError::Ok && memory.word() == 1);
  }
  {  // Cayman: VM answers, whitelist adds 0xd834.
    const AmdRadeonChip cayman(Family::Cayman, flag::kPcie, 0x6718);
    AmdRadeonInfo info(cayman, f, state);
    CHECK(ask(info, memory, info::kVaStart) == CsError::Ok && ask(info, memory, info::kMaxShPerSe) == CsError::Invalid);
    CHECK(read_reg_allowed(cayman, 0xd834) && !read_reg_allowed(cayman, 0x8008));
  }
  {  // Hawaii: ACCEL_WORKING2 is 3 with the new firmware, 2 with the old, 0 when not working.
    AmdRadeonInfoFacts hf = f;
    hf.new_firmware = true;
    const AmdRadeonChip hawaii(Family::Hawaii, flag::kPcie, 0x67b0);
    AmdRadeonInfo info(hawaii, hf, state);
    CHECK(ask(info, memory, info::kAccelWorking2) == CsError::Ok && memory.word() == 3);
    AmdRadeonInfo old_info(hawaii, f, state);
    CHECK(ask(old_info, memory, info::kAccelWorking2) == CsError::Ok && memory.word() == 2);
    state.accel = false;
    CHECK(ask(old_info, memory, info::kAccelWorking2) == CsError::Ok && memory.word() == 0);
    state.accel = true;
    CHECK(ask(info, memory, info::kCikMacrotileModeArray) == CsError::Ok && memory.word(15) == 0x200f && memory.word(16) == 0xeeeeeeee);
    for (uint32_t offset : {0x8010u, 0x8008u, 0x8014u, 0x8018u, 0x8038u, 0x803cu, 0x0e50u, 0x0e4cu, 0xd034u, 0xd834u, 0xf6bcu}) {
      CHECK(read_reg_allowed(hawaii, offset));
    }
    CHECK(!read_reg_allowed(hawaii, 0x0ec4));
  }
}

void grants() {
  State state;
  Memory memory;
  const AmdRadeonChip tahiti(Family::Tahiti, flag::kPcie, 0x6798);
  AmdRadeonInfo info(tahiti, facts(), state);
  CHECK(ask(info, memory, info::kWantHyperz, 1, 7) == CsError::Ok && memory.word() == 1 && info.hyperz_owner() == 7);
  CHECK(ask(info, memory, info::kWantHyperz, 1, 8) == CsError::Ok && memory.word() == 0 && info.hyperz_owner() == 7);
  CHECK(ask(info, memory, info::kWantHyperz, 0, 8) == CsError::Ok && memory.word() == 0 && info.hyperz_owner() == 7);   // not 8's to give
  CHECK(ask(info, memory, info::kWantHyperz, 2, 7) == CsError::Invalid && info.hyperz_owner() == 7);
  CHECK(ask(info, memory, info::kWantCmask, 1, 8) == CsError::Ok && memory.word() == 1 && info.cmask_owner() == 8);
  CHECK(ask(info, memory, info::kWantHyperz, 0, 7) == CsError::Ok && memory.word() == 0 && info.hyperz_owner() == 0);
  CHECK(ask(info, memory, info::kWantHyperz, 1, 8) == CsError::Ok && memory.word() == 1);
  info.forget_client(8);
  CHECK(info.hyperz_owner() == 0 && info.cmask_owner() == 0);

  // Many clients race for the grant: exactly one holds it at any time.
  std::atomic<int> holders{0}, max_holders{0};
  std::vector<std::thread> clients;
  for (uint64_t client = 1; client <= 6; ++client) {
    clients.emplace_back([&, client]() {
      Memory own;
      for (int i = 0; i < 500; ++i) {
        if (ask(info, own, info::kWantHyperz, 1, client) == CsError::Ok && own.word() == 1) {
          const int now = holders.fetch_add(1) + 1;
          int seen = max_holders.load();
          while (now > seen && !max_holders.compare_exchange_weak(seen, now)) {}
          holders.fetch_sub(1);
          CHECK(ask(info, own, info::kWantHyperz, 0, client) == CsError::Ok && own.word() == 0);
        }
      }
    });
  }
  for (std::thread& client : clients) client.join();
  CHECK(max_holders.load() == 1 && info.hyperz_owner() == 0);
}

std::vector<uint8_t> va(uint32_t handle, uint32_t operation, uint32_t vm_id, uint32_t flags, uint64_t offset) {
  std::vector<uint8_t> out(24);
  memcpy(out.data(), &handle, 4);
  memcpy(out.data() + 4, &operation, 4);
  memcpy(out.data() + 8, &vm_id, 4);
  memcpy(out.data() + 12, &flags, 4);
  memcpy(out.data() + 16, &offset, 8);
  return out;
}

GemVaStatus check_va(const std::vector<uint8_t>& bytes, bool vm = true, GemVaRequest* out = nullptr) {
  GemVaRequest local;
  return gem_va_check(ConstByteView(bytes.data(), bytes.size()), vm, out ? out : &local);
}

void gem_va() {
  GemVaRequest request;
  CHECK(check_va(va(5, 1, 0, 0x2 | 0x4 | 0x10, 8u << 20), true, &request) == GemVaStatus::Ok);
  CHECK(request.handle == 5 && request.operation == 1 && request.flags == 0x16 && request.offset == 8u << 20);
  CHECK(check_va(va(5, 2, 0, 0, 0x100000000ull)) == GemVaStatus::Ok);
  CHECK(check_va(va(5, 1, 0, 0, 8u << 20), false) == GemVaStatus::NoVm && gem_va_errno(GemVaStatus::NoVm) == -25);
  CHECK(check_va(va(5, 1, 1, 0, 8u << 20)) == GemVaStatus::Invalid && gem_va_errno(GemVaStatus::Invalid) == -22);
  CHECK(check_va(va(5, 1, 0, 0, (8u << 20) - 4096)) == GemVaStatus::Invalid);
  CHECK(check_va(va(5, 1, 0, 0x1, 8u << 20)) == GemVaStatus::Invalid && check_va(va(5, 1, 0, 0x8, 8u << 20)) == GemVaStatus::Invalid);
  CHECK(check_va(va(5, 0, 0, 0, 8u << 20)) == GemVaStatus::Invalid && check_va(va(5, 3, 0, 0, 8u << 20)) == GemVaStatus::Invalid);
  CHECK(gem_va_errno(GemVaStatus::Ok) == 0);
  // Order: no VM wins over every other fault.
  CHECK(check_va(va(5, 9, 3, 0x9, 0), false) == GemVaStatus::NoVm);
  // Truncation.
  const std::vector<uint8_t> whole = va(5, 1, 0, 0, 8u << 20);
  for (size_t length = 0; length < whole.size(); ++length) {
    GemVaRequest unused;
    CHECK(gem_va_check(ConstByteView(whole.data(), length), true, &unused) == GemVaStatus::Invalid);
  }
  // Bit flips: the handle, the offset (except the flip that clears its 8 MiB bit) and the flags other than VALID and SYSTEM stay Ok.
  for (uint32_t bit = 0; bit < 24 * 8; ++bit) {
    std::vector<uint8_t> flipped = whole;
    flipped[bit / 8] ^= uint8_t(1u << (bit % 8));
    const GemVaStatus status = check_va(flipped);
    const bool harmless = bit < 32 || (bit >= 128 && bit != 128 + 23) || (bit >= 96 && bit < 128 && bit - 96 != 0 && bit - 96 != 3);
    CHECK(status == (harmless ? GemVaStatus::Ok : GemVaStatus::Invalid));
  }
  // The result written back.
  uint8_t out[24] = {};
  CHECK(gem_va_with_result(ConstByteView(whole.data(), whole.size()), 1, ByteView(out, sizeof(out))));
  uint32_t operation = 0;
  memcpy(&operation, out + 4, 4);
  CHECK(operation == 1 && out[0] == 5 && out[18] == 0x80);
  CHECK(!gem_va_with_result(ConstByteView(whole.data(), 23), 1, ByteView(out, sizeof(out))) &&
        !gem_va_with_result(ConstByteView(whole.data(), 24), 1, ByteView(out, 23)));
}

}  // namespace

int main() {
  gem_va();
  answers();
  families();
  grants();
  if (g_failed != 0) {
    printf("AmdRadeonInfoTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonInfoTest: all passed\n");
  return 0;
}
