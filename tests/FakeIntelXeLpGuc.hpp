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

// Host tests only: a GuC joined to the whole-GPU model of FakeIntelXeLpMachine.hpp, for the GuC paths of docs/Hardware/Intel/Gen12XeLP.md
// section 8 and 7.1 steps 11, 12 and 15 (checklist F1). Written from the documents, not from the driver. It is:
//   - the GuC/HuC unit's shim model (FakeIntelUcGuc.hpp: GDRST, DMA, boot ROM, the MMIO message registers) and its CT model
//     (FakeIntelUcCtGuc.hpp), with the GuC's memory (CT rings, ADS, log) in a FakeIntelUcGgtt the GT hands to the GuC unit
//     (XeLpGtHardwareConfig::uc_ggtt);
//   - one register space for the driver (`registers`) that sends the GuC's registers (GuCHuC.md 5.1 and 5.4: 0xc000 to 0xcfff, the Gen11+
//     doorbell 0x1901f0 and message registers 0x190240..0x19024c, the GuC interrupt enable and mask 0x190038 and 0x1900e8, PMINTRMSK
//     0xa168, MISCCPCTL 0x9424, ARAT_C6DIS 0xa178, GT_PM_CONFIG 0x13816c) to the shim and everything else to the machine. GDRST goes to
//     both: a full reset (bit 0) resets the GuC as well (the GuC domain, bit 3, is part of the full domain) and clears the HuC's
//     authentication (HUC_KERNEL_LOAD_INFO 0xc1dc);
//   - the GuC's submission side (GuCHuC.md 10.2, 10.3): REGISTER_CONTEXT (0x4502) records guc_id, class, submit mask and the context
//     descriptor (parameters 10 and 11); SCHED_CONTEXT_MODE_SET (0x1001) enable runs the context on the machine's engine of that class and
//     logical instance (FakeIntelXeLpMachine::run_context, no CSB: the context's breadcrumb store is what the host waits for), then posts
//     SCHED_CONTEXT_MODE_DONE (0x1002) with the new state; SCHED_CONTEXT (0x1000) runs an enabled context again; DEREGISTER_CONTEXT
//     (0x4503) posts DEREGISTER_CONTEXT_DONE (0x4600). Requests out of order are recorded as errors;
//   - SLPC (GuCHuC.md 12): the reset event (event 0) takes the shared page and sets its state to running (3) unless `slpc_runs` is false;
//     HUC_AUTH (0x4000) sets HUC_KERNEL_LOAD_INFO bit 0 unless `huc_auth_fails`.
//
// Assumptions (readings of the documents, not measurements): the logical instances of a class are the present engines of that class in
// instance order (VCS0 is logical 0 of video decode, VCS2 logical 1); the GuC runs an enabled context at once and the run has ended when the
// mode-done event is posted; the registers routed to the shim are only ever touched by the GuC unit.
#pragma once
#include <stdint.h>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "FakeIntelUcCtGuc.hpp"
#include "FakeIntelUcGgtt.hpp"
#include "FakeIntelUcGuc.hpp"
#include "FakeIntelXeLpMachine.hpp"

namespace drivertest {

struct FakeIntelXeLpGuc {
  using Message = FakeIntelUcCtGuc::Message;
  using Dwords = std::vector<uint32_t>;
  static constexpr uint32_t kGdrst = 0x941C, kHucLoadInfo = 0xC1DC, kPmintrmsk = 0xA168;
  static constexpr uint16_t kRegister = 0x4502, kModeSet = 0x1001, kModeDone = 0x1002, kSchedule = 0x1000, kDeregister = 0x4503,
                            kDeregisterDone = 0x4600, kSlpc = 0x3003, kHucAuth = 0x4000, kSoftReset = 0x5507, kHwconfig = 0x4100;

  // The driver's BAR 0: the GuC's registers to the shim, the rest to the machine.
  class Registers final : public hardware::driver::IRegisterSpace {
   public:
    explicit Registers(FakeIntelXeLpGuc& owner) : owner_(owner) {}
    uint64_t read(uint64_t offset, uint8_t bytes) override {
      return guc_register(offset) ? owner_.shim.gt.read(offset, bytes) : owner_.machine.regs.read(offset, bytes);
    }
    void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
      if (offset == kGdrst) {
        owner_.machine.regs.write(offset, bytes, value);
        owner_.gdrst(static_cast<uint32_t>(value));
        return;
      }
      if (guc_register(offset)) owner_.shim.gt.write(offset, bytes, value);
      else owner_.machine.regs.write(offset, bytes, value);
    }
    uint64_t length() const override { return owner_.machine.regs.length(); }

