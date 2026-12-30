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

// A model of the Navi 4x video block for the host tests of AmdNavi4xVideo: VCN 5.0.0 and JPEG 5.0.0 registers on the FakeNavi4xGpu
// register model (instance 0 at the discovery bases of FakeAmdNavi4xBoard, 0x7800 / 0x7E00; instance 1 at 0x8800 / 0x8E00), the doorbell
// BAR with the ring front ends of FakeAmdVideoRingDevice behind the unified and JPEG doorbells, and a video host that records the SMU
// messages and hands out VCPU buffers from the DMA arena.
//
//  - The DLDO islands: each island's status bit follows the last value written to its config field (2 = off sets the bit); the JPEG ONO1
//    island is island 1 (bits 5:4, status bit 2), as VideoCodecs.md 7.9 places it.
//  - The VCPU runs (UVD_STATUS reads bit 1) once BLK_RST has been released with its clock on and register access allowed.
//  - DPG mode: a write to UVD_DPG_LMA_CTL with READ_WRITE set performs the write it names (UVD_DPG_LMA_DATA to the register whose
//    internal offset is in READ_WRITE_ADDR, bits 31:14); `replay()` does the same for the records of an SRAM image the PSP loaded.
//    The internal offsets are those of the VCN 5.0 windows (VideoCodecs.md 6), inverted over the instance's segment 1. Clearing UVD_POWER_STATUS.UVD_PG_MODE after a DPG start
//    (the DPG stop) halts the VCPU as the SMU's power-down right after it does on the hardware.
//  - A doorbell write moves the ring's write pointer (the unified ring's UVD_RB_WPTR takes the value, as the doorbell routing does on
//    the hardware): the front end walks the ring, writes the fences and moves the read pointer. The JPEG IB's JPEG_PITCH write is made
//    when the front end meets the IB (`jpeg_ib_writes`).
//  - FakeNavi4xVideoPsp: the PSP's SRAM-image loads of the DPG starts (records what it was given, a copy of the image, refusals).
#pragma once
#include <stdint.h>
#include <functional>
#include <map>
#include <memory>
#include <utility>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdNavi4xGpu.hpp"
#include "FakeAmdVideoRingDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xVideo.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoDpg.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoPackets.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoRegisters.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoTestIbs.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

inline constexpr uint32_t kFakeVcnBase0[2] = {0x7800, 0x7E00};
inline constexpr uint32_t kFakeVcnBase1[2] = {0x8800, 0x8E00};

// The register dwords of VCN 5.0.0 and JPEG 5.0.0 the model gives behaviour to (segment 1).
struct FakeVcn50Regs {
  static constexpr uint32_t kDldoConfig = 0x0, kDldoStatus = 0x1, kPower = 0x2, kJpegPower = 0x3, kStatus = 0x183, kVcpuCntl = 0x1D6,
                            kMastint = 0x121, kLmiCtrl2 = 0x32E, kLmiStatus = 0x331, kSoftReset = 0x187, kRbArb = 0x146, kRbRptr = 0xAC,
                            kJpegPitch = 0x603, kJrbcRptr = 0x64A, kJpegCgcGate = 0x720, kJpegCgcCtrl = 0x721, kJmiCntl = 0x6CE;
  static constexpr uint32_t kRbWptr = 0xAD, kLmaCtl = 0x11, kLmaData = 0x12;
  static constexpr uint32_t kBlkRst = 1u << 28, kClkEn = 1u << 9, kVcpuDis = 1u << 3;
  static constexpr uint32_t kPgMode = 1u << 2, kPgEn = 1u << 8, kJpegPgMode = 1u << 4;
};

