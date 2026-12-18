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

#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdGfx11Firmware.hpp"

namespace hardware {

namespace {
// common_firmware_header (amdgpu_ucode.h), 32 bytes: size_bytes, header_size_bytes, header_version_major/minor (16 bit), ip_version_major/minor,
// ucode_version, ucode_size_bytes, ucode_array_offset_bytes, crc32. The kind-specific header follows it.
constexpr uint32_t kCommonHeaderBytes = 32;
constexpr uint32_t kHeaderVersionMajor = 8, kHeaderVersionMinor = 10, kUcodeSize = 20, kUcodeOffset = 24;

uint32_t le32(ConstByteView file, uint64_t offset, bool* ok) {
  ConstByteView v;
  if (!file.try_subview(offset, 4, &v)) [[unlikely]] {
    *ok = false;
    return 0;
  }
  return uint32_t{v[0]} | uint32_t{v[1]} << 8 | uint32_t{v[2]} << 16 | uint32_t{v[3]} << 24;
}
uint16_t le16(ConstByteView file, uint64_t offset, bool* ok) {
  ConstByteView v;
  if (!file.try_subview(offset, 2, &v)) [[unlikely]] {
    *ok = false;
    return 0;
  }
  return static_cast<uint16_t>(v[0] | v[1] << 8);
}

class Cutter {
 public:
  Cutter(ArrayView<AmdFirmwareImage> out, const char** problem) : out_(out), problem_(problem) {}
  // Adds [offset, offset + size) of `file` as one image; an empty size adds nothing (an image the file does not have).
  void add(ConstByteView file, uint64_t offset, uint64_t size, AmdPspFirmwareType type, const char* name) {
    if (!ok_ || size == 0) return;
    ConstByteView image;
    if (!file.try_subview(offset, size, &image) || count_ >= out_.size()) [[unlikely]] {
      fail(name);
      return;
    }
    out_[count_++] = AmdFirmwareImage{type, image, name};
  }
  void fail(const char* name) {
    if (ok_ && problem_) *problem_ = name;
    ok_ = false;
  }
  uint32_t result() const { return ok_ ? count_ : 0; }
  bool ok() const { return ok_; }

