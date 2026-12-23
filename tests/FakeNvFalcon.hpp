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

// Host tests only: a model of an NVIDIA GPU's BAR0 (FakeNvGpu) with falcon microcontrollers in it (FakeNvFalcon), written from
// docs/Hardware/Nvidia/Falcon.md and Falcon.Registers.md, not from the driver. The falcon keeps real IMEM, DMEM and EMEM with block tags and
// secure flags, runs the PIO ports, the upload window of version 0..2 cores, the DMA engine (reading device memory of a DmaArena through
// the bus address, as the falcon reads system memory), the reset and scrubbing state, the CPU start and halt, the interrupt registers, the
// instance-bind state machine, the PC trace, the GA102 core select and the RISC-V status. Firmware is a callback (`on_start`) that runs when
// the CPU is started and may read memory, write the mailboxes and halt.
//
// Assumptions of this model (where the document leaves the hardware's behaviour open, the model takes the reading the drivers rely on):
//   A1. A falcon is held in reset while its PMC_ENABLE bits are clear, its reset register bit 0 (GT215 0x022210) is clear, or its ENGINE
//       (0x3c0) bit 0 is set. Leaving reset clears IMEM/DMEM/EMEM, tags, interrupts and the CPU state and starts scrubbing for
//       `scrub_us` (DMACTL bits 2:1 or HWCFG2 bit 12 set meanwhile). DMACTL resets to 1 (REQUIRE_CTX).
//   A2. A PIO access to IMEM, DMEM or EMEM while in reset or scrubbing is a violation (the document has the drivers wait for scrubbing).
//   A3. IMEMT is applied to a block when word 0 of that block is written through IMEMD; the secure bit of IMEMC marks every block written.
//   A4. DMA moves 256 bytes at DMATRFCMD write time and reports IDLE afterwards (unless `dma_stuck`); physical DMA needs FBIF_CTL bit 7,
//       DMACTL bit 0 clear and the TRANSCFG of the command's index physical (a violation otherwise).
//   A5. Starting the CPU through CPUCTL while CPUCTL bit 6 (alias_en) is set is a violation and does not start it.
//   A6. Instance bind: on the generic falcon, setting ENGCTL bit 3 with NXTCTX written (valid bit set) and the prerequisites of 7.2 in place
//       (ITFEN bit 0, DEBUG1 bit 16, TRANSCFG(1) virtual) sets the bind state to 5 and IRQSTAT bit 3; on the PMU variant writing
//       PMU_NEW_INSTBLK does (DMA indices 0..4 and DEBUG1 bit 16 set before). CTXACK bit 1 then brings the state to 0.
//   A7. The PC trace reports its entry count in TRACEIDX bits 23:16 and the selected entry in TRACEPC.
//   A8. GA102 BCR_CTRL: writing 0 selects the falcon core and sets VALID after `bcr_delay_us`; a locked BCR reads 0xbadf1100.
#pragma once
#include <stdint.h>
#include <string.h>
#include <functional>
#include <mutex>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeNvFalcon;

// BAR0 of one GPU: PMC_BOOT_0, PMC_ENABLE and the other shared registers, a clock and device memory.
class FakeNvGpu {
 public:
  explicit FakeNvGpu(uint32_t boot0 = 0x13200000, EventLog* log = nullptr) : log_(log), bar("bar0", 0x1000000, log), time(log) {
    bar.define(0x000).reset_value(boot0).read_only();
    bar.define(0x200).on_write([this](uint64_t) { changed(0x200); });
  }
  FakeNvGpu(const FakeNvGpu&) = delete;
  FakeNvGpu& operator=(const FakeNvGpu&) = delete;

  // A register whose bit 0 (or PMC bits) holds a falcon in reset: falcons are told when it is written.
  void watch(uint32_t offset) {
    if (offset == 0x200) return;
    bar.define(offset).on_write([this, offset](uint64_t) { changed(offset); });
  }
  void attach(FakeNvFalcon* falcon) { falcons_.push_back(falcon); }
  inline void changed(uint32_t offset);

  EventLog* log_;
  RegisterModel bar;
  FakeDriverTime time;
  DmaArena arena;

 private:
  std::vector<FakeNvFalcon*> falcons_;
};

