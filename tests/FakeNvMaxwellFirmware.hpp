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

// Host tests only: a linux-firmware nvidia/<chip>/ file set for the Maxwell / Pascal ACR (docs/Hardware/Nvidia/MaxwellPascal.md 8.1-8.3
// and the Firmware companion), built here from the document's container layouts, not from the driver: HS v1 images (nvfw_bin_hdr,
// nvfw_hs_header, nvfw_hs_load_header) with a marker byte telling load from unload, boot-loader files (nvfw_bl_desc), LSF signatures
// (v0 76 bytes, v1 192 bytes), desc.bin images (nvfw_ls_desc / _v1) and the split FECS / GPCCS images. The contents are made up: only the
// layouts are real. Used by NvMaxwellSecureBootTest and NvMaxwellDeviceAcrTest.
#pragma once
#include <stdint.h>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconAcr.hpp"

namespace nvmfw {

using hardware::driver::MemoryFirmwareSource;
using hardware::nv_falcon::kLsfFecs;
using hardware::nv_falcon::kLsfGpccs;
using hardware::nv_falcon::kLsfPmu;
using hardware::nv_falcon::kLsfSec2;

inline constexpr uint8_t kMarkLoad = 0x11, kMarkUnload = 0x22;

struct File {
  std::vector<uint8_t> bytes;
  void put32(size_t at, uint32_t v) {
    if (bytes.size() < at + 4) bytes.resize(at + 4, 0);
    for (int i = 0; i < 4; ++i) bytes[at + i] = static_cast<uint8_t>(v >> (8 * i));
  }
  void fill(size_t at, size_t n, uint8_t seed) {
    if (bytes.size() < at + n) bytes.resize(at + n, 0);
    for (size_t i = 0; i < n; ++i) bytes[at + i] = static_cast<uint8_t>(seed + i);
  }
};

// An HS v1 image (nvfw_bin_hdr, nvfw_hs_header, nvfw_hs_load_header): image 0x800 at file 0x100, non-secure 0..0x100, app 0 at 0x100
// (0x200), data at 0x400 (0x300), signatures of 0x10 bytes (debug 0xd0.., production 0xa0..) patched at image 0x410; marker at data + 0x2f0.
inline File hs_image(uint8_t marker) {
  File f;
  const uint32_t words[] = {0x10de, 1, 0x900, 0x20, 0x100, 0x800, 0, 0, 0x80, 0x10, 0x90, 0x10, 0xa0, 0xa4, 0x40, 0x24,
                            0, 0x100, 0x400, 0x300, 2, 0x100, 0x700, 0x200, 0x100};
  for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); ++i) f.put32(4 * i, words[i]);
  f.fill(0x80, 0x10, 0xd0);
  f.fill(0x90, 0x10, 0xa0);
  f.put32(0xa0, 0x410);
  f.put32(0xa4, 0);
  f.fill(0x100, 0x800, 0x01);
  f.bytes[0x100 + 0x400 + 0x2f0] = marker;
  return f;
}

// A boot loader file (nvfw_bin_hdr + nvfw_bl_desc): code 0xe0 bytes at data + 0, start tag 0xfd, 0x20 bytes of data after the code.
inline File bootloader(uint8_t seed) {
  File f;
  const uint32_t words[] = {0x10de, 1, 0x140, 0x18, 0x40, 0x100, 0xfd, 0, 0, 0xe0, 0xe0, 0x20};
  for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); ++i) f.put32(4 * i, words[i]);
  f.fill(0x40, 0x100, seed);
  return f;
}

inline File signature(uint32_t falcon_id, bool v1) {
  File f;
  f.bytes.assign(v1 ? 192 : 76, 0);
  f.fill(0, 0x20, static_cast<uint8_t>(0x40 + falcon_id));
  f.put32(0x40, 1);
  f.put32(0x48, falcon_id);
  if (v1) f.put32(0x50, 0x21);
  return f;
}

// desc.bin (nvfw_ls_desc 0x28c / _v1 0x290): boot loader 0..0xe0 at IMEM 0xfd00, app 0x100..0x1100 (code 0..0x7f0, data 0x800..0xbf8),
// entry 0x40.
inline File ls_desc(bool v1) {
  File f;
  f.bytes.assign(v1 ? 0x290 : 0x28c, 0);
  const uint32_t head[] = {0, 0xe0, 0xfd00, 0xfd00, 0x100, 0x1000, 0, 0x40, 0, 0, 0x7f0, 0x800, 0x3f8};
  for (size_t i = 0; i < sizeof(head) / sizeof(head[0]); ++i) f.put32(0x50 + 4 * i, head[i]);
  return f;
}

