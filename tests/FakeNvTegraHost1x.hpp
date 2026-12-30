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

// Host tests only: a model of host1x (docs/Hardware/Nvidia/Tegra.md 5, 6.4, 10, 14.1) that executes what the driver pushes, and a board around it
// (DMA arena, virtual clock, interrupt lines, resource control, platform description).
//
// The model fetches the push buffer of every running channel from DMAGET to DMAPUT and interprets the command words of 10.1: SETCLASS, INCR,
// NONINCR, MASK, IMM, RESTART, GATHER (read from the arena), SETSTRMID, SETAPPID, SETPYLD, INCR_W, NONINCR_W, GATHER_W, RESTART_W and the MLOCK
// EXTENDs. Writes to method 0 of any class increment a syncpoint (INCR_SYNCPT); the host class's waits (WAIT_SYNCPT, LOAD_SYNCPT_PAYLOAD_32 +
// WAIT_SYNCPT_32) stall the channel until the value is reached; the other methods are recorded. Syncpoint thresholds raise the interrupt line of
// 14.1 after the register write that caused them has returned (never from inside the driver's write).
//
// Assumptions of this model (written by the same agent as the driver, from the same document; where both could be wrong together):
// - The register offsets are taken from host1x_layout() of the unit; NvTegraSyncpointTest checks that function against literal values of 5.1/5.2,
//   so a wrong offset shows up there, not here.
// - Execution is immediate: a channel runs as far as it can inside the write that made it runnable (DMAPUT, DMACTRL, a syncpoint change). With
//   `auto_run` false it runs only when the test calls step().
// - Engines finish instantly. A "hung" engine class drops every increment its methods make (INCR_SYNCPT to method 0 of that class).
// - MLOCKs are enforced from HW08 on (a channel stalls on an MLOCK another channel holds) and released by RELEASE_MLOCK or a write of 0 to the
//   common region's register; teardown does not release them. On HW06/07 they are not enforced (16).
// - The gather filter refuses, inside gathers of a channel whose filter bit is set, the opcodes RESTART, GATHER, SETSTRMID, SETAPPID, GATHER_W,
//   RESTART_W and EXTEND (status file gap "gather filter opcode set"): the word is skipped and counted.
// - HW06+ with SYNCPT_PROT_EN.CH_EN set: an increment of a syncpoint whose SYNCPT_CH_APP is not the channel is a violation (and is dropped).
// - Teardown drops the interpreter state (class, pending data, gather) and keeps GET. Whether it also frees the channel's MLOCKs is the switch
//   `teardown_releases_mlocks` (the document does not say; default: yes before HW08, as the model always did).
// - HW01-05 MLOCK(n): a read takes a free MLOCK for the CPU and returns 0, else returns 1; a write of 0 frees it. MLOCK_OWNER(n) encodes the holder
//   (CH_OWNS | CHID << 8, or CPU_OWNS). EXTEND ACQUIRE_MLOCK sets the channel as the holder (not enforced before HW08).
// - HW01-05 CF_SETUP gives channel c the FIFO slice [16c, 16c + 15]; CFPEEK_READ returns the word of the FIFO RAM at CFPEEK_CTRL's ADDR (the test
//   fills it with poke_fifo) and only while ENA is set; CFPEEK_PTRS returns what the test set. CBSTAT is CBCLASS = the class, CBOFFSET = the method
//   offset of the interpreter; CBREAD is the GET pointer.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraHost1x.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraHost1xRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraOpcodes.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraSoc.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeNvTegraHost1x final : public hardware::driver::IRegisterSpace {
 public:
  using Soc = hardware::nv_tegra::NvTegraSoc;
  using Layout = hardware::nv_tegra::NvTegraHost1xLayout;
  static constexpr uint32_t kHost = 0x01;

  struct Method {
    uint32_t channel, cls, offset, value;
  };
  struct Write {
    uint32_t offset, value;
  };

  FakeNvTegraHost1x(Soc soc, DmaArena& arena, FakeInterruptLines* lines = nullptr, uint32_t first_line = 200)
      : hypervisor("hypervisor", 0x10000), common("common", 0x10000), info_(*hardware::nv_tegra::soc_info(soc)), layout_(hardware::nv_tegra::host1x_layout(info_)),
        arena_(arena), lines_(lines), first_line_(first_line) {
    for (uint32_t& owner : mlock_owner_) owner = kNobody;
    for (uint32_t c = 0; c < hardware::nv_tegra::kMaxChannels; ++c) cf_setup_[c] = (16 * c) | (16 * c + 15) << hardware::nv_tegra::kCfSetupLimitShift;
    teardown_releases_mlocks = !info_.has_common();
    for (uint32_t id = 0; id < 1024; ++id) ch_app_[id] = hardware::nv_tegra::kChAppNone;
    for (uint32_t cls = 0; cls < 0x400; ++cls) {
      const uint32_t reg = hardware::nv_tegra::common_mlock_register(info_.revision, cls);
      if (reg == hardware::nv_tegra::kNoRegister) continue;
      common.define(reg).on_write([this, cls](uint64_t value) {
        if (value != 0) return;
        std::vector<uint32_t> raise;
        {
          std::lock_guard<std::recursive_mutex> guard(mutex_);
          mlock_owner_[cls & 0xFF] = kNobody;
          ++mlock_releases_;
          if (auto_run) run_all();
          raise = collect_interrupts();
        }
        deliver(raise);
      });
    }
  }

  const hardware::nv_tegra::NvTegraSocInfo& info() const { return info_; }
  const Layout& layout() const { return layout_; }
  uint32_t line_number(uint32_t line) const { return first_line_ + line; }

  // The hypervisor and common apertures: plain registers (with their write logs).
  RegisterModel hypervisor;
  RegisterModel common;

  // --- test controls
  std::atomic<bool> auto_run{true};
  // Told of every method that reaches an engine class (not the host class), under the model's lock, before an INCR_SYNCPT of that class counts: an
  // engine model (FakeNvTegraNvdec.hpp) does its work here. Set before the channels run.
  std::function<void(uint32_t channel, uint32_t cls, uint32_t offset, uint32_t value)> engine_method;
  std::atomic<bool> teardown_releases_mlocks{true};
  void poke_fifo(uint32_t address, uint32_t value) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    fifo_ram_[address & 0x3FF] = value;
  }
  void set_peek_pointers(uint32_t value) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    peek_pointers_ = value;
  }
  void set_mlock_owner(uint32_t mlock, uint32_t owner) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    mlock_owner_[mlock & 0xFF] = owner;
  }
  uint32_t legacy_mlock_releases() const {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return legacy_mlock_releases_;
  }
  uint32_t channel_intrmask(uint32_t channel) const {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return channels_[channel].intrmask;
  }
  uint32_t channel_mlock_timeout(uint32_t channel) const {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return channels_[channel].mlock_timeout;
  }
  void step() {
    std::vector<uint32_t> raise;
    {
      std::lock_guard<std::recursive_mutex> guard(mutex_);
      run_all();
      raise = collect_interrupts();
    }
    deliver(raise);
  }
  void set_dead(bool dead) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    dead_ = dead;
  }
  void hang(uint32_t engine_class, bool hung = true) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    if (hung) hung_.insert(engine_class); else hung_.erase(engine_class);
  }
  // Memory above 4 GiB that GATHER_W may name (the arena lies below it).
  void add_far_memory(uint64_t address, std::vector<uint32_t> words) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    far_[address] = std::move(words);
  }
  // The hardware value of a syncpoint, set behind the driver's back (the firmware left it there); and read.
  void poke_syncpoint(uint32_t id, uint32_t value) {
    std::vector<uint32_t> raise;
    {
      std::lock_guard<std::recursive_mutex> guard(mutex_);
      syncpt_[id] = value;
      run_all();
      raise = collect_interrupts();
    }
    deliver(raise);
  }
  uint32_t syncpoint(uint32_t id) const {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return syncpt_[id];
  }
  uint32_t threshold(uint32_t id) const {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return thresh_[id];
  }
  bool enabled(uint32_t id) const {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return (enable_[id / 32] >> (id % 32)) & 1;
  }
  bool status(uint32_t id) const {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return (status_[id / 32] >> (id % 32)) & 1;
  }
  uint32_t ch_app(uint32_t id) const {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return ch_app_[id];
  }
  uint32_t intr_dest(uint32_t id) const {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return intr_dest_[id];
  }
  uint32_t base(uint32_t n) const {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return bases_[n];
  }
  uint32_t mlock_owner(uint32_t mlock) const {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return mlock_owner_[mlock & 0xFF];
  }
  static constexpr uint32_t kNobody = 0xFFFFFFFFu, kCpu = 0xFFFFFFFEu;
  std::vector<Method> methods() const {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return methods_;
  }
  // Methods of class `cls` at `offset` that reached an engine (not the host class), in order.
  std::vector<uint32_t> engine_values(uint32_t cls, uint32_t offset) const {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    std::vector<uint32_t> out;
    for (const Method& m : methods_) if (m.cls == cls && m.offset == offset) out.push_back(m.value);
    return out;
  }
  // The stream IDs SETSTRMID gave an engine class: (register word offset, payload).
  std::vector<std::pair<uint32_t, uint32_t>> stream_ids(uint32_t cls) const {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    std::vector<std::pair<uint32_t, uint32_t>> out;
    for (const auto& [c, offset, payload] : stream_id_log_) if (c == cls) out.emplace_back(offset, payload);
    return out;
  }
  std::vector<Write> writes() const {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return writes_;
  }
  void clear_writes() {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    writes_.clear();
  }
  bool wrote(uint32_t offset, uint32_t value) const {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    for (const Write& w : writes_) if (w.offset == offset && w.value == value) return true;
    return false;
  }
  uint32_t write_count(uint32_t offset) const {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    uint32_t n = 0;
    for (const Write& w : writes_) n += w.offset == offset;
    return n;
  }
  // The register writes to one channel's window, as offsets within it.
  std::vector<Write> channel_writes(uint32_t channel) const {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    std::vector<Write> out;
    for (const Write& w : writes_) {
      uint32_t ch = 0, rel = 0;
      if (channel_register(w.offset, &ch, &rel) && ch == channel) out.push_back(Write{rel, w.value});
    }
    return out;
  }
  uint32_t get(uint32_t channel) const {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return channels_[channel].get;
  }
  uint32_t put(uint32_t channel) const {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return channels_[channel].put;
  }
  bool stalled(uint32_t channel) const {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return channels_[channel].stalled;
  }
  bool running(uint32_t channel) const {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    const Channel& c = channels_[channel];
    return c.ctrl == 0 && !cmdproc_stopped(channel);
  }
  uint32_t teardowns(uint32_t channel) const {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return channels_[channel].teardowns;
  }
  uint32_t common_mlock_releases() const {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return mlock_releases_;
  }
  uint32_t dropped_increments() const { return dropped_.load(); }
  uint32_t filtered_words() const { return filtered_.load(); }
  uint32_t cpu_increments(uint32_t id) const {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    const auto found = cpu_increments_.find(id);
    return found == cpu_increments_.end() ? 0 : found->second;
  }
  std::vector<std::string> violations() const {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    std::vector<std::string> out = violations_;
    for (const std::string& v : hypervisor.violations()) out.push_back("hypervisor: " + v);
    for (const std::string& v : common.violations()) out.push_back("common: " + v);
    return out;
  }
  void clear_violations() {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    violations_.clear();
  }

  // --- hardware::driver::IRegisterSpace (the main aperture: HW01-05 all of host1x, HW06+ "vm")
  uint64_t read(uint64_t offset, uint8_t bytes) override {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    if (bytes != 4 || (offset & 3) || offset >= length()) {
      violation("read of " + std::to_string(bytes) + " bytes at " + hex(offset));
      return ~uint64_t{0} & 0xFFFFFFFFu;
    }
    if (dead_) return 0xFFFFFFFFu;
    return read_register(static_cast<uint32_t>(offset));
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    std::vector<uint32_t> raise;
    {
      std::lock_guard<std::recursive_mutex> guard(mutex_);
      if (bytes != 4 || (offset & 3) || offset >= length()) {
        violation("write of " + std::to_string(bytes) + " bytes at " + hex(offset));
        return;
      }
      writes_.push_back(Write{static_cast<uint32_t>(offset), static_cast<uint32_t>(value)});
      if (dead_) return;
      write_register(static_cast<uint32_t>(offset), static_cast<uint32_t>(value));
      if (auto_run) run_all();
      raise = collect_interrupts();
    }
    deliver(raise);
  }
  uint64_t length() const override { return hardware::nv_tegra::host1x_main_bytes(info_); }

 private:
  struct Channel {
    uint64_t start = 0;
    uint32_t put = 0, get = 0, end = 0, ctrl = 1;
    bool cmdproc_stop = false;
    uint32_t channelctrl = 0, smmu_streamid = 0;
    uint32_t intrmask = 0, mlock_timeout = 0;
    uint32_t teardowns = 0;
    // the interpreter
    uint32_t cls = 0;
    enum class Mode : uint8_t { None, Incr, NonIncr, Mask, GatherAddress, GatherWideLow, GatherWideHigh } mode = Mode::None;
    uint32_t offset = 0, count = 0, mask = 0, payload = 0, payload32 = 0;
    uint32_t gather_words = 0, gather_low = 0;
    bool gather_insert = false, gather_increment = false;
    uint32_t gather_offset = 0;
    // an active gather
    const uint32_t* gather = nullptr;
    uint32_t gather_left = 0;
    bool stalled = false;
    bool error = false;
  };

  static std::string hex(uint64_t v) {
    char text[24];
    snprintf(text, sizeof text, "0x%llx", static_cast<unsigned long long>(v));
    return text;
  }
  void violation(const std::string& what) { violations_.push_back(what); }

  bool wide() const { return info_.wide(); }
  bool enforces_mlocks() const { return info_.has_common(); }

  bool channel_register(uint32_t offset, uint32_t* channel, uint32_t* rel) const {
    const uint32_t ch = offset / layout_.channel_stride;
    const uint32_t r = offset % layout_.channel_stride;
    if (ch >= info_.channels || r >= 0x100) return false;
    // HW01-05: the sync block lies inside channel 0's stride (0x3000 or 0x2100 and up).
    if (!wide() && offset >= info_.sync_offset && info_.sync_offset != 0 && ch == info_.sync_offset / layout_.channel_stride) return false;
    *channel = ch;
    *rel = r;
    return true;
  }
  static bool in(uint32_t offset, uint32_t base, uint32_t count, uint32_t* index) {
    if (base == hardware::nv_tegra::kNoRegister || offset < base || (offset - base) / 4 >= count) return false;
    *index = (offset - base) / 4;
    return true;
  }
  uint32_t words() const { return (info_.syncpoints + 31) / 32; }
  bool cmdproc_stopped(uint32_t channel) const {
    if (wide()) return channels_[channel].cmdproc_stop;
    return (sync_cmdproc_ >> channel) & 1;
  }

  uint32_t read_register(uint32_t offset) {
    uint32_t ch = 0, rel = 0, i = 0;
    if (channel_register(offset, &ch, &rel)) {
      const Channel& c = channels_[ch];
      if (rel == layout_.ch_dmaget) return c.get;
      if (rel == layout_.ch_dmaput) return c.put;
      if (rel == layout_.ch_dmaend) return c.end;
      if (rel == layout_.ch_dmactrl) return c.ctrl;
      if (rel == layout_.ch_dmastart) return static_cast<uint32_t>(c.start);
      if (rel == layout_.ch_fifo_status) return c.stalled || c.get != c.put ? 0 : layout_.ch_fifo_empty;
      if (rel == layout_.ch_channelctrl) return c.channelctrl;
      if (rel == layout_.ch_cmdproc_stop) return c.cmdproc_stop;
      if (rel == layout_.ch_smmu_streamid) return c.smmu_streamid;
      if (rel == layout_.ch_cmdp_offset) return c.offset;
      if (rel == layout_.ch_cmdp_class) return c.cls;
      if (rel == layout_.ch_channelstat) return c.stalled ? 1u : 0u;
      if (rel == layout_.ch_intrmask) return c.intrmask;
      if (rel == layout_.ch_mlock_timeout) return c.mlock_timeout;
      return 0;
    }
    if (in(offset, layout_.mlock_base, info_.mlocks, &i)) {
      if (mlock_owner_[i] != kNobody) return 1;
      mlock_owner_[i] = kCpu;
      return 0;
    }
    if (in(offset, layout_.mlock_owner_base, info_.mlocks, &i)) {
      const uint32_t owner = mlock_owner_[i];
      if (owner == kNobody) return 0;
      if (owner == kCpu) return hardware::nv_tegra::kMlockOwnerCpuOwns;
      return hardware::nv_tegra::kMlockOwnerChOwns | owner << hardware::nv_tegra::kMlockOwnerChidShift;
    }
    if (in(offset, layout_.cf_setup_base, info_.channels, &i)) return cf_setup_[i];
    if (in(offset, layout_.cbread_base, info_.channels, &i)) return channels_[i].get;
    if (in(offset, layout_.cbstat_base, info_.channels, &i)) return (channels_[i].cls & 0x3FF) << 16 | (channels_[i].offset & 0xFFFF);
    if (offset == layout_.cfpeek_ctrl) return peek_ctrl_;
    if (offset == layout_.cfpeek_ptrs) return peek_pointers_;
    if (offset == layout_.cfpeek_read) {
      if (!(peek_ctrl_ & hardware::nv_tegra::kCfPeekEnable)) {
        violation("CFPEEK_READ without CFPEEK_CTRL.ENA");
        return 0;
      }
      return fifo_ram_[peek_ctrl_ & layout_.cf_field_mask];
    }
    if (in(offset, layout_.syncpt_base, info_.syncpoints, &i)) return syncpt_[i];
    if (in(offset, layout_.int_thresh_base, info_.syncpoints, &i)) return thresh_[i];
    if (in(offset, layout_.int_status_base, words(), &i)) return status_[i];
    if (in(offset, layout_.int_enable_base, words(), &i)) return enable_[i];
    if (in(offset, layout_.base_registers, info_.syncpoint_bases, &i)) return bases_[i];
    if (in(offset, layout_.ch_app_base, info_.syncpoints, &i)) return ch_app_[i];
    if (in(offset, layout_.intr_dest_base, info_.syncpoints, &i)) return intr_dest_[i];
    if (offset == layout_.sync_cmdproc_stop) return sync_cmdproc_;
    const auto found = misc_.find(offset);
    return found == misc_.end() ? 0 : found->second;
  }

  void write_register(uint32_t offset, uint32_t value) {
    uint32_t ch = 0, rel = 0, i = 0;
    if (channel_register(offset, &ch, &rel)) return write_channel(ch, rel, value);
    if (in(offset, layout_.syncpt_base, info_.syncpoints, &i)) { syncpt_[i] = value; return; }
    if (in(offset, layout_.int_thresh_base, info_.syncpoints, &i)) { thresh_[i] = value; return; }
    if (in(offset, layout_.int_status_base, words(), &i)) { status_[i] &= ~value; return; }
    if (in(offset, layout_.int_enable_base, words(), &i)) { enable_[i] |= value; return; }
    if (in(offset, layout_.int_disable_base, words(), &i)) { enable_[i] &= ~value; return; }
    if (in(offset, layout_.cpu_incr_base, words(), &i)) {
      for (uint32_t bit = 0; bit < 32; ++bit) {
        if (!((value >> bit) & 1)) continue;
        const uint32_t id = i * 32 + bit;
        if (id >= info_.syncpoints) { violation("CPU_INCR of syncpoint " + std::to_string(id) + " that does not exist"); continue; }
        ++syncpt_[id];
        ++cpu_increments_[id];
      }
      return;
    }
    if (in(offset, layout_.base_registers, info_.syncpoint_bases, &i)) { bases_[i] = value; return; }
    if (in(offset, layout_.ch_app_base, info_.syncpoints, &i)) { ch_app_[i] = value; return; }
    if (in(offset, layout_.intr_dest_base, info_.syncpoints, &i)) {
      if (value >= hardware::nv_tegra::kMaxSyncpointLines) violation("INTR_DEST beyond the 8 lines");
      intr_dest_[i] = value;
      return;
    }
    if (offset == layout_.sync_cmdproc_stop) { sync_cmdproc_ = value; return; }
    if (offset == layout_.sync_ch_teardown) {
      for (uint32_t c = 0; c < info_.channels; ++c) if ((value >> c) & 1) teardown(c);
      return;
    }
    if (in(offset, layout_.mlock_base, info_.mlocks, &i)) {
      if (value != 0) { violation("MLOCK written with " + hex(value)); return; }
      mlock_owner_[i] = kNobody;
      ++legacy_mlock_releases_;
      return;
    }
    if (in(offset, layout_.cf_setup_base, info_.channels, &i)) { cf_setup_[i] = value; return; }
    if (offset == layout_.cfpeek_ctrl) {
      const uint32_t channel = (value >> hardware::nv_tegra::kCfPeekChannelShift) & layout_.cfpeek_channel_mask;
      if ((value & hardware::nv_tegra::kCfPeekEnable) && channel >= info_.channels) violation("CFPEEK of a channel that does not exist");
      peek_ctrl_ = value;
      return;
    }
    if (offset == layout_.usec_clk || offset == layout_.ctxsw_timeout_cfg || offset == layout_.ip_busy_timeout) { misc_[offset] = value; return; }
    violation("write of " + hex(value) + " to " + hex(offset) + ", no register there");
  }

  void write_channel(uint32_t ch, uint32_t rel, uint32_t value) {
    using namespace hardware::nv_tegra;
    Channel& c = channels_[ch];
    const bool hi = layout_.ch_high_halves;
    if (rel == layout_.ch_dmastart) {
      if (c.ctrl == 0) violation("DMASTART written while channel " + std::to_string(ch) + " runs");
      c.start = (c.start & ~uint64_t{0xFFFFFFFF}) | value;
    } else if (hi && rel == layout_.ch_dmastart + 4) {
      c.start = (c.start & 0xFFFFFFFFu) | (uint64_t{value} << 32);
    } else if (rel == layout_.ch_dmaput) {
      if ((value & 3) || (c.end && value >= c.end)) violation("DMAPUT " + hex(value) + " outside the push buffer");
      c.put = value;
    } else if (hi && rel == layout_.ch_dmaput + 4) {
      if (value) violation("DMAPUT_HI not 0");
    } else if (rel == layout_.ch_dmaend) {
      c.end = value;
    } else if (hi && rel == layout_.ch_dmaend + 4) {
      if (value) violation("DMAEND_HI not 0");
    } else if (rel == layout_.ch_dmactrl) {
      if ((value & kDmaCtrlDmaGetRst) && (value & kDmaCtrlDmaInitGet)) {
        if (!(value & kDmaCtrlDmaStop)) violation("GET reset without DMASTOP");
        c.get = c.put;
      }
      c.ctrl = value & kDmaCtrlDmaStop;
    } else if (rel == layout_.ch_channelctrl) {
      c.channelctrl = value;
    } else if (rel == layout_.ch_cmdproc_stop) {
      c.cmdproc_stop = value & 1;
    } else if (rel == layout_.ch_teardown) {
      if (value & 1) teardown(ch);
    } else if (rel == layout_.ch_smmu_streamid) {
      c.smmu_streamid = value;
    } else if (rel == layout_.ch_intrmask) {
      c.intrmask = value;
    } else if (rel == layout_.ch_mlock_timeout) {
      if (c.intrmask == 0) violation("MLOCK_TIMEOUT written before INTRMASK");
      c.mlock_timeout = value;
    } else {
      violation("write to channel register " + hex(rel));
    }
  }

  void teardown(uint32_t ch) {
    Channel& c = channels_[ch];
    if (c.ctrl == 0) violation("teardown of channel " + std::to_string(ch) + " while its DMA runs");
    c.mode = Channel::Mode::None;
    c.cls = 0;
    c.count = 0;
    c.gather = nullptr;
    c.gather_left = 0;
    c.stalled = false;
    c.error = false;
    ++c.teardowns;
    if (teardown_releases_mlocks) {
      for (uint32_t& owner : mlock_owner_) if (owner == ch) owner = kNobody;
    }
  }

  // --- execution
  void run_all() {
    for (int pass = 0; pass < 64; ++pass) {
      bool progress = false;
      for (uint32_t ch = 0; ch < info_.channels; ++ch) progress |= run(ch);
      if (!progress) break;
    }
  }

  bool filter_on(uint32_t ch) {
    using namespace hardware::nv_tegra;
    if (layout_.ch_channelctrl != kNoRegister) return (channels_[ch].channelctrl & kChannelCtrlKernelFilterGbuffer) != 0;
    if (layout_.kernel_filter_gbuffer == kNoRegister) return false;
    return (hypervisor.peek(layout_.filter_word(ch)) >> (ch % 32)) & 1;
  }

  // One channel as far as it gets. True if anything moved.
  bool run(uint32_t ch) {
    Channel& c = channels_[ch];
    if (c.ctrl != 0 || cmdproc_stopped(ch) || c.error) return false;
    bool progress = false;
    for (uint32_t budget = 0; budget < 100000; ++budget) {
      uint32_t word = 0;
      const bool from_gather = c.gather != nullptr;
      if (from_gather) {
        word = *c.gather;
      } else {
        if (c.get == c.put) break;
        if (c.get >= c.end || c.end == 0) {
          violation("channel " + std::to_string(ch) + " fetched past DMAEND");
          c.error = true;
          break;
        }
        const uint32_t* p = memory(c.start + c.get, 4);
        if (!p) {
          violation("channel " + std::to_string(ch) + " push buffer not in DMA memory");
          c.error = true;
          break;
        }
        word = *p;
      }
      uint32_t next_get = c.get + 4;
      const Outcome outcome = execute(ch, word, from_gather, &next_get);
      if (outcome == Outcome::Stall) {
        c.stalled = true;
        break;
      }
      c.stalled = false;
      progress = true;
      if (from_gather) {
        ++c.gather;
        if (--c.gather_left == 0) c.gather = nullptr;
      } else {
        c.get = next_get;
      }
      if (c.error) break;
    }
    return progress;
  }

  enum class Outcome : uint8_t { Done, Stall, GatherStarted };

  const uint32_t* memory(uint64_t address, uint64_t bytes) {
    const auto found = far_.find(address);
    if (found != far_.end()) return bytes <= found->second.size() * 4 ? found->second.data() : nullptr;
    if (address >> 32) return nullptr;
    const uint8_t* p = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(address));   // (the arena's bus addresses are its pointers)
    if (!arena_.is_device_memory(p) || !arena_.is_device_memory(p + bytes - 1)) return nullptr;
    return reinterpret_cast<const uint32_t*>(p);
  }

  Outcome start_gather(uint32_t ch, uint64_t address, uint32_t count, bool from_gather) {
    Channel& c = channels_[ch];
    if (from_gather) {
      violation("GATHER inside a gather");
      c.error = true;
      return Outcome::Done;
    }
    const uint32_t* p = count ? memory(address, uint64_t{count} * 4) : nullptr;
    if (count && !p) {
      violation("gather at " + hex(address) + " of " + std::to_string(count) + " words not in DMA memory");
      c.error = true;
      return Outcome::Done;
    }
    if (c.gather_insert) {
      // Insert mode: the gather's words are data to `offset`.
      for (uint32_t n = 0; n < count; ++n) (void)method(ch, c.cls, c.gather_offset + (c.gather_increment ? n : 0), p[n]);
      return Outcome::Done;
    }
    c.gather = count ? p : nullptr;
    c.gather_left = count;
    return Outcome::GatherStarted;
  }

  Outcome execute(uint32_t ch, uint32_t word, bool from_gather, uint32_t* next_get) {
    using namespace hardware::nv_tegra;
    Channel& c = channels_[ch];
    using M = Channel::Mode;
    switch (c.mode) {
      case M::Incr:
      case M::NonIncr: {
        const uint32_t offset = c.offset;
        if (method(ch, c.cls, offset, word) == Outcome::Stall) return Outcome::Stall;
        if (c.mode == M::Incr) ++c.offset;
        if (--c.count == 0) c.mode = M::None;
        return Outcome::Done;
      }
      case M::Mask: {
        const uint32_t bit = static_cast<uint32_t>(__builtin_ctz(c.mask));
        if (method(ch, c.cls, c.offset + bit, word) == Outcome::Stall) return Outcome::Stall;
        c.mask &= c.mask - 1;
        if (c.mask == 0) c.mode = M::None;
        return Outcome::Done;
      }
      case M::GatherAddress:
        c.mode = M::None;
        return start_gather(ch, word, c.gather_words, from_gather);
      case M::GatherWideLow:
        c.gather_low = word;
        c.mode = M::GatherWideHigh;
        return Outcome::Done;
      case M::GatherWideHigh:
        c.mode = M::None;
        return start_gather(ch, (uint64_t{word} << 32) | c.gather_low, c.gather_words, from_gather);
      case M::None:
        break;
    }
    const uint32_t opcode = word >> 28;
    static constexpr bool kKernelOnly[16] = {false, false, false, false, false, true, true, true, true, false, false, false, true, true, true, false};
    if (from_gather && kKernelOnly[opcode] && filter_on(ch)) {
      ++filtered_;
      return Outcome::Done;
    }
    // (EXTEND, the MLOCK opcode, is not marked HW06+ in 10.1; the host1x firewall of the legacy path lets it through)
    if (!wide() && opcode >= opcode::kSetStreamId && opcode != opcode::kExtend && opcode != 0xF) {
      violation("opcode " + std::to_string(opcode) + " on a chip before HW06");
      c.error = true;
      return Outcome::Done;
    }
    switch (opcode) {
      case opcode::kSetClass:
        c.cls = op::setclass_class(word);
        c.offset = op::offset_of(word);
        c.mask = op::setclass_mask(word);
        c.mode = c.mask ? M::Mask : M::None;
        return Outcome::Done;
      case opcode::kIncr:
      case opcode::kNonIncr:
        c.offset = op::offset_of(word);
        c.count = op::count_of(word);
        c.mode = c.count == 0 ? M::None : (opcode == opcode::kIncr ? M::Incr : M::NonIncr);
        return Outcome::Done;
      case opcode::kMask:
        c.offset = op::offset_of(word);
        c.mask = op::count_of(word);
        c.mode = c.mask ? M::Mask : M::None;
        return Outcome::Done;
      case opcode::kImm:
        return method(ch, c.cls, op::offset_of(word), op::count_of(word));
      case opcode::kRestart:
        if (from_gather) { violation("RESTART in a gather"); c.error = true; return Outcome::Done; }
        *next_get = (word & 0x0FFFFFFF) << 4;
        return Outcome::Done;
      case opcode::kGather:
        c.gather_words = op::gather_words(word);
        c.gather_insert = op::gather_insert(word);
        c.gather_increment = op::gather_increment(word);
        c.gather_offset = op::offset_of(word);
        c.mode = M::GatherAddress;
        return Outcome::Done;
      case opcode::kSetStreamId:
        stream_id_log_.push_back({c.cls, op::wide_offset(word), c.payload});
        return Outcome::Done;
      case opcode::kSetAppId:
        return Outcome::Done;
      case opcode::kSetPayload:
        c.payload = word & 0xFFFF;
        return Outcome::Done;
      case opcode::kIncrWide:
      case opcode::kNonIncrWide:
        c.offset = op::wide_offset(word);
        c.count = c.payload;
        c.mode = c.count == 0 ? M::None : (opcode == opcode::kIncrWide ? M::Incr : M::NonIncr);
        return Outcome::Done;
      case opcode::kGatherWide:
        c.gather_words = op::gather_words(word);
        c.gather_insert = false;
        c.mode = M::GatherWideLow;
        return Outcome::Done;
      case opcode::kRestartWide:
        if (from_gather) { violation("RESTART_W in a gather"); c.error = true; return Outcome::Done; }
        *next_get = (word & 0x0FFFFFFF) * 4;
        return Outcome::Done;
      case opcode::kExtend: {
        const uint32_t mlock = op::extend_value(word);
        if (op::extend_subop(word) == 0) {
          if (enforces_mlocks() && mlock_owner_[mlock] != kNobody) return Outcome::Stall;
          mlock_owner_[mlock] = ch;
        } else if (op::extend_subop(word) == 1) {
          if (enforces_mlocks() && mlock_owner_[mlock] != ch) violation("RELEASE_MLOCK of an MLOCK the channel does not hold");
          mlock_owner_[mlock] = kNobody;
        } else {
          violation("unknown EXTEND subop");
        }
        return Outcome::Done;
      }
      default:
        violation("opcode 0xf");
        c.error = true;
        return Outcome::Done;
    }
  }

  bool increment_allowed(uint32_t ch, uint32_t id) {
    using namespace hardware::nv_tegra;
    if (id >= info_.syncpoints) {
      violation("increment of syncpoint " + std::to_string(id) + " that does not exist");
      return false;
    }
    if (layout_.syncpt_prot_en == kNoRegister || !(hypervisor.peek(layout_.syncpt_prot_en) & kSyncptProtEnChEn)) return true;
    if (((ch_app_[id] & kChAppMask) >> kChAppShift) != ch) {
      violation("channel " + std::to_string(ch) + " incremented syncpoint " + std::to_string(id) + " not assigned to it");
      return false;
    }
    return true;
  }

  Outcome method(uint32_t ch, uint32_t cls, uint32_t offset, uint32_t value) {
    using namespace hardware::nv_tegra;
    if (cls == kHost) {
      switch (offset) {
        case host_method::kIncrSyncpt: {
          const uint32_t id = value & layout_.incr_index_mask;
          if (increment_allowed(ch, id)) ++syncpt_[id];
          break;
        }
        case host_method::kWaitSyncpt: {
          const uint32_t id = value >> 24, threshold = value & 0xFFFFFF;
          if (id >= info_.syncpoints) { violation("wait on a syncpoint that does not exist"); break; }
          if (((syncpt_[id] - threshold) & 0xFFFFFF) >= 0x800000) return Outcome::Stall;
          break;
        }
        case host_method::kLoadSyncptBase:
          if ((value >> 24) >= info_.syncpoint_bases) { violation("LOAD_SYNCPT_BASE of a base that does not exist"); break; }
          bases_[value >> 24] = value & 0xFFFFFF;
          break;
        case host_method::kIncrSyncptBase:
          if ((value >> 24) >= info_.syncpoint_bases) { violation("INCR_SYNCPT_BASE of a base that does not exist"); break; }
          bases_[value >> 24] += value & 0xFFFFFF;
          break;
        case host_method::kLoadSyncptPayload32:
          if (!info_.has_wait32()) violation("LOAD_SYNCPT_PAYLOAD_32 on HW01");
          channels_[ch].payload32 = value;
          break;
        case host_method::kWaitSyncpt32:
          if (!info_.has_wait32()) violation("WAIT_SYNCPT_32 on HW01");
          if (value >= info_.syncpoints) { violation("wait on a syncpoint that does not exist"); break; }
          if (static_cast<int32_t>(syncpt_[value] - channels_[ch].payload32) < 0) return Outcome::Stall;
          break;
        default:
          break;
      }
      methods_.push_back(Method{ch, cls, offset, value});
      return Outcome::Done;
    }
    methods_.push_back(Method{ch, cls, offset, value});
    if (engine_method) engine_method(ch, cls, offset, value);   // (an engine model runs its work before the job's increment below)
    if (offset == 0) {
      const uint32_t id = value & layout_.incr_index_mask;
      if (hung_.count(cls)) {
        ++dropped_;
      } else if (increment_allowed(ch, id)) {
        ++syncpt_[id];
      }
    }
    return Outcome::Done;
  }

  // Thresholds reached with their interrupt enabled set their status bit; the lines to raise for the new bits.
  std::vector<uint32_t> collect_interrupts() {
    std::vector<uint32_t> raise;
    for (uint32_t id = 0; id < info_.syncpoints; ++id) {
      const uint32_t bit = 1u << (id % 32);
      if (!(enable_[id / 32] & bit) || (status_[id / 32] & bit)) continue;
      if (static_cast<int32_t>(syncpt_[id] - thresh_[id]) < 0) continue;
      status_[id / 32] |= bit;
      const uint32_t line = info_.has_common() ? intr_dest_[id] % 8 : 0;
      bool seen = false;
      for (const uint32_t l : raise) seen |= l == line;
      if (!seen) raise.push_back(line);
    }
    return raise;
  }
  void deliver(const std::vector<uint32_t>& raise) {
    if (!lines_) return;
    for (const uint32_t line : raise) lines_->raise(line_number(line));
  }

  const hardware::nv_tegra::NvTegraSocInfo& info_;
  Layout layout_;
  DmaArena& arena_;
  FakeInterruptLines* lines_;
  uint32_t first_line_;
  mutable std::recursive_mutex mutex_;
  bool dead_ = false;
  uint32_t syncpt_[1024] = {}, thresh_[1024] = {}, ch_app_[1024] = {}, intr_dest_[1024] = {};
  uint32_t enable_[32] = {}, status_[32] = {}, bases_[64] = {};
  uint32_t sync_cmdproc_ = 0;
  uint32_t mlock_owner_[256];
  uint32_t cf_setup_[hardware::nv_tegra::kMaxChannels] = {};
  uint32_t fifo_ram_[1024] = {};
  uint32_t peek_ctrl_ = 0, peek_pointers_ = 0, legacy_mlock_releases_ = 0;
  std::map<uint32_t, uint32_t> misc_;
  Channel channels_[hardware::nv_tegra::kMaxChannels];
  std::set<uint32_t> hung_;
  std::map<uint64_t, std::vector<uint32_t>> far_;
  std::map<uint32_t, uint32_t> cpu_increments_;
  std::vector<Method> methods_;
  struct StreamIdEntry {
    uint32_t cls, offset, payload;
  };
  std::vector<StreamIdEntry> stream_id_log_;
  std::vector<Write> writes_;
  std::vector<std::string> violations_;
  uint32_t mlock_releases_ = 0;
  std::atomic<uint32_t> dropped_{0}, filtered_{0};
};