class FakeNvFalcon {
 public:
  enum class Scrub { None, Dmactl, Hwcfg2 };
  struct Options {
    uint32_t base = 0x10a000;
    uint32_t falcon2 = 0;             // PFALCON2 offset from the base (0: none)
    uint8_t version = 5, security = 0, subversion = 0, imem_ports = 1, dmem_ports = 1;
    bool no_hwcfg1 = false;           // a version-0 chip: HWCFG1 reads 0 (the register does not exist)
    uint32_t imem_bytes = 0x10000, dmem_bytes = 0x10000, emem_bytes = 0;
    uint32_t pmc_mask = 0;            // PMC_ENABLE bits that hold the falcon in reset while clear
    uint32_t reset_register = 0;      // a register whose bit 0 holds it in reset while clear (GT215 0x022210)
    bool engine_reset = false;        // ENGINE (0x3c0) bit 0
    Scrub scrub = Scrub::Dmactl;
    uint64_t scrub_us = 50;
    bool ga102 = false;               // HWCFG2 present
    bool reset_ready = true;          // HWCFG2 bit 31 reads set (false: it never sets)
    bool riscv = false;
    bool bcr_locked = false;
    uint64_t bcr_delay_us = 20;
    bool alias_locked = false;        // CPUCTL bit 6 set: CPUCTL is locked
    uint32_t fbif = 0x600;
    bool pmu_bind = false;            // bind through PMU_NEW_INSTBLK and read the state through ICD (GM200 PMU)
    bool icd_state = false;           // the bind state is read through ICD (0x0dc reads 0)
    bool bind_hangs = false;          // the bind state never reaches 5
    bool dma_stuck = false;           // DMATRFCMD never reports IDLE
    uint32_t dma_full_reads = 0;      // the first n reads of DMATRFCMD report FULL
    uint32_t debug_register = 0;      // BAR0 offset of the debug-mode register; its value is `debug_value`
    uint32_t debug_value = 0;
    uint32_t legacy_dma_config = 0;   // nonzero: DMA follows the legacy self-bootstrap set-up (7.6): 0x618 must hold this value
    uint64_t boot_rom_us = 0;         // nonzero: a secret v0..v3 boot ROM runs this long (IMEMC(0) bit 31 set, then IRQSTAT bit 4)
  };

  FakeNvFalcon(FakeNvGpu& gpu, Options options) : gpu_(gpu), o_(options) {
    imem_.assign(o_.imem_bytes, 0);
    dmem_.assign(o_.dmem_bytes, 0);
    emem_.assign(o_.emem_bytes, 0);
    imem_tag_.assign(o_.imem_bytes / 256, -1);
    imem_secure_.assign(o_.imem_bytes / 256, false);
    dmem_tag_.assign(o_.dmem_bytes / 256, -1);
    in_reset_ = held_in_reset();
    gpu_.attach(this);
    if (o_.reset_register) gpu_.watch(o_.reset_register);
    if (o_.debug_register) gpu_.bar.define(o_.debug_register).reset_value(o_.debug_value);
    wire();
    if (o_.boot_rom_us) {
      boot_rom_busy_ = true;
      gpu_.time.at(o_.boot_rom_us, [this] {
        std::lock_guard<std::mutex> guard(m_);
        boot_rom_busy_ = false;
        irqstat_ |= 0x10;
      });
    }
  }
  FakeNvFalcon(const FakeNvFalcon&) = delete;
  FakeNvFalcon& operator=(const FakeNvFalcon&) = delete;

  // --- What the "firmware" does: runs on every CPU start, outside the model's lock.
  std::function<void(FakeNvFalcon&)> on_start;

