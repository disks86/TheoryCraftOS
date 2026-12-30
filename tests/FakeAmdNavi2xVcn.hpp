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

// A test bench for the VCN block of the GC 10.3 bring-up (AmdNavi2xVcnBlock): the register BAR with a VCN 3.0 instance model per
// instance (the VCPU reports running once its clock is on and it is out of reset, the LMI reports clean, the PGFSM status follows its
// configuration field by field, the DPG pause is acknowledged at once with the power state the firmware would show), a ring front end
// (FakeAmdVideoRingDevice) behind every ring's write-pointer register, the JPEG IB's JPEG_PITCH write, a VRAM model behind IFwMemory,
// and an IVcnPlatform that records the SMU and PSP calls. Register numbers are the VCN 3.0 header's (reg::vcn30). The hardware half
// (`VcnHardware`) works on any register model at any bases, so the bring-up test runs it on its rig's BAR with the discovered bases.
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdVideoRingDevice.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xVcn.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoRegisters.hpp"
#include "RegisterModel.hpp"

namespace navi2xvcn {

using namespace hardware;
using namespace hardware::amd_navi2x;
namespace av = hardware::amd_video;
namespace v30 = hardware::amd_video::reg::vcn30;

inline constexpr uint64_t kVramBase = 0x0000008000000000ull;   // the FB aperture's MC address
inline constexpr uint64_t kVramBytes = 16ull << 20;
inline constexpr uint64_t kTmrBase = 0x0000008100000000ull;     // where the "PSP" placed each instance's image
inline constexpr uint32_t kBases[2][2] = {{0x7800, 0x7E00}, {0xA000, 0xA600}};
inline constexpr uint32_t kNewFirmware = 0x0311E00Au;   // dec 3, encoder interface 1.30, revision 10
inline constexpr uint32_t kOldFirmware = 0x01020300u;   // the UVD-style word: no encoder interface

// VRAM handed out by IFwMemory: 4 KiB granules from one host block, the CPU view and the MC address naming the same bytes.
class FakeVram final : public IFwMemory {
 public:
  FakeVram() : memory_(static_cast<uint8_t*>(aligned_alloc(4096, kVramBytes))) {}
  ~FakeVram() { free(memory_); }
  FakeVram(const FakeVram&) = delete;
  FakeVram& operator=(const FakeVram&) = delete;
  // Both instances start their engines from their own threads in test_threads: the count is atomic (the real flush is one register write).
  void hdp_flush() override { flushes.fetch_add(1, std::memory_order_relaxed); }
  void hdp_invalidate() override {}
  bool allocate(uint64_t bytes, uint64_t alignment, amd_fw::Placement placement, amd_fw::GpuBuffer* out) override {
    ++allocations;
    if (fail_at != 0 && allocations == fail_at) return false;
    if (placement != amd_fw::Placement::Vram || alignment > 4096 || bytes == 0) {
      ++bad_requests;
      return false;
    }
    const uint64_t rounded = (bytes + 4095) & ~uint64_t{4095};
    if (rounded > kVramBytes - next_) return false;
    for (uint64_t i = 0; i < rounded; ++i) memory_[next_ + i] = 0xA5;
    out->cpu = ByteView(memory_ + next_, bytes);
    out->gpu_address = kVramBase + next_;
    out->vram_physical = next_;
    out->cookie = next_;
    out->in_vram = true;
    live_[next_] = rounded;
    next_ += rounded;
    return true;
  }
  void release(amd_fw::GpuBuffer& buffer) override {
    if (live_.erase(buffer.cookie) != 1) ++bad_releases;
    buffer = amd_fw::GpuBuffer();
  }
  uint64_t vram_bytes() const override { return kVramBytes; }
  size_t live() const { return live_.size(); }

  uint32_t allocations = 0, fail_at = 0, bad_requests = 0, bad_releases = 0;
  std::atomic<uint32_t> flushes{0};