// The PSP side of the DPG starts.
class FakeNavi4xVideoPsp final : public hardware::amd_video::AmdVideoPsp {
 public:
  struct Load {
    bool jpeg;
    uint32_t instance;
    uint64_t address;
    uint32_t bytes;
    std::vector<uint32_t> image;   // the records as the PSP read them
  };
  std::vector<Load> loads;
  int refuse_at = -1;                                // the load index (0-based) refused; -1: none
  std::function<const uint32_t*(uint64_t)> map;      // the CPU view of an MC address (the test's host buffers)
  std::function<void(const Load&)> on_load;          // an accepted load: the engine replays the image (FakeNavi4xVcnInstance::replay)
  uint32_t security_requests = 0;

  bool load_dpg_sram(uint32_t instance, uint64_t address, uint32_t bytes) override { return load(false, instance, address, bytes); }
  bool load_jpeg_dpg_sram(uint32_t instance, uint64_t address, uint32_t bytes) override { return load(true, instance, address, bytes); }
  bool set_mmhub_eco_security_level() override {
    ++security_requests;
    return false;
  }

 private:
  bool load(bool jpeg, uint32_t instance, uint64_t address, uint32_t bytes) {
    Load l{jpeg, instance, address, bytes, {}};
    if (map) {
      const uint32_t* words = map(address);
      if (words != nullptr) l.image.assign(words, words + bytes / 4);
    }
    const int index = static_cast<int>(loads.size());
    loads.push_back(std::move(l));
    if (index == refuse_at) return false;
    if (on_load) on_load(loads.back());
    return true;
  }
};

class FakeNavi4xVcnInstance {
 public:
  FakeNavi4xVcnInstance(RegisterModel& mmio, uint32_t segment1) : mmio_(mmio), base_(segment1) {
    using R = FakeVcn50Regs;
    mmio_.define(at(R::kDldoConfig)).on_write([this](uint64_t v) {
      uint64_t s = mmio_.peek(at(R::kDldoStatus));
      for (uint32_t island = 0; island < 6; ++island) {
        const uint64_t field = (v >> (2 + 2 * island)) & 3;
        if (field == 2) s |= uint64_t{1} << (1 + island);
        if (field == 1) s &= ~(uint64_t{1} << (1 + island));
      }
      mmio_.poke(at(R::kDldoStatus), s);
    });
    mmio_.define(at(R::kVcpuCntl)).on_write([this](uint64_t v) { vcpu_reset_ = (v & R::kBlkRst) != 0; });
    mmio_.define(at(R::kLmaCtl)).on_write([this](uint64_t v) {
      if ((v & 1) == 0) return;
      ++lma_writes;
      apply_internal(static_cast<uint32_t>(v >> 14) & 0x3FFFF, static_cast<uint32_t>(mmio_.peek(at(R::kLmaData))));
    });
    mmio_.define(at(R::kPower)).on_write([this](uint64_t v) {
      if ((v & R::kPgMode) != 0) {
        dpg_ = true;
      } else if (dpg_) {
        dpg_ = false;
        halt();
      }
    });
    mmio_.define(at(R::kStatus)).on_read([this](uint64_t v) {
      const bool running = !never_boots && !vcpu_reset_ && (mmio_.peek(at(R::kVcpuCntl)) & R::kClkEn) != 0 &&
                           (mmio_.peek(at(R::kRbArb)) & R::kVcpuDis) == 0;
      return running ? (v | 2) : (v & ~uint64_t{2});
    });
    // The internal offsets of the VCN 5.0 windows (amd_video::dpg_address_map / dpg_internal_offset: the address arithmetic, not a
    // sequence) of the first 0x1000 dwords of segment 1.
    hardware::amd_video::DpgAddressMap map;
    if (hardware::amd_video::dpg_address_map(hardware::amd_video::VcnModel::Vcn50, &map)) {
      for (uint32_t d = 0; d < 0x1000; ++d) internal_to_dword_.emplace(hardware::amd_video::dpg_internal_offset(map, at(d)), d);
    }
    // As a previous stop left the block: VCPU in reset and blocked, islands and JPEG off, the memory interface clean.
    mmio_.poke(at(R::kVcpuCntl), R::kBlkRst);
    mmio_.poke(at(R::kRbArb), R::kVcpuDis);
    mmio_.poke(at(R::kSoftReset), 0x2004);
    mmio_.poke(at(R::kLmiCtrl2), 0x100);
    mmio_.poke(at(R::kMastint), 0x7);
    mmio_.poke(at(R::kPower), 0x1);
    mmio_.poke(at(R::kLmiStatus), 0x24F);
    mmio_.poke(at(R::kDldoStatus), 4);
    mmio_.poke(at(R::kJpegPower), 0x11);
    mmio_.poke(at(R::kJpegCgcCtrl), 0x07FF0083);
    mmio_.poke(at(R::kJpegCgcGate), 0x701);
    mmio_.poke(at(R::kJmiCntl), 1);
  }