  // Halts the CPU (CPUCTL bit 4, IRQSTAT bit 4) with these mailbox values.
  void halt(uint32_t mailbox0, uint32_t mailbox1 = 0) {
    {
      std::lock_guard<std::mutex> guard(m_);
      halted_ = true;
      running_ = false;
      irqstat_ |= 0x10;
    }
    gpu_.bar.poke(o_.base + 0x040, mailbox0);
    gpu_.bar.poke(o_.base + 0x044, mailbox1);
  }
  void raise(uint32_t bits) {
    std::lock_guard<std::mutex> guard(m_);
    irqstat_ |= bits;
  }
  void set_trace(std::vector<uint32_t> pcs) {
    std::lock_guard<std::mutex> guard(m_);
    trace_ = std::move(pcs);
  }
  void set_riscv_active(bool active) {
    std::lock_guard<std::mutex> guard(m_);
    riscv_active_ = active;
  }
  void set_alias_locked(bool locked) {
    std::lock_guard<std::mutex> guard(m_);
    o_.alias_locked = locked;
  }
  void set_bcr_locked(bool locked) {
    std::lock_guard<std::mutex> guard(m_);
    o_.bcr_locked = locked;
  }

  // --- Inspection.
  std::vector<uint8_t> imem(uint32_t at, uint32_t bytes) const { return slice(imem_, at, bytes); }
  std::vector<uint8_t> dmem(uint32_t at, uint32_t bytes) const { return slice(dmem_, at, bytes); }
  std::vector<uint8_t> emem(uint32_t at, uint32_t bytes) const { return slice(emem_, at, bytes); }
  void fill_dmem(uint32_t at, const std::vector<uint8_t>& bytes) {
    std::lock_guard<std::mutex> guard(m_);
    for (size_t i = 0; i < bytes.size() && at + i < dmem_.size(); ++i) dmem_[at + i] = bytes[i];
  }
  void fill_emem(uint32_t at, const std::vector<uint8_t>& bytes) {
    std::lock_guard<std::mutex> guard(m_);
    for (size_t i = 0; i < bytes.size() && at + i < emem_.size(); ++i) emem_[at + i] = bytes[i];
  }
  int imem_tag(uint32_t block) const { std::lock_guard<std::mutex> guard(m_); return block < imem_tag_.size() ? imem_tag_[block] : -2; }
  bool imem_secure(uint32_t block) const { std::lock_guard<std::mutex> guard(m_); return block < imem_secure_.size() && imem_secure_[block]; }
  int dmem_tag(uint32_t block) const { std::lock_guard<std::mutex> guard(m_); return block < dmem_tag_.size() ? dmem_tag_[block] : -2; }
  bool in_reset() const { std::lock_guard<std::mutex> guard(m_); return in_reset_; }
  bool scrubbing() const { std::lock_guard<std::mutex> guard(m_); return scrubbing_; }
  uint32_t resets() const { std::lock_guard<std::mutex> guard(m_); return resets_; }
  uint32_t starts() const { std::lock_guard<std::mutex> guard(m_); return starts_; }
  uint32_t boot_vector_at_start() const { std::lock_guard<std::mutex> guard(m_); return boot_vector_at_start_; }
  bool started_through_alias() const { std::lock_guard<std::mutex> guard(m_); return via_alias_; }
  uint32_t mailbox0_at_start() const { std::lock_guard<std::mutex> guard(m_); return mailbox0_at_start_; }
  uint32_t mailbox1_at_start() const { std::lock_guard<std::mutex> guard(m_); return mailbox1_at_start_; }
  uint32_t irqstat() const { std::lock_guard<std::mutex> guard(m_); return irqstat_; }
  uint32_t irqmask() const { std::lock_guard<std::mutex> guard(m_); return irqmask_; }
  uint32_t bound_instance() const { std::lock_guard<std::mutex> guard(m_); return bound_; }
  uint32_t bind_state() const { std::lock_guard<std::mutex> guard(m_); return bind_state_; }
  uint32_t dma_chunks() const { std::lock_guard<std::mutex> guard(m_); return dma_chunks_; }
  uint32_t retriggers() const { std::lock_guard<std::mutex> guard(m_); return retriggers_; }
  bool riscv_selected() const { std::lock_guard<std::mutex> guard(m_); return riscv_selected_; }
  std::vector<std::string> violations() const { std::lock_guard<std::mutex> guard(m_); return violations_; }
  const Options& options() const { return o_; }
  FakeNvGpu& gpu() { return gpu_; }

  // Called by FakeNvGpu when a register that may hold this falcon in reset was written.
  void reset_lines_changed() { update_reset(); }

