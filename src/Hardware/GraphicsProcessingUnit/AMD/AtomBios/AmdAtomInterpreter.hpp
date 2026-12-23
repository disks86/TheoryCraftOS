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

// The ATOM command-table interpreter (docs/Hardware/AMD/AtomBios.md sections 3.2, 6.1, 6.2, 8.5 and 8.6), written from the document's
// "native driver" rules (8.5.6), which differ from both Linux copies and from AMD's parser where those are unsafe or undefined:
//
//   - opcode 0 and 127-255 fail the table (Linux ends it successfully); REPEAT, BEEP, SAVE_REG and RESTORE_REG fail it (NotImplemented);
//   - MUL32/DIV32 (123-126) and CTB_DS (122) exist for every chip;
//   - SET_PCI_PORT and SET_SYSIO_PORT are one byte long (the AMD parser's length; Linux skips one more byte) and are counted in events();
//     REG accesses in PCI mode reach the GPU's own configuration space at (u16 + reg_block) x 4 with the width of the instruction's source
//     alignment; system I/O is refused (reads 0, writes dropped, counted);
//   - one comparison state with four values (Below, Equal, Above from COMPARE; NotEqual from TEST): a JUMP_ABOVE/BELOW after TEST is not taken;
//   - DIV and DIV32 by 0 give quotient 0 and remainder 0; a SWITCH case byte that is neither 0x63 nor 0x5A5A fails the table;
//   - the workspace holds the declared size in bytes rounded up to a dword, and an access whose dword does not fit fails the table
//     (Config::workspace_in_dwords selects the Linux sizing of that many dwords; see the status file for why both exist);
//   - PS indices are checked against the parameter space in dwords, FB accesses with fb_base + idx x 4 + 4 <= scratch size (overflow-safe);
//     either failing fails the table instead of being ignored;
//   - nesting is limited to 32 levels and the loop watchdog (20 s by default) runs on the ITimeSource; a top-level execution also has an
//     operation budget so that a loop between two targets, which the watchdog cannot see, still ends;
//   - every image read is bounds-checked; a read outside the image fails the table (BadRead).
//
// Locking (6.2): one context per GPU. execute() takes the context mutex for the whole run, nested CALL_TABLEs included. Callers that pass
// data through the FB scratch (DP AUX, HW I2C) open a Session, which holds the same mutex across copy-in, execute and copy-out, so two
// channels can never interleave their scratch contents (the amdgpu race of section 16). The mutex may sleep: never call under a spin lock or
// from an interrupt routine. Delays go through the ITimeSource (DELAY_MILLISEC may sleep there, DELAY_MICROSEC short waits spin).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::amd_atom {

// What the interpreter needs of the GPU (6.1). Register indices are dword indices; routing an index beyond the MMIO BAR (amdgpu: the indirect
// PCIE space; the AMD parser: MM_INDEX/MM_DATA) is the host's business, since it depends on the chip.
class IAmdAtomHost {
 public:
  virtual uint32_t read_register(uint32_t index) = 0;
  virtual void write_register(uint32_t index, uint32_t value) = 0;
  // The PLL and MC operand spaces. Return false when the chip has no accessor for the space (amdgpu: every chip; radeon: PLL from R600 on):
  // the read gives 0, the write is dropped, and the access is counted in AtomEvents.
  virtual bool read_pll(uint8_t index, uint32_t* value) = 0;
  virtual bool write_pll(uint8_t index, uint32_t value) = 0;
  virtual bool read_mc(uint8_t index, uint32_t* value) = 0;
  virtual bool write_mc(uint8_t index, uint32_t value) = 0;
  // The GPU's own PCI configuration space at a byte offset, 1, 2 or 4 bytes. False: not reachable (read 0, write dropped, counted).
  virtual bool read_config(uint32_t offset, uint8_t bytes, uint32_t* value) = 0;
  virtual bool write_config(uint32_t offset, uint8_t bytes, uint32_t value) = 0;

 protected:
  IAmdAtomHost() = default;
  ~IAmdAtomHost() = default;
};

// Things a run did that the document asks a native driver to log (6.1, 8.5.6, 8.6, section 19's image questions). Counted since initialize().
struct AtomEvents {
  uint32_t pll_accesses = 0, pll_unavailable = 0;
  uint32_t mc_accesses = 0, mc_unavailable = 0;
  uint32_t pci_port_selects = 0, pci_accesses = 0, pci_unavailable = 0;
  uint32_t sysio_port_selects = 0, sysio_refused = 0;
  uint32_t iio_read_missing = 0, iio_write_missing = 0, iio_bad_program = 0;
  uint32_t debug_ops = 0, post_codes = 0;
  uint8_t last_post_code = 0;
};

// The result of one top-level execution.
struct AtomRun {
  AtomError error = AtomError::None;
  uint8_t table = 0;        // the table that failed (the innermost one), or the table run
  uint32_t offset = 0;      // image offset of the instruction that failed
  uint64_t operations = 0;  // instructions and IIO ops executed
  bool ok() const { return error == AtomError::None; }
};