  bool never_boots = false;
  uint32_t lma_writes = 0;                             // DPG writes through the LMA window
  std::vector<std::pair<uint32_t, uint32_t>> dpg_writes;   // (segment-1 dword, value) of every DPG write that landed
  uint32_t unknown_internal = 0;                       // DPG writes to an internal offset outside this instance's segment 1
  std::vector<uint32_t> unknown_offsets;

  uint64_t at(uint32_t dword) const { return (uint64_t{base_} + dword) * 4; }
  bool vcpu_running() { return (mmio_.peek(at(FakeVcn50Regs::kVcpuCntl)) & FakeVcn50Regs::kBlkRst) == 0; }
  bool in_dpg() const { return dpg_; }
  // The PSP replays an SRAM image: (internal offset, value) records.
  void replay(const std::vector<uint32_t>& image) {
    for (size_t i = 0; i + 1 < image.size(); i += 2) apply_internal(image[i], image[i + 1]);
  }
  // The last DPG write to `dword` of segment 1 (false: none).
  bool dpg_value(uint32_t dword, uint32_t* value) const {
    for (size_t i = dpg_writes.size(); i-- > 0;) {
      if (dpg_writes[i].first == dword) {
        *value = dpg_writes[i].second;
        return true;
      }
    }
    return false;
  }

 private:
  void halt() {
    mmio_.poke(at(FakeVcn50Regs::kVcpuCntl), mmio_.peek(at(FakeVcn50Regs::kVcpuCntl)) | FakeVcn50Regs::kBlkRst);
    vcpu_reset_ = true;
  }
  void apply_internal(uint32_t internal, uint32_t value) {
    const auto found = internal_to_dword_.find(internal);
    if (found == internal_to_dword_.end()) {
      ++unknown_internal;
      unknown_offsets.push_back(internal);
      return;
    }
    const uint64_t byte = at(found->second);
    const uint32_t dword = found->second;
    dpg_writes.push_back({dword, value});
    mmio_.poke(byte, value);
    if (dword == FakeVcn50Regs::kVcpuCntl) vcpu_reset_ = (value & FakeVcn50Regs::kBlkRst) != 0;
  }

  RegisterModel& mmio_;
  uint32_t base_;
  bool vcpu_reset_ = true, dpg_ = false;
  std::map<uint32_t, uint32_t> internal_to_dword_;   // the VCN 5.0 window fold of every dword of segment 1, inverted
};

// The video host: SMU messages and VCPU buffers.
class FakeNavi4xVideoHost final : public hardware::amd_navi4x::IAmdNavi4xVideoHost {
 public:
  explicit FakeNavi4xVideoHost(DmaArena& arena) : arena_(arena) {}

  struct Message {
    hardware::amd_navi4x::VideoPower which;
    uint32_t instance;
  };
  std::vector<Message> messages;
  hardware::amd_fw::SmuStatus answer = hardware::amd_fw::SmuStatus::Ok;
  int refuse_at = -1;          // the message index (0-based) answered with `answer`; -1: every message answered with `answer`
  bool no_memory = false;
  int fail_alloc_at = -1;      // the allocation index (0-based) refused; -1: none
  uint32_t allocations = 0;
  uint32_t live = 0;           // VCPU buffers not given back
  uint64_t last_bytes = 0;
  std::vector<ByteView> buffers;
  std::vector<uint64_t> gpu_addresses;                // the GART address of each entry of `buffers`
  FakeNavi4xVideoPsp* psp = nullptr;                  // video_psp(): nullptr as on the direct and backdoor load paths