// The board: the model, its apertures handed out by physical address, the platform description, the resources and the clock.
class FakeNvTegraBoard {
 public:
  static constexpr uint64_t kMainBase = 0x50000000, kHypervisorBase = 0x60000000, kCommonBase = 0x70000000;

  explicit FakeNvTegraBoard(hardware::nv_tegra::NvTegraSoc soc, uint32_t lines_described = 0xFF)
      : resources(log), host1x(soc, arena, &lines), spaces_(*this) {
    using hardware::driver::PlatformReferenceKind;
    const hardware::nv_tegra::NvTegraSocInfo& info = host1x.info();
    device = FakePlatformBus::make("host1x@50000000", info.host1x_compatible);
    if (!info.wide()) {
      FakePlatformBus::add_range(device, "", kMainBase, host1x.length());
    } else {
      FakePlatformBus::add_range(device, "hypervisor", kHypervisorBase, 0x10000);
      FakePlatformBus::add_range(device, "vm", kMainBase, host1x.length());
      if (info.has_common()) FakePlatformBus::add_range(device, "common", kCommonBase, 0x10000);
    }
    if (info.has_common()) {
      static const char* const kNames[8] = {"syncpt0", "syncpt1", "syncpt2", "syncpt3", "syncpt4", "syncpt5", "syncpt6", "syncpt7"};
      for (uint32_t i = 0; i < 8; ++i) if ((lines_described >> i) & 1) FakePlatformBus::add_interrupt(device, kNames[i], host1x.line_number(i));
    } else if (lines_described & 1) {
      FakePlatformBus::add_interrupt(device, "syncpt", host1x.line_number(0));
    }
    FakePlatformBus::add_interrupt(device, "host1x", 300);
    FakePlatformBus::add_reference(device, PlatformReferenceKind::Clock, "host1x", 1, {28});
    FakePlatformBus::add_reference(device, PlatformReferenceKind::Reset, "host1x", 1, {28});
    FakePlatformBus::add_reference(device, PlatformReferenceKind::Reset, "mc", 1, {29});
    resources.set_rate(device, "host1x", 408000000);
  }