 private:
  uint8_t* memory_;
  uint64_t next_ = 0;
  std::map<uint64_t, uint64_t> live_;
};

class FakePlatform final : public IVcnPlatform {
 public:
  struct Power {
    int instance;   // -1: JPEG
    bool on;
  };
  // Only the messages the SMU took are recorded (`attempts` counts every one).
  bool set_vcn_power(uint32_t instance, bool on) override {
    std::lock_guard<std::mutex> guard(mutex);
    ++attempts;
    if (refuse_vcn_power) return false;
    power.push_back({static_cast<int>(instance), on});
    return true;
  }
  bool set_jpeg_power(bool on) override {
    std::lock_guard<std::mutex> guard(mutex);
    ++attempts;
    if (refuse_jpeg_power) return false;
    power.push_back({-1, on});
    return true;
  }
  bool vcn_image(uint32_t* ucode_bytes, uint32_t* ucode_version) const override {
    if (!have_image) return false;
    *ucode_bytes = 0x40000;
    *ucode_version = firmware;
    return true;
  }
  uint64_t vcn_tmr_address(uint32_t instance) const override { return placed ? kTmrBase + instance * 0x100000ull : 0; }
  bool load_vcn_sram(uint32_t instance, uint64_t address, uint32_t bytes) override {
    std::lock_guard<std::mutex> guard(mutex);
    sram_loads.push_back({instance, address, bytes});
    return !refuse_sram;
  }
  uint64_t bus_window_end() const override { return window_end; }

  std::vector<Power> powered() {
    std::lock_guard<std::mutex> guard(mutex);
    return power;
  }
  // The state the recorded messages leave: +1 for every power-up, -1 for every power-down, per instance (2: JPEG).
  int balance(int instance) {
    std::lock_guard<std::mutex> guard(mutex);
    int n = 0;
    for (const Power& p : power)
      if (p.instance == instance) n += p.on ? 1 : -1;
    return n;
  }
  struct SramLoad {
    uint32_t instance;
    uint64_t address;
    uint32_t bytes;
  };
  std::mutex mutex;
  uint32_t attempts = 0;
  std::vector<Power> power;
  std::vector<SramLoad> sram_loads;
  bool refuse_vcn_power = false, refuse_jpeg_power = false, refuse_sram = false, have_image = true, placed = true;
  uint32_t firmware = kNewFirmware;
  uint64_t window_end = 1ull << 32;   // DmaArena's device memory lies below 4 GiB
};

inline Navi2xIdentity identity(Chip chip, IpVersion vcn, uint32_t present_mask) {
  Navi2xIdentity id;
  id.chip = chip;
  id.info = chip_info(chip);
  id.vcn = vcn;
  id.vcn_present_mask = present_mask;
  id.vcn_instances = static_cast<uint32_t>(__builtin_popcount(present_mask));
  for (uint32_t i = 0; i < 2; ++i)
    for (uint32_t s = 0; s < 2; ++s) id.vcn_bases[i][s] = kBases[i][s];
  return id;
}

// The VCN 3.0 hardware of up to two instances on a register model at the given segment bases (VideoCodecs.md 7.8, 15.2 to 15.4 as the
// registers show them), with a ring front end behind every ring once `attach` has seen the block's rings. `lazy`: the ring models are
// attached at the first write-pointer write (for a bring-up, where software init and hardware init run inside one call).
struct VcnHardware {
  VcnHardware(drivertest::RegisterModel& mmio_value, const uint32_t (&bases_value)[2][2]) : mmio(mmio_value) {
    for (uint32_t i = 0; i < 2; ++i)
      for (uint32_t s = 0; s < 2; ++s) bases[i][s] = bases_value[i][s];
    for (uint32_t i = 0; i < 2; ++i) model_instance(i);
  }
  uint64_t s0(uint32_t instance, uint32_t dword) const { return (uint64_t{bases[instance][0]} + dword) * 4; }
  uint64_t s1(uint32_t instance, uint32_t dword) const { return (uint64_t{bases[instance][1]} + dword) * 4; }