class AmdAtomInterpreter {
 public:
  struct Config {
    uint32_t scratch_bytes = 20 * 1024;           // FB scratch size (7.5 computes it; 20 KB is the default)
    uint64_t loop_timeout_us = 20'000'000;        // amdgpu's 20 s (radeon used 5 s)
    uint64_t max_operations = 200'000'000;        // per top-level execution
    bool workspace_in_dwords = false;             // true: the Linux sizing (the WS byte counts dwords)
  };
  static constexpr uint32_t kMaxDepth = 32;
  static constexpr uint32_t kMaxScratchBytes = 64u << 20;   // the largest size a u16 count of KB (7.5) can ask for

  // The image must be open and outlive the interpreter; so must the host and the time source.
  AmdAtomInterpreter(const AmdAtomImage& image, IAmdAtomHost& host, driver::ITimeSource& time, allocators::IAllocator& allocator);

  // Allocates the zeroed FB scratch and the workspace arena. Call once before execute().
  [[nodiscard]] AtomError initialize(const Config& config);
  bool ready() const { return ready_; }
  uint32_t scratch_bytes() const { return static_cast<uint32_t>(scratch_.size()); }

  // Runs command table `index` with `ps` as its parameter space (8.7: the caller zeroes a buffer of the table's _PS_ALLOCATION, fills the
  // inputs and reads the outputs from the same words). Resets data_block, reg_block, fb_base, io_mode and divmul first (8.5.1).
  [[nodiscard]] AtomRun execute(uint32_t index, ArrayView<uint32_t> ps);

  // Holds the context mutex across several steps: scratch copy-in, execute, copy-out (6.2, 8.8).
  class Session {
   public:
    explicit Session(AmdAtomInterpreter& owner) : owner_(owner) { owner_.mutex_.lock(); }
    ~Session() { owner_.mutex_.unlock(); }
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
    [[nodiscard]] AtomRun execute(uint32_t index, ArrayView<uint32_t> ps) { return owner_.execute_locked(index, ps); }
    // The FB scratch; valid only while the session lives.
    ByteView scratch() { return owner_.scratch_.writable_view(); }

   private:
    AmdAtomInterpreter& owner_;
  };

  // Copies of the counters (taken under the mutex).
  AtomEvents events();

 private:
  struct Frame;
  enum class IoMode : uint8_t { Mm, Iio, Pci, Sysio };
  enum class Compare : uint8_t { Below, Equal, Above, NotEqual };

  AtomRun execute_locked(uint32_t index, ArrayView<uint32_t> ps);
  void run_table(uint32_t index, ArrayView<uint32_t> ps, uint32_t depth, uint32_t ws_base);
  void step(Frame& f, uint8_t opcode);
  void fail(Frame& f, AtomError error);
  bool failed() const { return error_ != AtomError::None; }

  uint8_t fetch8(uint32_t* ip);
  uint16_t fetch16(uint32_t* ip);
  uint32_t fetch32(uint32_t* ip);
  uint32_t fetch_imm(uint32_t align, uint32_t* ip);

  uint32_t read_operand(Frame& f, uint32_t type, uint32_t align, uint32_t* ip, uint32_t* saved);
  void skip_operand(uint32_t type, uint32_t* ip);
  void write_operand(Frame& f, uint32_t type, uint32_t align, uint32_t* ip, uint32_t value, uint32_t saved, bool clear);
  uint32_t read_reg(Frame& f, uint32_t index);
  void write_reg(Frame& f, uint32_t index, uint32_t value, bool clear);
  uint32_t run_iio(uint32_t program, uint32_t index, uint32_t data);
  bool fb_word(Frame& f, uint32_t idx, uint32_t* byte);
  uint32_t* ws_word(Frame& f, uint32_t idx);

  const AmdAtomImage& image_;
  IAmdAtomHost& host_;
  driver::ITimeSource& time_;
  kernel::Mutex mutex_;
  Config config_;
  bool ready_ = false;
  ByteBuffer scratch_;
  ByteBuffer workspace_;     // kMaxDepth frames of at most 255 dwords, used as a stack by nested tables

  // Context state (8.5.1); reset at each top-level execution except shift_, io_attr_ and compare_.
  uint32_t data_block_ = 0, reg_block_ = 0, fb_base_ = 0;
  IoMode io_mode_ = IoMode::Mm;
  uint16_t iio_port_ = 0;
  uint32_t divmul_[2] = {};
  uint8_t shift_ = 0;
  uint16_t io_attr_ = 0;
  Compare compare_ = Compare::Below;

  AtomError error_ = AtomError::None;
  uint8_t error_table_ = 0;
  uint32_t error_offset_ = 0;
  uint64_t operations_ = 0;
  AtomEvents events_;
};

}  // namespace hardware::amd_atom