    static bool guc_register(uint64_t o) {
      return (o >= 0xC000 && o < 0xD000) || o == 0x1901F0 || (o >= 0x190240 && o < 0x190250) || o == 0x190038 || o == 0x1900E8 ||
             o == kPmintrmsk || o == 0x9424 || o == 0xA178 || o == 0x13816C;
    }

   private:
    FakeIntelXeLpGuc& owner_;
  };

  struct Context {
    uint32_t guc_class = 0, mask = 0;
    uint64_t descriptor = 0;
    bool enabled = false;
  };

  FakeIntelXeLpMachine& machine;
  FakeIntelUcGuc shim;
  FakeIntelUcGgtt ggtt;
  FakeIntelUcCtGuc ct;
  Registers registers{*this};

  // What a test sets.
  bool slpc_runs = true, huc_auth_fails = false;
  bool hold_mode_done = false;   // no SCHED_CONTEXT_MODE_DONE is posted (the host's 5 s limit)
  bool hold_dereg = false;       // no DEREGISTER_CONTEXT_DONE
  bool ban_on_enable = false;    // the enable is answered with CONTEXT_RESET_NOTIFICATION (0x1008) and no run

  explicit FakeIntelXeLpGuc(FakeIntelXeLpMachine& m) : machine(m), shim(m.gt.rig.time), ct(shim, ggtt) {
    shim.memory = [this](uint64_t address, uint64_t bytes) -> const uint8_t* { return ggtt.at(address, bytes); };
    shim.gt.poke(kPmintrmsk, 0x201);
    ct.on_message = [this](const Message& message) { return handle(message); };
    ct.other_mmio = [this](const Dwords& request) { return other_mmio(request); };
  }

  // ------------------------------------------------------------------ what a test reads
  size_t count(uint16_t action) {
    std::lock_guard<std::mutex> g(mutex_);
    size_t n = 0;
    for (const Dwords& m : sent_) n += (m[0] & 0xFFFF) == action;
    return n;
  }
  size_t mmio_count(uint16_t action) {
    std::lock_guard<std::mutex> g(mutex_);
    size_t n = 0;
    for (const Dwords& m : mmio_) n += (m[0] & 0xFFFF) == action;
    return n;
  }
  uint32_t context_runs() {
    std::lock_guard<std::mutex> g(mutex_);
    return runs_;
  }
  size_t registered() {
    std::lock_guard<std::mutex> g(mutex_);
    return contexts_.size();
  }
  std::vector<uint32_t> classes_run() {
    std::lock_guard<std::mutex> g(mutex_);
    return classes_;
  }
  uint32_t guc_copies() const {
    uint32_t n = 0;
    for (const FakeIntelUcGuc::Copy& c : shim.copies) n += (c.flags & 0x10) != 0;
    return n;
  }
  uint32_t huc_copies() const {
    uint32_t n = 0;
    for (const FakeIntelUcGuc::Copy& c : shim.copies) n += (c.flags & 0x200) != 0;
    return n;
  }
  std::vector<std::string> violations() {
    std::vector<std::string> out;
    {
      std::lock_guard<std::mutex> g(mutex_);
      out = errors_;
    }
    for (const std::string& v : ct.violations()) out.push_back("ct: " + v);
    for (const std::string& v : shim.violations()) out.push_back("shim: " + v);
    for (const std::string& v : ggtt.violations()) out.push_back("ggtt: " + v);
    return out;
  }

 private:
  // The engine base of a GuC class and logical instance on the machine's fused part (VCS0, VCS2, VECS0 present).
  static uint32_t engine_base(uint32_t guc_class, uint32_t logical) {
    if (guc_class == 0 && logical == 0) return FakeIntelXeLpMachine::kRender;
    if (guc_class == 3 && logical == 0) return FakeIntelXeLpMachine::kBlitter;
    if (guc_class == 1 && logical == 0) return FakeIntelXeLpMachine::kVcs0;
    if (guc_class == 1 && logical == 1) return FakeIntelXeLpMachine::kVcs2;
    if (guc_class == 2 && logical == 0) return FakeIntelXeLpMachine::kVecs0;
    return 0;
  }

  void gdrst(uint32_t value) {
    // The full domain resets the GuC with it.
    if (value & 1u) value |= 1u << 3;
    if (value & (1u << 3)) {
      shim.gt.write32(kGdrst, value);
      shim.gt.poke(kHucLoadInfo, 0);
      std::lock_guard<std::mutex> g(mutex_);
      contexts_.clear();
    }
  }