  void model_instance(uint32_t i) {
    const uint64_t status = s1(i, v30::kUvdStatus.dword), vcpu = s1(i, v30::kUvdVcpuCntl.dword), arb = s1(i, v30::kUvdRbArbCtrl.dword);
    mmio.define(status).on_read([this, i, vcpu, arb](uint64_t v) {
      const uint64_t cntl = mmio.peek(vcpu);
      const bool running = !never_boots[i] && (cntl & (1u << 9)) != 0 && (cntl & (1u << 28)) == 0 && (mmio.peek(arb) & (1u << 3)) == 0;
      return running ? (v | 2) : (v & ~uint64_t{2});
    });
    mmio.poke(s1(i, v30::kUvdLmiStatus.dword), 0x24F);
    mmio.poke(s1(i, v30::kUvdSoftReset.dword), 0x2004);
    mmio.poke(vcpu, 1u << 28);
    mmio.poke(arb, 1u << 3);
    // PGFSM: a configuration field of 1 turns the tile on (status 0), 2 off (status 2); 0 leaves it.
    const uint64_t config = s1(i, v30::kUvdPgfsmConfig.dword), pgstatus = s1(i, v30::kUvdPgfsmStatus.dword);
    mmio.define(config).on_write([this, i, pgstatus](uint64_t v) {
      if (pgfsm_stuck[i]) return;
      uint64_t s = mmio.peek(pgstatus);
      for (uint32_t f = 0; f < 32; f += 2) {
        const uint64_t field = (v >> f) & 3;
        if (field == 1) s &= ~(uint64_t{3} << f);
        if (field == 2) s = (s & ~(uint64_t{3} << f)) | (uint64_t{2} << f);
      }
      mmio.poke(pgstatus, s);
    });
    // DPG pause: acknowledged at once; while paused the power state reads 2 (on), else 1 (gated by the firmware).
    const uint64_t pause = s1(i, v30::kUvdDpgPause.dword), power = s1(i, v30::kUvdPowerStatus.dword);
    mmio.define(pause).on_write([this, i, pause, power](uint64_t v) {
      const bool req = (v & 4) != 0;
      mmio.poke(pause, req ? (v | 8) : (v & ~uint64_t{8}));
      ++pause_writes[i];
      if (req) ++pauses[i];
      const uint64_t p = mmio.peek(power);
      mmio.poke(power, (p & ~uint64_t{3}) | (req ? 2u : 1u));
    });
    // The rings' write pointers run the ring models.
    mmio.define(s1(i, v30::kUvdRbcRbWptr.dword)).on_write([this, i](uint64_t v) { kick(decode[i], v); });
    mmio.define(s1(i, v30::kUvdRbWptr.dword)).on_write([this, i](uint64_t v) { kick(encode[i][0], v); });
    mmio.define(s1(i, v30::kUvdRbWptr2.dword)).on_write([this, i](uint64_t v) { kick(encode[i][1], v); });
    mmio.define(s0(i, v30::kUvdJrbcRbWptr.dword)).on_write([this, i](uint64_t v) {
      attach_lazily();
      drivertest::FakeAmdVideoRingDevice* d = jpeg[i].get();
      if (d == nullptr) return;
      const uint32_t before = d->ibs;
      d->kick(static_cast<uint32_t>(v));
      // The JPEG test IB writes 0xDEADBEEF into JPEG_PITCH (18 item 8); the model performs that write when it runs an IB.
      if (d->ibs != before && !jpeg_ib_silent) mmio.poke(s0(i, v30::kUvdJpegPitch.dword), av::kJpegIbTestValue);
    });
  }

  void kick(std::unique_ptr<drivertest::FakeAmdVideoRingDevice>& d, uint64_t v) {
    attach_lazily();
    if (d) d->kick(static_cast<uint32_t>(v));
  }
  void attach_lazily() {
    if (lazy != nullptr && !attached) attach(*lazy);
  }

  // After software init: a ring model behind every ring the block made.
  void attach(AmdNavi2xVcnBlock& block) {
    attached = true;
    for (uint32_t i = 0; i < 2; ++i) {
      AmdNavi2xVcnInstance* in = block.instance(i);
      if (in == nullptr) continue;
      const uint32_t b1 = bases[i][1], b0 = bases[i][0];
      decode[i] = std::make_unique<drivertest::FakeAmdVideoRingDevice>(mmio, av::reg::Reg{b1 + v30::kUvdRbcRbRptr.dword, 0, false},
                                                                         in->decode());
      (void)av::decode_ring_regs(av::VcnModel::Vcn30, b1, &decode[i]->decode_);
      (void)av::decode_scratch9(av::VcnModel::Vcn30, b1, &decode[i]->test_packet_reg);
      decode[i]->test_mmio_offset = s1(i, v30::kUvdScratch9.dword);
      decode[i]->stalled = decode_stalled[i];
      const av::reg::Reg rptrs[2] = {v30::kUvdRbRptr, v30::kUvdRbRptr2};
      for (uint32_t r = 0; r < in->encode_rings(); ++r)
        encode[i][r] = std::make_unique<drivertest::FakeAmdVideoRingDevice>(mmio, av::reg::Reg{b1 + rptrs[r].dword, 0, false},
                                                                            in->encode(r));
      if (in->has_jpeg()) {
        jpeg[i] = std::make_unique<drivertest::FakeAmdVideoRingDevice>(mmio, av::reg::Reg{b0 + v30::kUvdJrbcRbRptr.dword, 0, false},
                                                                       in->jpeg());
        av::JpegRingRegs r;
        (void)av::jpeg_ring_regs(av::JpegModel::Jpeg30, &r);
        jpeg[i]->jpeg_ = {r.gpcom_data0, r.mem_wr_low, r.mem_wr_high, r.gpcom_cmd, r.ib_size};
        jpeg[i]->test_packet_reg = r.jpeg_pitch;
        jpeg[i]->test_mmio_offset = s0(i, v30::kUvdJpegPitch.dword);
      }
    }
  }