  hardware::amd_fw::SmuStatus video_power(hardware::amd_navi4x::VideoPower which, uint32_t instance) override {
    const int index = static_cast<int>(messages.size());
    messages.push_back({which, instance});
    if (refuse_at >= 0) return index == refuse_at ? answer : hardware::amd_fw::SmuStatus::Ok;
    return answer;
  }
  bool allocate_vcpu(uint64_t bytes, hardware::amd_fw::GpuBuffer* out) override {
    if (no_memory) return false;
    if (static_cast<int>(allocations++) == fail_alloc_at) return false;
    void* memory = arena_.allocate_device(bytes, 4096);
    if (memory == nullptr) return false;
    out->cpu = ByteView(static_cast<uint8_t*>(memory), bytes);
    out->cpu.fill(0xA5);   // garbage: the unit clears it
    // A fake GART address (the VCPU's view); the bus address is the arena's.
    out->gpu_address = 0x100000000ull + hardware::driver::dma_bus_address(memory);
    out->cookie = reinterpret_cast<uint64_t>(memory);
    last_bytes = bytes;
    buffers.push_back(out->cpu);
    gpu_addresses.push_back(out->gpu_address);
    ++live;
    return true;
  }
  void release_vcpu(hardware::amd_fw::GpuBuffer& buffer) override {
    arena_.deallocate(reinterpret_cast<void*>(buffer.cookie));
    buffer = hardware::amd_fw::GpuBuffer();
    --live;
  }
  hardware::amd_video::AmdVideoPsp* video_psp() override { return psp; }
  // The CPU view of the host buffer at MC address `address` (FakeNavi4xVideoPsp::map), nullptr when none starts there.
  const uint32_t* cpu_of(uint64_t address) const {
    for (size_t i = 0; i < gpu_addresses.size(); ++i) {
      if (gpu_addresses[i] == address) return reinterpret_cast<const uint32_t*>(buffers[i].data());
    }
    return nullptr;
  }
  uint32_t count(hardware::amd_navi4x::VideoPower which) const {
    uint32_t n = 0;
    for (const Message& m : messages) n += m.which == which;
    return n;
  }

 private:
  DmaArena& arena_;
};

// The doorbell BAR with the ring front ends.
class FakeNavi4xVideoDoorbells {
 public:
  explicit FakeNavi4xVideoDoorbells(RegisterModel& mmio) : bar(own_), mmio_(mmio) {}
  // On another doorbell BAR model (the whole-card rig's).
  FakeNavi4xVideoDoorbells(RegisterModel& mmio, RegisterModel& doorbells) : bar(doorbells), mmio_(mmio) {}

 private:
  RegisterModel own_{"doorbells", 0x2000};

 public:
  RegisterModel& bar;
  bool stall_unified = false, stall_jpeg = false;
  bool jpeg_ib_writes = true;
  uint32_t unified_kicks[2] = {}, jpeg_kicks = 0;
  uint32_t stall_unified_after = 0;   // kicks after which the unified front end stalls (0: never)