  // The run of an enabled context; true when it ran.
  bool run(uint32_t id) {
    uint32_t base = 0;
    uint64_t descriptor = 0;
    {
      std::lock_guard<std::mutex> g(mutex_);
      const auto it = contexts_.find(id);
      if (it == contexts_.end() || !it->second.enabled || it->second.mask == 0) return false;
      base = engine_base(it->second.guc_class, static_cast<uint32_t>(__builtin_ctz(it->second.mask)));
      descriptor = it->second.descriptor;
      if (base == 0) {
        errors_.push_back("context on an engine the part does not have");
        return false;
      }
      ++runs_;
      classes_.push_back(it->second.guc_class);
    }
    machine.run_context(base, descriptor, false);
    return true;
  }

  std::vector<Message> handle(const Message& m) {
    const uint32_t action = m.hxg[0] & 0xFFFF, type = m.hxg[0] >> 28 & 7;
    std::vector<Message> out;
    uint32_t to_run = ~0u;
    {
      std::lock_guard<std::mutex> g(mutex_);
      sent_.push_back(m.hxg);
      switch (action) {
        case kRegister: {
          if (m.hxg.size() < 12) {
            errors_.push_back("REGISTER_CONTEXT shorter than 11 parameters");
            break;
          }
          const uint32_t id = m.hxg[2];
          if ((m.hxg[1] & 1u) == 0) errors_.push_back("REGISTER_CONTEXT without the kernel-mode flag");
          for (uint32_t i = 5; i <= 9; ++i)
            if (m.hxg[i] != 0) errors_.push_back("REGISTER_CONTEXT with a work queue for a normal context");
          if (contexts_.count(id)) errors_.push_back("context registered twice");
          contexts_[id] = Context{m.hxg[3], m.hxg[4], m.hxg[10] | uint64_t{m.hxg[11]} << 32, false};
          break;
        }
        case kModeSet: {
          const uint32_t id = m.hxg[1], on = m.hxg[2];
          const auto it = contexts_.find(id);
          if (it == contexts_.end()) {
            errors_.push_back("mode set for an unregistered context");
            break;
          }
          if (on && ban_on_enable) {
            out.push_back(FakeIntelUcCtGuc::event(0x1008, {id}));
            break;
          }
          it->second.enabled = on != 0;
          if (on) to_run = id;
          if (!hold_mode_done) out.push_back(FakeIntelUcCtGuc::event(kModeDone, {id, on}));
          break;
        }
        case kSchedule: {
          const auto it = contexts_.find(m.hxg[1]);
          if (it == contexts_.end() || !it->second.enabled) errors_.push_back("SCHED_CONTEXT for a disabled context");
          else to_run = m.hxg[1];
          break;
        }
        case kDeregister: {
          const auto it = contexts_.find(m.hxg[1]);
          if (it == contexts_.end()) {
            errors_.push_back("deregister of an unregistered context");
            break;
          }
          if (it->second.enabled) errors_.push_back("deregister while enabled");
          contexts_.erase(it);
          if (!hold_dereg) out.push_back(FakeIntelUcCtGuc::event(kDeregisterDone, {m.hxg[1]}));
          break;
        }
        case kSlpc:
          if ((m.hxg[1] >> 8) == 0) {
            slpc_shared_ = m.hxg[2];
            if (slpc_runs)
              if (uint8_t* w = ggtt.at(slpc_shared_ + 4, 4)) {
                const uint32_t running = 3;
                memcpy(w, &running, 4);
              }
          }
          break;
        default: break;
      }
    }
    if (action == kHucAuth && !huc_auth_fails) shim.gt.poke_bits(kHucLoadInfo, 1);
    // The run comes before the mode-done event is read by the host: the GuC starts the context as soon as it is enabled.
    if (to_run != ~0u) (void)run(to_run);
    if (type == 0) out.push_back(FakeIntelUcCtGuc::reply_success(m.fence, 0));
    return out;
  }

  Dwords other_mmio(const Dwords& r) {
    {
      std::lock_guard<std::mutex> g(mutex_);
      mmio_.push_back(r);
    }
    const uint32_t action = r[0] & 0xFFFF;
    if (action == kSoftReset) return Dwords{FakeIntelUcCtGuc::kSuccess};
    if (action == kHwconfig) return Dwords{FakeIntelUcCtGuc::kSuccess | 0};   // no table on these parts
    return Dwords{FakeIntelUcCtGuc::kFailure | 0x30};
  }

  std::mutex mutex_;
  std::map<uint32_t, Context> contexts_;
  std::vector<Dwords> sent_, mmio_;
  std::vector<std::string> errors_;
  std::vector<uint32_t> classes_;
  uint32_t runs_ = 0;
  uint64_t slpc_shared_ = 0;
};

}  // namespace drivertest
