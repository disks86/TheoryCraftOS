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

#include "Hardware/Guest/QemuTestExit.hpp"
#include "Utility/ByteStream.hpp"

#if defined(__x86_64__) && !defined(TCOS_HOST_TEST)
#include <cpuid.h>
#include "Hardware/IoPort.hpp"
#define TCOS_FW_CFG_PORTS 1
#endif

namespace hardware {

Optional<FwCfgFile> fw_cfg_match_entry(ConstByteView entry, StringView name) {
  ByteReader in(entry);
  FwCfgFile file;
  file.size = in.be32();
  file.select = in.be16();
  in.skip(2);
  const ConstByteView name_bytes = in.take(kFwCfgNameBytes);
  if (!in.ok()) [[unlikely]] return {};
  // The name ends at its first NUL; an entry with none in its 56 bytes is malformed.
  uint64_t length = 0;
  while (length < name_bytes.size() && name_bytes[length] != 0) ++length;
  if (length == name_bytes.size()) [[unlikely]] return {};
  if (length != name.size()) return {};
  for (uint64_t i = 0; i < length; ++i)
    if (name_bytes[i] != static_cast<uint8_t>(name.data()[i])) return {};
  return file;
}

#ifdef TCOS_FW_CFG_PORTS

namespace {

void select_key(uint16_t key) { IoPort(QemuFwCfg::kSelectorPort).write16(key); }

void read_bytes(ByteView out) {
  const IoPort data(QemuFwCfg::kDataPort);
  for (uint8_t& b : out) b = data.read8();
}

}  // namespace

bool QemuFwCfg::present() {
  // Real hardware never has its ports 0x510/0x511 touched: only a virtual machine (CPUID leaf 1, ECX bit 31) can have fw_cfg.
  unsigned eax = 0, ebx = 0, ecx = 0, edx = 0;
  if (!__get_cpuid(1, &eax, &ebx, &ecx, &edx) || (ecx & (1u << 31)) == 0) return false;
  uint8_t signature[4] = {};
  select_key(kSignatureKey);
  read_bytes(ByteView(signature));
  return signature[0] == 'Q' && signature[1] == 'E' && signature[2] == 'M' && signature[3] == 'U';
}

Optional<FwCfgFile> QemuFwCfg::find(StringView name) {
  if (!present()) return {};
  select_key(kFileDirectoryKey);
  uint8_t count_bytes[4] = {};
  read_bytes(ByteView(count_bytes));
  ByteReader count_reader{ConstByteView(count_bytes)};
  const uint32_t count = count_reader.be32();
  // (QEMU has a few dozen files; a count beyond this is not a directory worth walking)
  if (count > 4096) [[unlikely]] return {};
  uint8_t entry[kFwCfgDirectoryEntryBytes] = {};
  for (uint32_t i = 0; i < count; ++i) {
    read_bytes(ByteView(entry));      // (the data port advances through the directory as it is read)
    if (Optional<FwCfgFile> file = fw_cfg_match_entry(ConstByteView(entry), name)) return file;
  }
  return {};
}

bool QemuFwCfg::read(const FwCfgFile& file, ByteView out) {
  if (out.size() > file.size) [[unlikely]] return false;
  if (!present()) [[unlikely]] return false;
  select_key(file.select);
  read_bytes(out);
  return true;
}

bool QemuDisplay::shows_blob_scanouts() {
  if (!probed_) {
    uint8_t content[1] = {};
    const Optional<FwCfgFile> file = QemuFwCfg::find(kFwCfgName);
    shows_ = file.has_value() && file->size >= sizeof content && QemuFwCfg::read(*file, ByteView(content)) && content_allows(ConstByteView(content));
    probed_ = true;
  }
  return shows_;
}

bool QemuTestExit::probe() {
  if (!probed_) {
    enabled_ = QemuFwCfg::find(kFwCfgName).has_value();
    probed_ = true;
  }
  return enabled_;
}

bool QemuTestExit::exit(uint8_t value) {
  if (!probe()) return false;
  IoPort(kPort).write8(value);
  // (QEMU stops at the write; should it carry on, nothing else is left to do)
  for (;;) __asm__ volatile("hlt");
}

#else

// (no x86 I/O ports: QEMU's fw_cfg is memory-mapped there, and isa-debug-exit is x86-only)
bool QemuFwCfg::present() { return false; }
Optional<FwCfgFile> QemuFwCfg::find(StringView) { return {}; }
bool QemuFwCfg::read(const FwCfgFile&, ByteView) { return false; }
bool QemuDisplay::shows_blob_scanouts() { return false; }
bool QemuTestExit::probe() {
  probed_ = true;
  return false;
}
bool QemuTestExit::exit(uint8_t) { return false; }

#endif

}  // namespace hardware