  // The doorbells of the unified rings and the JPEG ring, read back from `video` (constructed over `bar`).
  void install(hardware::amd_navi4x::AmdNavi4xVideo& video) {
    install([&video] { return &video; });
  }
  // `video` answers the video engines object of the moment (nullptr: none).
  void install(std::function<hardware::amd_navi4x::AmdNavi4xVideo*()> video) {
    using hardware::amd_navi4x::AmdNavi4xVideo;
    video_ = std::move(video);
    for (uint32_t instance = 0; instance < 2; ++instance) {
      bar.define(uint64_t{AmdNavi4xVideo::unified_doorbell(instance)} * 4).on_write([this, instance](uint64_t v) {
        ++unified_kicks[instance];
        hardware::amd_navi4x::AmdNavi4xVideo* video = video_();
        hardware::amd_video::AmdVideoRing* ring = video ? video->unified_ring(instance) : nullptr;
        mmio_.poke((uint64_t{instance == 0 ? kFakeVcnBase0[1] : kFakeVcnBase1[1]} + FakeVcn50Regs::kRbWptr) * 4, v & 0xFFFFFFFFu);
        if (ring == nullptr) return;
        FakeAmdVideoRingDevice& device = front(unified_[instance], ring, rptr(instance, FakeVcn50Regs::kRbRptr));
        device.stalled = stall_unified || (stall_unified_after != 0 && unified_kicks[instance] > stall_unified_after);
        device.kick(static_cast<uint32_t>(v));
      });
    }
    bar.define(uint64_t{AmdNavi4xVideo::jpeg_doorbell()} * 4).on_write([this](uint64_t v) {
      ++jpeg_kicks;
      hardware::amd_navi4x::AmdNavi4xVideo* video = video_();
      hardware::amd_video::AmdVideoRing* ring = video ? video->jpeg_ring() : nullptr;
      if (ring == nullptr) return;
      const bool fresh = !jpeg_ || jpeg_ring_ != ring;
      FakeAmdVideoRingDevice& device = front(jpeg_, ring, rptr(0, FakeVcn50Regs::kJrbcRptr));
      jpeg_ring_ = ring;
      if (fresh) {
        hardware::amd_video::JpegRingRegs r;
        (void)hardware::amd_video::jpeg_ring_regs(hardware::amd_video::JpegModel::Jpeg50, &r);
        device.jpeg_.gpcom_data0 = r.gpcom_data0;
        device.jpeg_.mem_wr_low = r.mem_wr_low;
        device.jpeg_.mem_wr_high = r.mem_wr_high;
        device.jpeg_.gpcom_cmd = r.gpcom_cmd;
        device.jpeg_.ib_size = r.ib_size;
        device.test_packet_reg = r.jpeg_pitch;
        device.test_mmio_offset = (uint64_t{kFakeVcnBase0[1]} + FakeVcn50Regs::kJpegPitch) * 4;
      }
      device.stalled = stall_jpeg;
      const uint32_t ibs = device.ibs;
      device.kick(static_cast<uint32_t>(v));
      if (device.ibs != ibs && jpeg_ib_writes) mmio_.poke(device.test_mmio_offset, hardware::amd_video::kJpegIbTestValue);
    });
  }

  FakeAmdVideoRingDevice* unified(uint32_t instance) { return unified_[instance].get(); }
  FakeAmdVideoRingDevice* jpeg() { return jpeg_.get(); }

 private:
  static hardware::amd_video::reg::Reg rptr(uint32_t instance, uint32_t dword) {
    // FakeAmdVideoRingDevice takes an absolute dword.
    const uint32_t base = instance == 0 ? kFakeVcnBase0[1] : kFakeVcnBase1[1];
    return hardware::amd_video::reg::Reg{base + dword, 0, false};
  }
  FakeAmdVideoRingDevice& front(std::unique_ptr<FakeAmdVideoRingDevice>& slot, hardware::amd_video::AmdVideoRing* ring,
                                hardware::amd_video::reg::Reg r) {
    if (!slot || rings_[slot.get()] != ring) {
      if (slot) rings_.erase(slot.get());
      slot = std::make_unique<FakeAmdVideoRingDevice>(mmio_, r, *ring);
      rings_[slot.get()] = ring;
    }
    return *slot;
  }

  RegisterModel& mmio_;
  std::function<hardware::amd_navi4x::AmdNavi4xVideo*()> video_;
  std::unique_ptr<FakeAmdVideoRingDevice> unified_[2], jpeg_;
  hardware::amd_video::AmdVideoRing* jpeg_ring_ = nullptr;
  std::map<FakeAmdVideoRingDevice*, hardware::amd_video::AmdVideoRing*> rings_;
};

}  // namespace drivertest
