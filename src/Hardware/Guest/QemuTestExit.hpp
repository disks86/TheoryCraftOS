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

#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"
#include "Utility/StringView.hpp"

namespace hardware {

// One file of QEMU's firmware configuration device (fw_cfg): the key that selects it and its size in bytes.
struct FwCfgFile {
  uint16_t select = 0;
  uint32_t size = 0;
};

// The fw_cfg file directory (key 0x19) is a big-endian count followed by entries of this size: be32 size, be16 select, be16 reserved and a
// NUL-terminated name of 56 bytes (docs/specs/fw_cfg.rst in QEMU).
constexpr uint32_t kFwCfgDirectoryEntryBytes = 64;
constexpr uint32_t kFwCfgNameBytes = 56;

// The file one directory entry describes, if its name is `name`. Empty for an entry that is truncated, has no terminating NUL within its
// 56 name bytes, or names another file.
[[nodiscard]] Optional<FwCfgFile> fw_cfg_match_entry(ConstByteView entry, StringView name);

// QEMU's fw_cfg device through its x86 I/O ports (selector 0x510, data 0x511). Absent on real hardware and other hypervisors: present()
// checks the "QEMU" signature first, and every other call returns empty or false without it.
class QemuFwCfg {
 public:
  static constexpr uint16_t kSelectorPort = 0x510;
  static constexpr uint16_t kDataPort = 0x511;
  static constexpr uint16_t kSignatureKey = 0x0000;
  static constexpr uint16_t kFileDirectoryKey = 0x0019;

  [[nodiscard]] static bool present();
  // The file named `name` (as given to QEMU with -fw_cfg name=...), searched in the directory.
  [[nodiscard]] static Optional<FwCfgFile> find(StringView name);
  // Reads the first out.size() bytes of `file`; false if the file is shorter or there is no device.
  [[nodiscard]] static bool read(const FwCfgFile& file, ByteView out);
};

// What the host's display does with a blob scanout (a virtio-gpu SET_SCANOUT_BLOB of the host 3D device's memory). QEMU answers the command with success
// whatever its display is, but only some displays show the picture: GTK, egl-headless and D-Bus do, the SDL window shows nothing and keeps its last frame.
// The guest cannot see which one it has, so whoever starts QEMU says so with the fw_cfg file kFwCfgName holding "1" (the run targets and
// scripts/qemu-run.py pass it for the displays that do). Without it the answer is no, and frames are copied through the guest, which every display shows.
class QemuDisplay {
 public:
  static constexpr StringView kFwCfgName = "opt/org.theorycraftos/blob-scanout";
  // What the file's content says: true only for content that starts with '1'.
  [[nodiscard]] static bool content_allows(ConstByteView content) { return !content.empty() && content[0] == '1'; }
  // Reads the file (once; later calls answer from memory).
  [[nodiscard]] static bool shows_blob_scanouts();

 private:
  static inline bool probed_ = false;
  static inline bool shows_ = false;
};

// QEMU's isa-debug-exit device, for unattended test runs: writing value v to its port makes QEMU exit at once with status (v << 1) | 1.
// It acts only when the host asked for it with the fw_cfg file kFwCfgName (scripts/qemu-run.py passes it together with
// -device isa-debug-exit,iobase=0xf4), so an interactive run, real hardware or another hypervisor never has its port written.
class QemuTestExit {
 public:
  static constexpr StringView kFwCfgName = "opt/org.theorycraftos/test-exit";
  static constexpr uint16_t kPort = 0xf4;
  static constexpr uint8_t kPassed = 0;      // QEMU exits with 1
  static constexpr uint8_t kFailed = 1;      // QEMU exits with 3

  // Looks for the request once and remembers the answer. Call before enabled() or exit().
  static bool probe();
  static bool enabled() { return enabled_; }
  // Ends the virtual machine with `value`. Returns false (and does nothing) when the host did not ask for it; does not return otherwise.
  // Nothing is flushed: use it where nothing is left to write (a RAM file system), else set_pending() and shut down in order.
  static bool exit(uint8_t value);

  // Records the value for the end of an orderly shutdown: the kernel flushes storage, then exit_pending() ends the machine with it
  // in place of the firmware's power-off. Safe from any thread.
  static void set_pending(uint8_t value) { __atomic_store_n(&pending_, static_cast<uint16_t>(0x100u | value), __ATOMIC_RELEASE); }
  // Ends the machine with the recorded value; false (nothing done) if none was recorded or the host did not ask for it.
  static bool exit_pending() {
    const uint16_t pending = __atomic_load_n(&pending_, __ATOMIC_ACQUIRE);
    if ((pending & 0x100u) == 0) return false;
    return exit(static_cast<uint8_t>(pending));
  }

 private:
  // probe() and exit() are called from one thread at a time (the autorun, the Wine test program, the end of shutdown).
  static inline bool probed_ = false;
  static inline bool enabled_ = false;
  static inline uint16_t pending_ = 0;      // (bit 8: a value was recorded; bits 0-7: the value)
};

}  // namespace hardware
