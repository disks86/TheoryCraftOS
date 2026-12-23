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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xDirectLoad.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xFirmwareFiles.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_navi2x {

namespace gc = reg::gc;
namespace sdma = reg::sdma;

namespace {

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;

// The registers of one instruction-cache engine (Navi1x.md 7.8 table).
struct IcRegisters {
  const reg::Reg& op_cntl;
  const reg::Reg& base_cntl;
  const reg::Reg& base_lo;
  const reg::Reg& base_hi;
  const reg::Reg& ucode_addr;
  const reg::Reg& ucode_data;
};
const IcRegisters& ic_registers(CpEngine engine) {
  static const IcRegisters kPfp{gc::kCpPfpIcOpCntl, gc::kCpPfpIcBaseCntl, gc::kCpPfpIcBaseLo, gc::kCpPfpIcBaseHi, gc::kCpHypPfpUcodeAddr,
                                gc::kCpHypPfpUcodeData};
  static const IcRegisters kCe{gc::kCpCeIcOpCntl, gc::kCpCeIcBaseCntl, gc::kCpCeIcBaseLo, gc::kCpCeIcBaseHi, gc::kCpHypCeUcodeAddr,
                               gc::kCpHypCeUcodeData};
  static const IcRegisters kMe{gc::kCpMeIcOpCntl, gc::kCpMeIcBaseCntl, gc::kCpMeIcBaseLo, gc::kCpMeIcBaseHi, gc::kCpHypMeUcodeAddr,
                               gc::kCpHypMeUcodeData};
  static const IcRegisters kMec{gc::kCpCpcIcOpCntl, gc::kCpCpcIcBaseCntl, gc::kCpCpcIcBaseLo, gc::kCpCpcIcBaseHi, gc::kCpMecMe1UcodeAddr,
                                gc::kCpMecMe1UcodeData};
  switch (engine) {
    case CpEngine::kPfp: return kPfp;
    case CpEngine::kCe: return kCe;
    case CpEngine::kMe: return kMe;
    case CpEngine::kMec: break;
  }
  return kMec;
}

// The four engines share one field layout for the cache registers (KernelRegisters companion); the PFP fields stand for all of them.
static_assert(gc::kCpPfpIcBaseCntl_Vmid.mask() == gc::kCpCpcIcBaseCntl_Vmid.mask() &&
              gc::kCpPfpIcBaseCntl_AddressClamp.mask() == gc::kCpCeIcBaseCntl_AddressClamp.mask() &&
              gc::kCpPfpIcBaseCntl_ExeDisable.mask() == gc::kCpMeIcBaseCntl_ExeDisable.mask() &&
              gc::kCpPfpIcBaseCntl_CachePolicy.mask() == gc::kCpCpcIcBaseCntl_CachePolicy.mask() &&
              gc::kCpPfpIcOpCntl_InvalidateCacheComplete.mask() == gc::kCpCpcIcOpCntl_InvalidateCacheComplete.mask() &&
              gc::kCpPfpIcOpCntl_InvalidateCache.mask() == gc::kCpMeIcOpCntl_InvalidateCache.mask());

bool whole_dwords(ConstByteView bytes) { return !bytes.empty() && (bytes.size() & 3) == 0; }

}  // namespace

const char* direct_load_status_name(DirectLoadStatus status) {
  switch (status) {
    case DirectLoadStatus::kOk: return "ok";
    case DirectLoadStatus::kSmuNotRunning: return "SMU not running";
    case DirectLoadStatus::kBadImage: return "bad image";
    case DirectLoadStatus::kNoMemory: return "out of memory";
    case DirectLoadStatus::kTimeout: return "instruction cache did not invalidate";
    case DirectLoadStatus::kDeviceLost: return "device lost";
    case DirectLoadStatus::kBadArgument: return "bad argument";
  }
  return "unknown";
}

AmdNavi2xDirectLoad::~AmdNavi2xDirectLoad() {
  for (amd_fw::GpuBuffer& b : buffers_) memory_.release(b);
}

void AmdNavi2xDirectLoad::stream(uint32_t data_word, ConstByteView dwords) {
  ByteReader reader(dwords);
  amd_core::AmdCoreMmio& mmio = gfx_.mmio();
  while (reader.remaining() >= 4) mmio.write(data_word, reader.le32());
}

DirectLoadStatus AmdNavi2xDirectLoad::disable_gpa_mode(bool smu_running) {
  if (!smu_running) [[unlikely]] return DirectLoadStatus::kSmuNotRunning;   // the RLC microcode depends on the SMU (Navi1x.md 7.3 step 2)
  gfx_.update(gc::kCpcPspDebug, gc::kCpcPspDebug_GpaOverride.mask(), gc::kCpcPspDebug_GpaOverride.mask());
  gfx_.update(gc::kCpgPspDebug, gc::kCpgPspDebug_GpaOverride.mask(), gc::kCpgPspDebug_GpaOverride.mask());
  return DirectLoadStatus::kOk;
}

DirectLoadStatus AmdNavi2xDirectLoad::load_rlc(ConstByteView microcode, uint32_t version, uint64_t csb_gpu_address, uint32_t csb_bytes,
                                               bool gfxoff_used) {
  if (!whole_dwords(microcode)) [[unlikely]] return DirectLoadStatus::kBadImage;
  if (!gfx_.rlc_program_csb(csb_gpu_address, csb_bytes)) [[unlikely]] return DirectLoadStatus::kBadArgument;   // 1.
  gfx_.rlc_stop();                                                                                                 // 2.
  gfx_.write(gc::kRlcCgcgCglsCtrl, 0);
  gfx_.write(gc::kRlcPgCntl, 0);
  gfx_.write(gc::kRlcGpmUcodeAddr, kRlcGpmLoadAddress);                                                            // 3.
  stream(gfx_.word(gc::kRlcGpmUcodeData), microcode);
  gfx_.write(gc::kRlcGpmUcodeAddr, version);
  (void)gfx_.rlc_program_csb(csb_gpu_address, csb_bytes);   // 4. (the same pointer, accepted above)
  gfx_.rlc_set_spm_vmid();
  gfx_.rlc_start(gfxoff_used);
  return DirectLoadStatus::kOk;
}

DirectLoadStatus AmdNavi2xDirectLoad::load_rlc_file(ConstByteView file, uint64_t csb_gpu_address, uint32_t csb_bytes, bool gfxoff_used) {
  RlcImages rlc;
  amd_fw::CommonHeader header;
  if (parse_rlc_v2(file, &rlc) != amd_fw::HeaderError::None || amd_fw::parse_common(file, &header, nullptr) != amd_fw::HeaderError::None)
      [[unlikely]] {
    return DirectLoadStatus::kBadImage;
  }
  return load_rlc(rlc.g, header.ucode_version, csb_gpu_address, csb_bytes, gfxoff_used);
}

DirectLoadStatus AmdNavi2xDirectLoad::load_cp(CpEngine engine, ConstByteView code, ConstByteView jump_table, uint32_t version) {
  if (!whole_dwords(code) || (jump_table.size() & 3) != 0) [[unlikely]] return DirectLoadStatus::kBadImage;
  const IcRegisters& r = ic_registers(engine);
  amd_fw::GpuBuffer& buffer = buffers_[static_cast<uint32_t>(engine)];
  memory_.release(buffer);
  // 1. The image in a 4 KiB-aligned VRAM buffer.
  const uint64_t bytes = (code.size() + kIcBufferAlignment - 1) & ~uint64_t{kIcBufferAlignment - 1};
  if (!memory_.allocate(bytes, kIcBufferAlignment, amd_fw::Placement::Vram, &buffer)) [[unlikely]] return DirectLoadStatus::kNoMemory;
  if (!buffer.cpu.first(code.size()).copy_from(code)) [[unlikely]] {
    memory_.release(buffer);
    return DirectLoadStatus::kNoMemory;
  }
  memory_.hdp_flush();
  // 2. Invalidate the cache and wait for the completion bit.
  amd_core::AmdCoreMmio& mmio = gfx_.mmio();
  const uint32_t op = gfx_.word(r.op_cntl);
  mmio.update(op, gc::kCpPfpIcOpCntl_InvalidateCache.mask(), gc::kCpPfpIcOpCntl_InvalidateCache.mask());
  const uint32_t complete = gc::kCpPfpIcOpCntl_InvalidateCacheComplete.mask();
  uint32_t last = 0;
  const bool completed = mmio.wait(op, complete, complete, kIcInvalidatePolls, &last);
  if (last == kAllOnes) [[unlikely]] return DirectLoadStatus::kDeviceLost;   // all-ones also has the completion bit: the device is gone
  if (!completed) [[unlikely]] return DirectLoadStatus::kTimeout;
  // 3. VMID 0, cache policy 0, execution allowed, addresses clamped; the other bits as read.
  const uint32_t cntl_mask = gc::kCpPfpIcBaseCntl_Vmid.mask() | gc::kCpPfpIcBaseCntl_CachePolicy.mask() |
                             gc::kCpPfpIcBaseCntl_ExeDisable.mask() | gc::kCpPfpIcBaseCntl_AddressClamp.mask();
  mmio.update(gfx_.word(r.base_cntl), cntl_mask, gc::kCpPfpIcBaseCntl_AddressClamp.mask());
  // 4. The buffer address.
  gfx_.write(r.base_lo, static_cast<uint32_t>(buffer.gpu_address) & 0xFFFFF000u);
  gfx_.write(r.base_hi, static_cast<uint32_t>(buffer.gpu_address >> 32));
  // 5. The jump table through the engine's port, then the version.
  gfx_.write(r.ucode_addr, 0);
  stream(gfx_.word(r.ucode_data), jump_table);
  gfx_.write(r.ucode_addr, version);
  return DirectLoadStatus::kOk;
}

DirectLoadStatus AmdNavi2xDirectLoad::load_cp_file(CpEngine engine, ConstByteView file) {
  amd_fw::GfxV1 gfx;
  if (amd_fw::parse_gfx_v1(file, &gfx) != amd_fw::HeaderError::None) [[unlikely]] return DirectLoadStatus::kBadImage;
  return load_cp(engine, gfx.payload, gfx.jump_table, gfx.header.ucode_version);
}

DirectLoadStatus AmdNavi2xDirectLoad::load_graphics(ConstByteView pfp, ConstByteView ce, ConstByteView me) {
  (void)gfx_.halt_graphics(true);   // halting never waits (only the release polls CP_STAT)
  DirectLoadStatus status = load_cp_file(CpEngine::kPfp, pfp);
  if (status == DirectLoadStatus::kOk) status = load_cp_file(CpEngine::kCe, ce);
  if (status == DirectLoadStatus::kOk) status = load_cp_file(CpEngine::kMe, me);
  return status;
}

DirectLoadStatus AmdNavi2xDirectLoad::load_compute(ConstByteView mec) {
  gfx_.halt_compute(true);
  return load_cp_file(CpEngine::kMec, mec);
}

DirectLoadStatus AmdNavi2xDirectLoad::load_sdma(uint32_t instance, ConstByteView image, uint32_t version) {
  if (!whole_dwords(image)) [[unlikely]] return DirectLoadStatus::kBadImage;
  uint32_t f32 = 0, addr = 0, data = 0;
  if (!sdma_register_word(id_, instance, sdma::kSdma0F32Cntl.index, &f32) ||
      !sdma_hyp_register_word(id_, instance, sdma::kSdma0UcodeAddr.index, &addr) ||
      !sdma_hyp_register_word(id_, instance, sdma::kSdma0UcodeData.index, &data)) [[unlikely]] {
    return DirectLoadStatus::kBadArgument;   // an instance the chip does not have
  }
  amd_core::AmdCoreMmio& mmio = gfx_.mmio();
  mmio.update(f32, sdma::kSdma0F32Cntl_Halt.mask(), sdma::kSdma0F32Cntl_Halt.mask());
  mmio.write(addr, 0);
  stream(data, image);
  mmio.write(addr, version);
  return DirectLoadStatus::kOk;
}

DirectLoadStatus AmdNavi2xDirectLoad::load_sdma_file(uint32_t instance, ConstByteView file) {
  amd_fw::CommonHeader header;
  ConstByteView payload;
  if (amd_fw::parse_common(file, &header, &payload) != amd_fw::HeaderError::None) [[unlikely]] return DirectLoadStatus::kBadImage;
  return load_sdma(instance, payload, header.ucode_version);
}

}  // namespace hardware::amd_navi2x