  // Every engine of the block stopped (VCPU in reset, clock off).
  bool engines_stopped(AmdNavi2xVcnBlock& block) const {
    for (uint32_t i = 0; i < 2; ++i) {
      if (block.instance(i) == nullptr) continue;
      const uint64_t cntl = mmio.peek(s1(i, v30::kUvdVcpuCntl.dword));
      if ((cntl & (1u << 28)) == 0 || (cntl & (1u << 9)) != 0) return false;
    }
    return true;
  }

  drivertest::RegisterModel& mmio;
  uint32_t bases[2][2] = {};
  AmdNavi2xVcnBlock* lazy = nullptr;
  bool attached = false;
  std::unique_ptr<drivertest::FakeAmdVideoRingDevice> decode[2], encode[2][2], jpeg[2];
  bool never_boots[2] = {false, false};
  bool pgfsm_stuck[2] = {false, false};
  bool jpeg_ib_silent = false;
  bool decode_stalled[2] = {false, false};   // the decode ring model of the instance reads nothing (set before `attach`)
  uint32_t pauses[2] = {0, 0}, pause_writes[2] = {0, 0};
};

struct Bench {
  static uint64_t S0(uint32_t instance, uint32_t dword) { return (uint64_t{kBases[instance][0]} + dword) * 4; }
  static uint64_t S1(uint32_t instance, uint32_t dword) { return (uint64_t{kBases[instance][1]} + dword) * 4; }
  static uint64_t at(uint32_t instance, av::reg::Reg r) { return r.segment == 0 ? S0(instance, r.dword) : S1(instance, r.dword); }

  Bench(const Navi2xIdentity& identity_value, const VcnBlockConfig& config)
      : id(identity_value), mmio("bar", 0x40000), hw(mmio, kBases), block(id, mmio, time, vram, arena, platform, config) {}

  void attach_devices() { hw.attach(block); }

  bool start() {
    if (!block.sw_init()) return false;
    attach_devices();
    return block.hw_init();
  }

  // Every engine stopped (VCPU in reset, clock off) and every SMU power-up given back.
  bool all_down() {
    if (!hw.engines_stopped(block)) return false;
    for (uint32_t i = 0; i < 2; ++i)
      if (block.instance(i) != nullptr && platform.balance(static_cast<int>(i)) != 0) return false;
    return platform.balance(-1) == 0;
  }

  Navi2xIdentity id;
  drivertest::RegisterModel mmio;
  VcnHardware hw;
  drivertest::FakeDriverTime time;
  FakeVram vram;
  drivertest::DmaArena arena{16ull << 20};
  FakePlatform platform;
  AmdNavi2xVcnBlock block;
  // The hardware model's state under the names the VCN block test uses.
  std::unique_ptr<drivertest::FakeAmdVideoRingDevice> (&decode)[2] = hw.decode;
  std::unique_ptr<drivertest::FakeAmdVideoRingDevice> (&encode)[2][2] = hw.encode;
  std::unique_ptr<drivertest::FakeAmdVideoRingDevice> (&jpeg)[2] = hw.jpeg;
  bool (&never_boots)[2] = hw.never_boots;
  bool (&pgfsm_stuck)[2] = hw.pgfsm_stuck;
  bool& jpeg_ib_silent = hw.jpeg_ib_silent;
  uint32_t (&pauses)[2] = hw.pauses;
  uint32_t (&pause_writes)[2] = hw.pause_writes;
};

}  // namespace navi2xvcn