 private:
  ArrayView<AmdFirmwareImage> out_;
  const char** problem_;
  uint32_t count_ = 0;
  bool ok_ = true;
};

// The image the common header describes (ucode_array_offset_bytes, ucode_size_bytes), less `trim` bytes at its end.
void add_common(Cutter& c, ConstByteView file, uint32_t major, AmdPspFirmwareType type, const char* name, uint64_t trim = 0) {
  bool ok = file.size() >= kCommonHeaderBytes;
  const uint16_t version = le16(file, kHeaderVersionMajor, &ok);
  const uint32_t size = le32(file, kUcodeSize, &ok), offset = le32(file, kUcodeOffset, &ok);
  if (!ok || version != major || trim > size) [[unlikely]] return c.fail(name);
  c.add(file, offset, size - trim, type, name);
}
}  // namespace

ConstByteView amd_psp_toc_image(ConstByteView file) {
  bool ok = file.size() >= kCommonHeaderBytes;
  const uint16_t major = le16(file, kHeaderVersionMajor, &ok);
  const uint32_t size = le32(file, kUcodeSize, &ok), offset = le32(file, kUcodeOffset, &ok);
  ConstByteView image;
  if (!ok || major != 1 || size == 0 || !file.try_subview(offset, size, &image)) [[unlikely]] return ConstByteView();
  return image;
}

uint32_t amd_gfx11_images(const AmdGfx11Files& f, ArrayView<AmdFirmwareImage> out, const char** problem) {
  using T = AmdPspFirmwareType;
  Cutter c(out, problem);
  bool ok = true;

  // SDMA 6 (sdma_firmware_header_v2_0): the context thread at the common offset, the control thread at ctl_ucode_offset.
  {
    const uint16_t major = le16(f.sdma, kHeaderVersionMajor, &ok);
    const uint32_t base = le32(f.sdma, kUcodeOffset, &ok);
    const uint32_t ctx_size = le32(f.sdma, kCommonHeaderBytes + 4, &ok);
    const uint32_t ctl_offset = le32(f.sdma, kCommonHeaderBytes + 16, &ok), ctl_size = le32(f.sdma, kCommonHeaderBytes + 20, &ok);
    if (!ok || major != 2) [[unlikely]] c.fail("sdma");
    c.add(f.sdma, base, ctx_size, T::SdmaTh0, "SDMA thread 0");
    c.add(f.sdma, ctl_offset, ctl_size, T::SdmaTh1, "SDMA thread 1");
  }
  // The F32 command processor (gfx_firmware_header_v1_0: ucode_feature_version, jt_offset, jt_size after the common header).
  add_common(c, f.pfp, 1, T::CpPfp, "PFP");
  add_common(c, f.me, 1, T::CpMe, "ME");
  {
    ok = true;
    const uint32_t jt_dwords = le32(f.mec, kCommonHeaderBytes + 8, &ok);
    if (!ok || jt_dwords > UINT32_MAX / 4) [[unlikely]] c.fail("MEC");
    else add_common(c, f.mec, 1, T::CpMec, "MEC", uint64_t{jt_dwords} * 4);
  }
  // MES (mes_firmware_header_v1_0): the code and its data, for the scheduler pipe and the KIQ pipe.
  auto mes = [&c](ConstByteView file, T code, T data, const char* name) {
    bool fine = true;
    const uint16_t major = le16(file, kHeaderVersionMajor, &fine);
    const uint32_t code_size = le32(file, kCommonHeaderBytes + 4, &fine), code_offset = le32(file, kCommonHeaderBytes + 8, &fine);
    const uint32_t data_size = le32(file, kCommonHeaderBytes + 16, &fine), data_offset = le32(file, kCommonHeaderBytes + 20, &fine);
    if (!fine || major != 1) [[unlikely]] return c.fail(name);
    c.add(file, code_offset, code_size, code, name);
    c.add(file, data_offset, data_size, data, name);
  };
  mes(f.mes, T::CpMes, T::MesStack, "MES");
  mes(f.mes1, T::CpMesKiq, T::MesKiqStack, "MES KIQ");
  // IMU (imu_firmware_header_v1_0): instruction memory at the common offset, data memory right after it (amdgpu does not use the dram offset field).
  {
    ok = true;
    const uint16_t major = le16(f.imu, kHeaderVersionMajor, &ok);
    const uint32_t base = le32(f.imu, kUcodeOffset, &ok);
    const uint32_t iram = le32(f.imu, kCommonHeaderBytes + 0, &ok), dram = le32(f.imu, kCommonHeaderBytes + 8, &ok);
    if (!ok || major != 1) [[unlikely]] c.fail("IMU");
    c.add(f.imu, base, iram, T::ImuI, "IMU instructions");
    c.add(f.imu, uint64_t{base} + iram, dram, T::ImuD, "IMU data");
  }
  // RLC (rlc_firmware_header_v2_x): v2.0 is the common header and 18 dwords; v2.1 adds 13 dwords of restore lists, v2.2 4 of IRAM/DRAM, v2.3 8 of RLC_P/RLC_V.
  {
    ok = true;
    const uint16_t major = le16(f.rlc, kHeaderVersionMajor, &ok), minor = le16(f.rlc, kHeaderVersionMinor, &ok);
    if (!ok || major != 2) [[unlikely]] {
      c.fail("RLC");
    } else {
      constexpr uint64_t kV21 = kCommonHeaderBytes + 18 * 4, kV22 = kV21 + 13 * 4, kV23 = kV22 + 4 * 4;
      if (minor >= 1) {
        // reg_list_format_direct_reg_list_length, then (version, feature, size, offset) for CNTL, GPM, SRM.
        c.add(f.rlc, le32(f.rlc, kV21 + 16, &ok), le32(f.rlc, kV21 + 12, &ok), T::RlcRestoreListSrmCntl, "RLC restore list control");
        c.add(f.rlc, le32(f.rlc, kV21 + 32, &ok), le32(f.rlc, kV21 + 28, &ok), T::RlcRestoreListGpmMem, "RLC restore list GPM");
        c.add(f.rlc, le32(f.rlc, kV21 + 48, &ok), le32(f.rlc, kV21 + 44, &ok), T::RlcRestoreListSrmMem, "RLC restore list SRM");
      }
      if (minor >= 2) {
        c.add(f.rlc, le32(f.rlc, kV22 + 4, &ok), le32(f.rlc, kV22 + 0, &ok), T::RlcIram, "RLC IRAM");
        c.add(f.rlc, le32(f.rlc, kV22 + 12, &ok), le32(f.rlc, kV22 + 8, &ok), T::RlcDramBoot, "RLC DRAM");
      }
      if (minor >= 3) {
        c.add(f.rlc, le32(f.rlc, kV23 + 12, &ok), le32(f.rlc, kV23 + 8, &ok), T::RlcP, "RLC_P");
        c.add(f.rlc, le32(f.rlc, kV23 + 28, &ok), le32(f.rlc, kV23 + 24, &ok), T::RlcV, "RLC_V");
      }
      if (!ok) [[unlikely]] c.fail("RLC");
      add_common(c, f.rlc, 2, T::RlcG, "RLC_G");
    }
  }
  return c.result();
}

uint64_t amd_gfx11_mes_start(ConstByteView file) {
  bool ok = true;
  const uint16_t major = le16(file, kHeaderVersionMajor, &ok);
  const uint32_t start_lo = le32(file, kCommonHeaderBytes + 24, &ok), start_hi = le32(file, kCommonHeaderBytes + 28, &ok);
  if (!ok || major != 1) [[unlikely]] return 0;
  return uint64_t{start_hi} << 32 | start_lo;
}

}  // namespace hardware