 private:
  RegisterModel::Register& reg(uint32_t offset) { return gpu_.bar.define(o_.base + offset); }
  RegisterModel::Register& reg2(uint32_t offset) { return gpu_.bar.define(o_.base + o_.falcon2 + offset); }
  uint32_t peek(uint32_t offset) const { return static_cast<uint32_t>(gpu_.bar.peek(o_.base + offset)); }

  static std::vector<uint8_t> slice(const std::vector<uint8_t>& memory, uint32_t at, uint32_t bytes) {
    std::vector<uint8_t> out;
    for (uint32_t i = 0; i < bytes && at + i < memory.size(); ++i) out.push_back(memory[at + i]);
    return out;
  }
  void violation(std::string text) { violations_.push_back(o_.base ? std::to_string(o_.base) + ": " + text : text); }   // (m_ held)

  bool held_in_reset() const {
    const uint32_t pmc = static_cast<uint32_t>(gpu_.bar.peek(0x200));
    bool held = o_.pmc_mask && (pmc & o_.pmc_mask) != o_.pmc_mask;
    if (o_.reset_register) held |= (gpu_.bar.peek(o_.reset_register) & 1) == 0;
    if (o_.engine_reset) held |= (gpu_.bar.peek(o_.base + 0x3c0) & 1) != 0;
    return held;
  }

  void update_reset() {
    const bool held = held_in_reset();
    bool left = false;
    {
      std::lock_guard<std::mutex> guard(m_);
      if (held && !in_reset_) in_reset_ = true;
      if (!held && in_reset_) {
        in_reset_ = false;
        left = true;
        ++resets_;
        std::fill(imem_.begin(), imem_.end(), 0);
        std::fill(dmem_.begin(), dmem_.end(), 0);
        std::fill(emem_.begin(), emem_.end(), 0);
        std::fill(imem_tag_.begin(), imem_tag_.end(), -1);
        std::fill(imem_secure_.begin(), imem_secure_.end(), false);
        std::fill(dmem_tag_.begin(), dmem_tag_.end(), -1);
        irqstat_ = irqmask_ = 0;
        running_ = halted_ = false;
        bind_state_ = 0;
        scrubbing_ = o_.scrub != Scrub::None;
      }
    }
    if (left) {
      gpu_.bar.poke(o_.base + 0x10c, 1);   // DMACTL: REQUIRE_CTX
      gpu_.bar.poke(o_.base + 0x01c, 0);   // IRQDEST: everything to the falcon
      if (o_.scrub != Scrub::None) {
        gpu_.time.at(o_.scrub_us, [this] {
          std::lock_guard<std::mutex> guard(m_);
          scrubbing_ = false;
        });
      }
    }
  }

  bool memory_ready(const char* what) {   // (m_ held)
    if (in_reset_ || scrubbing_) {
      violation(std::string(what) + " while in reset or scrubbing");
      return false;
    }
    return true;
  }

  void start_cpu(bool via_alias) {
    bool start = false;
    {
      std::lock_guard<std::mutex> guard(m_);
      if (in_reset_) {
        violation("CPU started while in reset");
      } else if (!via_alias && o_.alias_locked) {
        violation("CPUCTL written while locked (alias_en)");
      } else {
        start = true;
        ++starts_;
        running_ = true;
        halted_ = false;
        via_alias_ = via_alias;
        boot_vector_at_start_ = peek(0x104);
        mailbox0_at_start_ = peek(0x040);
        mailbox1_at_start_ = peek(0x044);
      }
    }
    if (start && on_start) on_start(*this);
  }