inline File bytes_of(size_t n, uint8_t seed) {
  File f;
  f.fill(0, n, seed);
  return f;
}

// The linux-firmware set of one chip.
struct FirmwareSet {
  std::vector<std::pair<std::string, File>> files;
  std::vector<MemoryFirmwareSource::Image> images;
  std::unique_ptr<MemoryFirmwareSource> source;

  FirmwareSet(const char* chip, bool sec2, bool tegra_pmu, bool gpccs, bool unload_bl, bool has_unload) {
    const std::string base = std::string("nvidia/") + chip + "/";
    const bool v1 = sec2;
    add(base + "acr/bl.bin", bootloader(0x30));
    add(base + "acr/ucode_load.bin", hs_image(kMarkLoad));
    if (has_unload) add(base + "acr/ucode_unload.bin", hs_image(kMarkUnload));
    if (unload_bl) add(base + "acr/unload_bl.bin", bootloader(0x60));
    add(base + "gr/fecs_bl.bin", bootloader(0x70));
    add(base + "gr/fecs_inst.bin", bytes_of(0x7f0, 0x01));
    add(base + "gr/fecs_data.bin", bytes_of(0x3f8, 0x81));
    add(base + "gr/fecs_sig.bin", signature(kLsfFecs, v1));
    if (gpccs) {
      add(base + "gr/gpccs_bl.bin", bootloader(0x90));
      add(base + "gr/gpccs_inst.bin", bytes_of(0x7f0, 0x11));
      add(base + "gr/gpccs_data.bin", bytes_of(0x3f8, 0x91));
      add(base + "gr/gpccs_sig.bin", signature(kLsfGpccs, v1));
    }
    if (sec2) {
      add(base + "sec2/desc-1.bin", ls_desc(true));
      add(base + "sec2/image-1.bin", bytes_of(0x1100, 0x21));
      add(base + "sec2/sig-1.bin", signature(kLsfSec2, true));
    }
    if (tegra_pmu) {
      add(base + "pmu/desc.bin", ls_desc(false));
      add(base + "pmu/image.bin", bytes_of(0x1100, 0x31));
      add(base + "pmu/sig.bin", signature(kLsfPmu, false));
    }
    rebuild();
  }
  void add(const std::string& name, File f) { files.emplace_back(name, std::move(f)); }
  // The four PGRAPH register lists of 8.1 (nvidia/<chip>/gr/sw_*.bin), one or two records each in the record formats of 8.1: sw_nonctx
  // and sw_bundle_init {address, value}, sw_ctx {address, index, value}, sw_method_init {method << 16 | class, value} of `klass`.
  void add_gr_lists(const char* chip, uint32_t klass) {
    const std::string base = std::string("nvidia/") + chip + "/gr/";
    File nonctx, ctx, bundles, methods;
    nonctx.put32(0, 0x404000), nonctx.put32(4, 0xc0000000u);
    ctx.put32(0, 0x405830), ctx.put32(4, 0), ctx.put32(8, 0x00000a51u);
    bundles.put32(0, 0x1e100), bundles.put32(4, 1);
    methods.put32(0, (0x44u << 16) | klass), methods.put32(4, 5), methods.put32(8, (0x45u << 16) | klass), methods.put32(12, 6);
    add(base + "sw_nonctx.bin", nonctx);
    add(base + "sw_ctx.bin", ctx);
    add(base + "sw_bundle_init.bin", bundles);
    add(base + "sw_method_init.bin", methods);
    rebuild();
  }
  void rebuild() {
    images.clear();
    for (auto& [name, f] : files) images.push_back({StringView(name.c_str(), name.size()), ConstByteView(f.bytes.data(), f.bytes.size())});
    source = std::make_unique<MemoryFirmwareSource>(ArrayView<const MemoryFirmwareSource::Image>(images.data(), images.size()));
  }
  File* find(const std::string& suffix) {
    for (auto& [name, f] : files)
      if (name.size() >= suffix.size() && name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0) return &f;
    return nullptr;
  }
};

}  // namespace nvmfw
