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

#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicNpu.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicDevice.hpp"

namespace hardware::qcom_aic {

namespace {

void copy_text(const char* from, char* to, uint64_t capacity) {
  uint64_t i = 0;
  for (; i + 1 < capacity && from[i] != 0; ++i) to[i] = from[i];
  to[i] = 0;
}

// The numbers joined by dots ("1.2.3.4") into `out`.
StringView dotted(ArrayView<const uint16_t> parts, char (&out)[32]) {
  uint32_t n = 0;
  for (uint64_t p = 0; p < parts.size(); ++p) {
    if (p != 0) out[n++] = '.';
    char digits[5];
    uint32_t d = 0;
    uint16_t x = parts[p];
    do {
      digits[d++] = static_cast<char>('0' + x % 10);
      x = static_cast<uint16_t>(x / 10);
    } while (x != 0);
    while (d != 0) out[n++] = digits[--d];
  }
  return StringView(out, n);
}

StringView version_text(const NncVersion& v, char (&out)[32]) {
  const uint16_t parts[] = {v.major, v.minor, v.patch, v.build};
  return dotted(ArrayView<const uint16_t>(parts, 4), out);
}

StringView pair_text(uint16_t major, uint16_t minor, char (&out)[32]) {
  const uint16_t parts[] = {major, minor};
  return dotted(ArrayView<const uint16_t>(parts, 2), out);
}

}  // namespace

CommandStatus QcomAicNpu::refresh() {
  forget();
  QcomAicManage* manage = device_.manage();
  if (!manage || !device_.online()) [[unlikely]] return CommandStatus::NoDevice;
  uint32_t handle = 0;
  const ManageStatus opened = manage->open_client(-1, &handle);
  if (opened != ManageStatus::Ok) [[unlikely]] return opened == ManageStatus::NoMemory ? CommandStatus::NoMemory : CommandStatus::NoDevice;
  NncDeviceInfo info;
  CommandStatus status;
  {
    QcomAicCommands commands(*manage, time_, allocator_, handle);
    status = commands.status(kStatusInfoType, &info);
  }
  manage->close_client(handle);
  if (status != CommandStatus::Ok) [[unlikely]] return status;
  QcomAicNpuFacts f;
  f.known = true;
  f.firmware = info.firmware;
  f.nsp_firmware = info.nsp_firmware;
  copy_text(info.serial, f.serial, sizeof f.serial);
  copy_text(info.board_serial, f.board_serial, sizeof f.board_serial);
  copy_text(info.image_variant, f.image_variant, sizeof f.image_variant);
  f.metadata_major = info.metadata_major;
  f.metadata_minor = info.metadata_minor;
  f.nnc_major = info.nnc_major;
  f.nnc_minor = info.nnc_minor;
  f.nsps = info.resources.nsp_total;
  f.nsps_free = info.resources.nsp_free;
  f.ddr_bytes = uint64_t{info.resources.dram_total} * 1024;   // host_api_resource_info_t counts KiB
  f.ddr_free_bytes = uint64_t{info.resources.dram_free} * 1024;
  f.loaded_networks = info.loaded_networks;
  f.active_networks = info.active_networks;
  {
    kernel::ScopedMutex lock(facts_mutex_);
    facts_ = f;
  }
  __atomic_store_n(&nsps_, f.nsps, __ATOMIC_RELEASE);
  __atomic_store_n(&ddr_bytes_, f.ddr_bytes, __ATOMIC_RELEASE);
  __atomic_add_fetch(&refreshes_, 1u, __ATOMIC_ACQ_REL);
  return CommandStatus::Ok;
}

void QcomAicNpu::forget() {
  __atomic_store_n(&nsps_, 0u, __ATOMIC_RELEASE);
  __atomic_store_n(&ddr_bytes_, uint64_t{0}, __ATOMIC_RELEASE);
  kernel::ScopedMutex lock(facts_mutex_);
  facts_ = QcomAicNpuFacts{};
}

QcomAicNpuFacts QcomAicNpu::facts() const {
  kernel::ScopedMutex lock(facts_mutex_);
  return facts_;
}

void QcomAicNpu::describe(IPropertySink& sink) const {
  const QcomAicNpuFacts f = facts();
  sink.add("Computes", "networks compiled for the card (QPC); operations go to the CPU");
  if (!f.known) {
    sink.add("Card", "not online");
    return;
  }
  char text[32];
  sink.add("Firmware", version_text(f.firmware, text));
  sink.add("NSP firmware", version_text(f.nsp_firmware, text));
  sink.add_text("Image variant", f.image_variant);
  sink.add_text("Serial number", f.serial);
  sink.add_text("Board serial number", f.board_serial);
  sink.add_number("NSPs", f.nsps);
  sink.add_number("NSPs free", f.nsps_free);
  sink.add_number("Memory", f.ddr_bytes >> 20, "MiB");
  sink.add_number("Memory free", f.ddr_free_bytes >> 20, "MiB");
  sink.add_number("Networks loaded", f.loaded_networks);
  sink.add_number("Networks active", f.active_networks);
  sink.add("Metadata version", pair_text(f.metadata_major, f.metadata_minor, text));
  sink.add("NNC protocol", pair_text(f.nnc_major, f.nnc_minor, text));
}

}  // namespace hardware::qcom_aic