  void dma_command(uint32_t command) {
    std::lock_guard<std::mutex> guard(m_);
    const bool imem = (command & 0x10) != 0;
    const uint32_t index = (command >> 12) & 7;
    const uint32_t transcfg = peek(o_.fbif + 4 * index);
    if (o_.legacy_dma_config) {
      if (peek(0x618) != o_.legacy_dma_config) {
        violation("legacy DMA without the 0x618 set-up");
        return;
      }
    } else if ((peek(o_.fbif + 0x24) & 0x80) == 0 || (peek(0x10c) & 1) != 0 || (transcfg & 4) == 0) {
      violation("DMA without physical DMA set up");
      return;
    }
    if (((command >> 8) & 7) != 6) {
      violation("DMA size other than 256 bytes");
      return;
    }
    if (command & 0x20) {
      violation("DMA write to external memory");
      return;
    }
    if (!memory_ready("DMA")) return;
    const uint64_t base = (uint64_t{peek(0x110)} << 8) + (uint64_t{peek(0x128) & 0x1ff} << 40);
    const uint32_t fboffs = peek(0x11c), moffs = peek(0x114) & 0xffffff;
    const uint64_t source = base + fboffs;
    if (!gpu_.arena.device_range_ok(source, 256)) {
      violation("DMA source outside device memory");
      return;
    }
    std::vector<uint8_t>& memory = imem ? imem_ : dmem_;
    if ((moffs & 0xff) != 0 || moffs >= memory.size() || memory.size() - moffs < 256) {
      violation("DMA destination outside memory");
      return;
    }
    memcpy(memory.data() + moffs, reinterpret_cast<const void*>(source), 256);
    const uint32_t block = moffs / 256;
    if (imem) {
      imem_tag_[block] = static_cast<int>(fboffs >> 8);
      imem_secure_[block] = ((command >> 2) & 3) != 0;
    } else if (command & (1u << 16)) {
      dmem_tag_[block] = static_cast<int>(fboffs >> 8);
    }
    ++dma_chunks_;
  }

  void bind_request(bool pmu, uint32_t value) {
    std::lock_guard<std::mutex> guard(m_);
    if ((peek(0x048) & 1) == 0) violation("instance bound with ITFEN bit 0 clear");
    if ((peek(0x090) & 0x10000) == 0) violation("instance bound with DEBUG1 bit 16 clear");
    if (pmu) {
      static const uint32_t kIndices[5] = {4, 0, 4, 5, 6};
      for (uint32_t i = 0; i < 5; ++i)
        if (peek(o_.fbif + 4 * i) != kIndices[i]) violation("PMU DMA index " + std::to_string(i) + " not set up before the bind");
    } else {
      if ((peek(o_.fbif + 4) & 7) != 0) violation("TRANSCFG(1) not virtual before the bind");
    }
    if ((value & (1u << 30)) == 0) violation("instance bound without the valid bit");
    pending_bind_ = value;
    if (!o_.bind_hangs) {
      bind_state_ = 5;
      irqstat_ |= 0x08;
    }
  }