  EventLog log;
  DmaArena arena;
  FakeDriverTime time;
  FakeInterruptLines lines;
  FakeResourceControl resources;
  FakeNvTegraHost1x host1x;
  hardware::driver::PlatformDevice device;
  // More windows lent by physical address (the engines' apertures), and the firmware the services carry.
  std::map<uint64_t, hardware::driver::IRegisterSpace*> extra_spaces;
  hardware::driver::IFirmwareSource* firmware = nullptr;

  hardware::driver::DriverServices services() {
    hardware::driver::DriverServices s;
    s.firmware = firmware;
    s.allocator = &arena;
    s.register_spaces = &spaces_;
    s.time = &time;
    s.interrupts = &lines;
    s.resources = &resources;
    return s;
  }

  std::vector<std::string> violations() const { return host1x.violations(); }

  // What the unit's registration builds from the description, for tests of NvTegraHost1x by itself.
  hardware::nv_tegra::NvTegraHost1x::Config config(bool with_lines = true) {
    hardware::nv_tegra::NvTegraHost1x::Config c;
    c.device = &device;
    c.soc = &host1x.info();
    c.main = &host1x;
    c.hypervisor = host1x.info().wide() ? &host1x.hypervisor : nullptr;
    c.common = host1x.info().has_common() ? &host1x.common : nullptr;
    c.resources = &resources;
    c.time = &time;
    c.interrupts = &lines;
    c.allocator = &arena;
    if (with_lines) {
      const uint32_t n = host1x.info().has_common() ? 8 : 1;
      for (uint32_t i = 0; i < n; ++i) c.lines[c.line_count++] = hardware::nv_tegra::NvTegraHost1x::Line{host1x.line_number(i), true, true};
    }
    return c;
  }

 private:
  class Spaces final : public hardware::driver::IRegisterSpaceSource {
   public:
    explicit Spaces(FakeNvTegraBoard& board) : board_(board) {}
    hardware::driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
      if (physical == kMainBase && bytes <= board_.host1x.length()) return &board_.host1x;
      if (physical == kHypervisorBase && bytes <= 0x10000) return &board_.host1x.hypervisor;
      if (physical == kCommonBase && bytes <= 0x10000) return &board_.host1x.common;
      auto extra = board_.extra_spaces.find(physical);
      if (extra != board_.extra_spaces.end() && bytes <= extra->second->length()) return extra->second;
      return nullptr;
    }

   private:
    FakeNvTegraBoard& board_;
  };
  Spaces spaces_;
};

}  // namespace drivertest