  void wire() {
    const uint32_t b = o_.base;
    (void)b;
    // Capabilities.
    const uint32_t hwcfg1 = o_.no_hwcfg1 ? 0u : (o_.version | (o_.security << 4) | (o_.subversion << 6) | (o_.imem_ports << 8) | (o_.dmem_ports << 12));
    reg(0x12c).reset_value(hwcfg1).read_only();
    reg(0x108).reset_value(((o_.imem_bytes / 256) & 0x1ff) | (((o_.dmem_bytes / 256) & 0x1ff) << 9)).read_only();
    reg(0x10c).reset_value(1).on_read([this](uint64_t v) {
      std::lock_guard<std::mutex> guard(m_);
      return (v & ~uint64_t{6}) | ((scrubbing_ && o_.scrub == Scrub::Dmactl) ? 6u : 0u);
    });
    reg(0x0f4).on_read([this](uint64_t) -> uint64_t {
      std::lock_guard<std::mutex> guard(m_);
      if (!o_.ga102) return 0;
      return (o_.reset_ready ? (1u << 31) : 0u) | ((scrubbing_ && o_.scrub == Scrub::Hwcfg2) ? (1u << 12) : 0u) | (o_.riscv ? (1u << 10) : 0u);
    });
    // Reset lines.
    if (o_.engine_reset) reg(0x3c0).on_write([this](uint64_t) { update_reset(); });
    // Interrupts.
    reg(0x000).on_write([this](uint64_t v) { std::lock_guard<std::mutex> guard(m_); irqstat_ |= static_cast<uint32_t>(v); });
    reg(0x004).on_write([this](uint64_t v) { std::lock_guard<std::mutex> guard(m_); irqstat_ &= ~static_cast<uint32_t>(v); });
    reg(0x008).on_read([this](uint64_t) -> uint64_t { std::lock_guard<std::mutex> guard(m_); return irqstat_; });
    reg(0x010).on_write([this](uint64_t v) { std::lock_guard<std::mutex> guard(m_); irqmask_ |= static_cast<uint32_t>(v); });
    reg(0x014).on_write([this](uint64_t v) { std::lock_guard<std::mutex> guard(m_); irqmask_ &= ~static_cast<uint32_t>(v); });
    reg(0x018).on_read([this](uint64_t) -> uint64_t { std::lock_guard<std::mutex> guard(m_); return irqmask_; });
    reg(0x3e8).on_write([this](uint64_t v) { std::lock_guard<std::mutex> guard(m_); retriggers_ += (v & 1) != 0; });
    // CPU.
    reg(0x100).on_write([this](uint64_t v) { if (v & 2) start_cpu(false); });
    reg(0x100).on_read([this](uint64_t) -> uint64_t {
      std::lock_guard<std::mutex> guard(m_);
      return (halted_ ? 0x10u : 0u) | (o_.alias_locked ? 0x40u : 0u);
    });
    reg(0x130).on_write([this](uint64_t v) { if (v & 2) start_cpu(true); });
    // IMEM PIO, ports 0..3.
    for (uint32_t port = 0; port < 4; ++port) {
      reg(0x180 + 0x10 * port).on_write([this, port](uint64_t v) {
        std::lock_guard<std::mutex> guard(m_);
        imem_address_[port] = static_cast<uint32_t>(v) & 0xfffffc;
        imem_control_[port] = static_cast<uint32_t>(v);
        if (port >= o_.imem_ports) violation("IMEM port " + std::to_string(port) + " does not exist");
      });
      reg(0x180 + 0x10 * port).on_read([this, port](uint64_t) -> uint64_t {
        std::lock_guard<std::mutex> guard(m_);
        return (imem_control_[port] & ~0xffffffu) | imem_address_[port] | ((port == 0 && boot_rom_busy_) ? (1u << 31) : 0u);
      });
      reg(0x188 + 0x10 * port).on_write([this, port](uint64_t v) { std::lock_guard<std::mutex> guard(m_); imem_pending_tag_[port] = static_cast<uint32_t>(v) & 0xffff; });
      reg(0x184 + 0x10 * port).on_write([this, port](uint64_t v) {
        std::lock_guard<std::mutex> guard(m_);
        if (!memory_ready("IMEM PIO")) return;
        const uint32_t at = imem_address_[port];
        if (at + 4 > imem_.size()) {
          violation("IMEM PIO past the end");
          return;
        }
        for (uint32_t i = 0; i < 4; ++i) imem_[at + i] = static_cast<uint8_t>(v >> (8 * i));
        if ((at & 0xff) == 0) {
          imem_tag_[at / 256] = static_cast<int>(imem_pending_tag_[port]);
          imem_secure_[at / 256] = (imem_control_[port] & (1u << 28)) != 0;
        }
        if (imem_control_[port] & (1u << 24)) imem_address_[port] = at + 4;
      });
    }
    // DMEM PIO, ports 0..3.
    for (uint32_t port = 0; port < 4; ++port) {
      reg(0x1c0 + 8 * port).on_write([this, port](uint64_t v) {
        std::lock_guard<std::mutex> guard(m_);
        dmem_address_[port] = static_cast<uint32_t>(v) & 0xfffffc;
        dmem_control_[port] = static_cast<uint32_t>(v);
        if (port >= o_.dmem_ports) violation("DMEM port " + std::to_string(port) + " does not exist");
      });
      reg(0x1c0 + 8 * port).on_read([this, port](uint64_t) -> uint64_t {
        std::lock_guard<std::mutex> guard(m_);
        return (dmem_control_[port] & ~0xffffffu) | dmem_address_[port];
      });
      reg(0x1c4 + 8 * port).on_write([this, port](uint64_t v) {
        std::lock_guard<std::mutex> guard(m_);
        if (!memory_ready("DMEM PIO write")) return;
        const uint32_t at = dmem_address_[port];
        if (at + 4 > dmem_.size()) {
          violation("DMEM PIO write past the end");
          return;
        }
        for (uint32_t i = 0; i < 4; ++i) dmem_[at + i] = static_cast<uint8_t>(v >> (8 * i));
        if (dmem_control_[port] & (1u << 24)) dmem_address_[port] = at + 4;
      });
      reg(0x1c4 + 8 * port).on_read([this, port](uint64_t) -> uint64_t {
        std::lock_guard<std::mutex> guard(m_);
        if (!memory_ready("DMEM PIO read")) return 0;
        const uint32_t at = dmem_address_[port];
        if (at + 4 > dmem_.size()) {
          violation("DMEM PIO read past the end");
          return 0;
        }
        uint32_t word = 0;
        for (uint32_t i = 0; i < 4; ++i) word |= uint32_t{dmem_[at + i]} << (8 * i);
        if (dmem_control_[port] & (1u << 25)) dmem_address_[port] = at + 4;
        return word;
      });
    }
    // EMEM PIO, ports 0..3.
    for (uint32_t port = 0; port < 4; ++port) {
      reg(0xac0 + 8 * port).on_write([this, port](uint64_t v) {
        std::lock_guard<std::mutex> guard(m_);
        if (o_.emem_bytes == 0) violation("EMEMC written on a falcon without EMEM");
        emem_address_[port] = static_cast<uint32_t>(v) & 0xfffc;
        emem_control_[port] = static_cast<uint32_t>(v);
      });
      reg(0xac4 + 8 * port).on_write([this, port](uint64_t v) {
        std::lock_guard<std::mutex> guard(m_);
        const uint32_t at = emem_address_[port];
        if (at + 4 > emem_.size()) {
          violation("EMEM write past the end");
          return;
        }
        for (uint32_t i = 0; i < 4; ++i) emem_[at + i] = static_cast<uint8_t>(v >> (8 * i));
        if (emem_control_[port] & (1u << 24)) emem_address_[port] = at + 4;
      });
      reg(0xac4 + 8 * port).on_read([this, port](uint64_t) -> uint64_t {
        std::lock_guard<std::mutex> guard(m_);
        const uint32_t at = emem_address_[port];
        if (at + 4 > emem_.size()) {
          violation("EMEM read past the end");
          return 0;
        }
        uint32_t word = 0;
        for (uint32_t i = 0; i < 4; ++i) word |= uint32_t{emem_[at + i]} << (8 * i);
        if (emem_control_[port] & (1u << 25)) emem_address_[port] = at + 4;
        return word;
      });
    }
    // The upload window of version 0..2 cores.
    reg(0xff8).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> guard(m_);
      if (o_.version >= 3) violation("upload window used on a version 3+ falcon");
      upload_code_ = (v & 0x00100000) != 0;
      upload_at_ = 0;
    });
    reg(0xff4).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> guard(m_);
      if (!memory_ready("upload window")) return;
      std::vector<uint8_t>& memory = upload_code_ ? imem_ : dmem_;
      if (upload_at_ + 4 > memory.size()) {
        violation("upload past the end");
        return;
      }
      for (uint32_t i = 0; i < 4; ++i) memory[upload_at_ + i] = static_cast<uint8_t>(v >> (8 * i));
      upload_at_ += 4;
    });
    // DMA.
    reg(0x118).on_write([this](uint64_t v) { dma_command(static_cast<uint32_t>(v)); });
    reg(0x118).on_read([this](uint64_t) -> uint64_t {
      std::lock_guard<std::mutex> guard(m_);
      if (dma_full_reads_ < o_.dma_full_reads) {
        ++dma_full_reads_;
        return 1;
      }
      return o_.dma_stuck ? 0u : 2u;
    });
    // Instance bind.
    if (o_.pmu_bind) {
      reg(0x480).on_write([this](uint64_t v) { bind_request(true, static_cast<uint32_t>(v)); });
    } else {
      reg(0x0a4).on_write([this](uint64_t v) {
        if (v & 8) bind_request(false, static_cast<uint32_t>(gpu_.bar.peek(o_.base + 0x054)));
      });
    }
    reg(0x058).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> guard(m_);
      if ((v & 2) == 0) return;
      if (bind_state_ != 5) {
        violation("CTXACK written before the bind was requested");
        return;
      }
      if (irqstat_ & 0x08) violation("CTXACK written before IRQSTAT bit 3 was cleared");
      bind_state_ = 0;
      bound_ = pending_bind_;
    });
    reg(0x0dc).on_read([this](uint64_t) -> uint64_t {
      std::lock_guard<std::mutex> guard(m_);
      return (o_.icd_state || o_.pmu_bind) ? 0u : (bind_state_ << 12);
    });
    reg(0x200).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> guard(m_);
      icd_result_ = v == 0x30e ? (bind_state_ << 12) : 0;
    });
    reg(0x20c).on_read([this](uint64_t) -> uint64_t { std::lock_guard<std::mutex> guard(m_); return icd_result_; });
    // PC trace.
    reg(0x148).on_write([this](uint64_t v) { std::lock_guard<std::mutex> guard(m_); trace_index_ = static_cast<uint32_t>(v) & 0xff; });
    reg(0x148).on_read([this](uint64_t) -> uint64_t {
      std::lock_guard<std::mutex> guard(m_);
      return (static_cast<uint32_t>(trace_.size()) << 16) | trace_index_;
    });
    reg(0x14c).on_read([this](uint64_t) -> uint64_t {
      std::lock_guard<std::mutex> guard(m_);
      return trace_index_ < trace_.size() ? trace_[trace_index_] : 0u;
    });
    // PFALCON2: core select, RISC-V status.
    if (o_.falcon2) {
      reg2(0x668).on_write([this](uint64_t v) {
        bool schedule = false;
        {
          std::lock_guard<std::mutex> guard(m_);
          if (o_.bcr_locked) return;
          riscv_selected_ = (v & 0x10) != 0;
          bcr_ = static_cast<uint32_t>(v) & ~1u;
          schedule = !riscv_selected_;
          if (riscv_selected_) bcr_ |= 1;
        }
        if (schedule) {
          gpu_.time.at(o_.bcr_delay_us, [this] {
            std::lock_guard<std::mutex> guard(m_);
            bcr_ |= 1;
          });
        }
      });
      reg2(0x668).on_read([this](uint64_t) -> uint64_t {
        std::lock_guard<std::mutex> guard(m_);
        return o_.bcr_locked ? 0xbadf1100u : bcr_;
      });
      reg2(0x388).on_read([this](uint64_t) -> uint64_t { std::lock_guard<std::mutex> guard(m_); return riscv_active_ ? 0x80u : 0u; });
      reg2(0x240).on_read([this](uint64_t) -> uint64_t { std::lock_guard<std::mutex> guard(m_); return riscv_active_ ? 1u : 0u; });
    }
  }

  FakeNvGpu& gpu_;
  Options o_;
  mutable std::mutex m_;
  std::vector<uint8_t> imem_, dmem_, emem_;
  std::vector<int> imem_tag_, dmem_tag_;
  std::vector<bool> imem_secure_;
  uint32_t imem_address_[4] = {}, imem_control_[4] = {}, imem_pending_tag_[4] = {};
  uint32_t dmem_address_[4] = {}, dmem_control_[4] = {};
  uint32_t emem_address_[4] = {}, emem_control_[4] = {};
  bool boot_rom_busy_ = false;
  bool upload_code_ = false;
  uint32_t upload_at_ = 0;
  bool in_reset_ = false, scrubbing_ = false, running_ = false, halted_ = false, via_alias_ = false;
  uint32_t resets_ = 0, starts_ = 0, boot_vector_at_start_ = 0, mailbox0_at_start_ = 0, mailbox1_at_start_ = 0;
  uint32_t irqstat_ = 0, irqmask_ = 0, retriggers_ = 0;
  uint32_t bind_state_ = 0, pending_bind_ = 0, bound_ = 0, icd_result_ = 0;
  uint32_t dma_chunks_ = 0, dma_full_reads_ = 0;
  uint32_t trace_index_ = 0;
  std::vector<uint32_t> trace_;
  uint32_t bcr_ = 0x11;   // (GA102 parts come up with the RISC-V core selected)
  bool riscv_selected_ = true, riscv_active_ = false;
  std::vector<std::string> violations_;
};

inline void FakeNvGpu::changed(uint32_t) {
  for (FakeNvFalcon* falcon : falcons_) falcon->reset_lines_changed();
}

}  // namespace drivertest
