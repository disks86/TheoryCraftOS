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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xUcode.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xImu.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_navi4x {
namespace {

constexpr uint32_t lo32(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi32(uint64_t v) { return static_cast<uint32_t>(v >> 32); }
constexpr uint64_t align_up(uint64_t v, uint64_t alignment) { return (v + alignment - 1) & ~(alignment - 1); }

// The instruction-cache registers of PFP and ME (identical layouts, 8.3).
struct GfxIcRegs {
  reg::Reg base_lo, base_hi, base_cntl, op_cntl;
  uint32_t cntl_mask, invalidate_complete, prime, primed;
  reg::Reg dc_lo, dc_hi;
};

GfxIcRegs gfx_ic_regs(Rs64Engine engine) {
  if (engine == Rs64Engine::kPfp) {
    return GfxIcRegs{reg::kCpPfpIcBaseLo,
                     reg::kCpPfpIcBaseHi,
                     reg::kCpPfpIcBaseCntl,
                     reg::kCpPfpIcOpCntl,
                     reg::kCpPfpIcBaseCntl_Vmid.mask() | reg::kCpPfpIcBaseCntl_CachePolicy.mask() | reg::kCpPfpIcBaseCntl_ExeDisable.mask(),
                     reg::kCpPfpIcOpCntl_InvalidateCacheComplete.mask(),
                     reg::kCpPfpIcOpCntl_PrimeIcache.mask(),
                     reg::kCpPfpIcOpCntl_IcachePrimed.mask(),
                     reg::kCpGfxRs64DcBase0Lo,
                     reg::kCpGfxRs64DcBase0Hi};
  }
  return GfxIcRegs{reg::kCpMeIcBaseLo,
                   reg::kCpMeIcBaseHi,
                   reg::kCpMeIcBaseCntl,
                   reg::kCpMeIcOpCntl,
                   reg::kCpMeIcBaseCntl_Vmid.mask() | reg::kCpMeIcBaseCntl_CachePolicy.mask() | reg::kCpMeIcBaseCntl_ExeDisable.mask(),
                   reg::kCpMeIcOpCntl_InvalidateCacheComplete.mask(),
                   reg::kCpMeIcOpCntl_PrimeIcache.mask(),
                   reg::kCpMeIcOpCntl_IcachePrimed.mask(),
                   reg::kCpGfxRs64DcBase1Lo,
                   reg::kCpGfxRs64DcBase1Hi};
}

void set_bits(AmdNavi4xMmio& mmio, reg::Reg r, uint32_t bits) { (void)mmio.update(r, bits, bits); }
[[nodiscard]] bool poll_set(AmdNavi4xMmio& mmio, reg::Reg r, uint32_t bits) { return mmio.poll(r, bits, bits, kUcodeCacheTimeoutUs); }

bool has_parts(const Rs64Image& image) { return !image.code.empty() && !image.data.empty(); }

}  // namespace

const char* ucode_status_name(UcodeStatus status) {
  switch (status) {
    case UcodeStatus::kOk: return "ok";
    case UcodeStatus::kNoRoom: return "no room in video memory";
    case UcodeStatus::kTimeout: return "firmware cache time-out";
    case UcodeStatus::kBadImage: return "bad firmware image";
    case UcodeStatus::kBadToc: return "bad autoload table of contents";
    case UcodeStatus::kNotReady: return "not ready";
  }
  return "unknown";
}

// --- VRAM placement ---------------------------------------------------------------------------------------------------------------------

bool write_vram(driver::IRegisterSpace& aperture, uint64_t offset, ConstByteView image, uint64_t bytes) {
  const uint64_t length = aperture.length();
  if (((offset | bytes) & 3) != 0 || offset > length || bytes > length - offset) [[unlikely]] return false;
  const ConstByteView part = image.size() > bytes ? image.first(bytes) : image;
  ByteReader reader(part);
  uint64_t at = 0;
  while (reader.remaining() >= 4) {
    aperture.write32(offset + at, reader.le32());
    at += 4;
  }
  if (reader.remaining() != 0) {   // a last partial dword: the missing bytes are zero
    uint32_t value = 0;
    for (uint32_t shift = 0; reader.remaining() != 0; shift += 8) value |= uint32_t{reader.u8()} << shift;
    aperture.write32(offset + at, value);
    at += 4;
  }
  for (; at < bytes; at += 4) aperture.write32(offset + at, 0);
  return true;
}

UcodeStatus AmdNavi4xFirmwareVram::allocate(UcodeContext& context, uint64_t bytes, uint64_t alignment, Buffer* out) {
  if (count_ >= kMaxBuffers || bytes == 0) [[unlikely]] return UcodeStatus::kNoRoom;
  const Optional<uint64_t> offset = context.vram.allocate(bytes, alignment);
  if (!offset.has_value()) [[unlikely]] return UcodeStatus::kNoRoom;
  const uint64_t length = context.aperture.length();
  if (offset.value() > length || bytes > length - offset.value()) [[unlikely]] {
    (void)context.vram.release(offset.value());   // the CPU cannot write it
    return UcodeStatus::kNoRoom;
  }
  Buffer buffer;
  buffer.offset = offset.value();
  buffer.gpu_address = context.plan.mc_address(buffer.offset);
  buffer.bytes = bytes;
  buffers_[count_++] = buffer;
  *out = buffer;
  return UcodeStatus::kOk;
}

void AmdNavi4xFirmwareVram::release(AmdNavi4xVram& vram) {
  for (uint32_t i = 0; i < count_; ++i) (void)vram.release(buffers_[i].offset);
  count_ = 0;
}

// --- 8.3 register sequences -------------------------------------------------------------------------------------------------------------

UcodeStatus rs64_gfx_program(AmdNavi4xMmio& mmio, GrbmBanks& banks, Rs64Engine engine, uint64_t code, const uint64_t (&data)[2],
                             uint64_t start) {
  if (engine == Rs64Engine::kMec) [[unlikely]] return UcodeStatus::kBadImage;
  const GfxIcRegs r = gfx_ic_regs(engine);
  mmio.write(r.base_lo, lo32(code));
  mmio.write(r.base_hi, hi32(code));
  (void)mmio.update(r.base_cntl, r.cntl_mask, 0);   // VMID 0, CACHE_POLICY 0, EXE_DISABLE 0
  // Programming the base invalidates the instruction cache; wait for that, then prime it.
  if (!poll_set(mmio, r.op_cntl, r.invalidate_complete)) [[unlikely]] return UcodeStatus::kTimeout;
  set_bits(mmio, r.op_cntl, r.prime);
  if (!poll_set(mmio, r.op_cntl, r.primed)) [[unlikely]] return UcodeStatus::kTimeout;
  {
    GrbmBanks::Selection selection(banks, 0, 0, 0, 0);
    for (uint32_t pipe = 0; pipe < 2; ++pipe) {
      selection.reselect(0, pipe, 0, 0);
      mmio.write(r.dc_lo, lo32(data[pipe]));
      mmio.write(r.dc_hi, hi32(data[pipe]));
    }
  }
  (void)mmio.update(reg::kCpGfxRs64DcBaseCntl, reg::kCpGfxRs64DcBaseCntl_Vmid.mask() | reg::kCpGfxRs64DcBaseCntl_CachePolicy.mask(), 0);
  set_bits(mmio, reg::kCpGfxRs64DcOpCntl, reg::kCpGfxRs64DcOpCntl_InvalidateDcache.mask());
  if (!poll_set(mmio, reg::kCpGfxRs64DcOpCntl, reg::kCpGfxRs64DcOpCntl_InvalidateDcacheComplete.mask())) [[unlikely]] {
    return UcodeStatus::kTimeout;
  }
  program_rs64_start(mmio, banks, engine, start);
  return UcodeStatus::kOk;
}

UcodeStatus mec_program(AmdNavi4xMmio& mmio, GrbmBanks& banks, uint64_t code, ArrayView<const uint64_t> data, uint64_t start) {
  const uint64_t pipes = data.size();
  if (pipes == 0 || pipes > kMaxMecPipes) [[unlikely]] return UcodeStatus::kBadImage;
  (void)mmio.update(reg::kCpCpcIcBaseCntl,
                    reg::kCpCpcIcBaseCntl_Vmid.mask() | reg::kCpCpcIcBaseCntl_ExeDisable.mask() | reg::kCpCpcIcBaseCntl_CachePolicy.mask(), 0);
  (void)mmio.update(reg::kCpMecDcBaseCntl, reg::kCpMecDcBaseCntl_Vmid.mask() | reg::kCpMecDcBaseCntl_CachePolicy.mask(), 0);
  {
    GrbmBanks::Selection selection(banks, 1, 0, 0, 0);
    uint32_t pipe = 0;
    for (const uint64_t address : data) {
      selection.reselect(1, pipe++, 0, 0);
      mmio.write(reg::kCpMecMdbaseLo, lo32(address));
      mmio.write(reg::kCpMecMdbaseHi, hi32(address));
      mmio.write(reg::kCpCpcIcBaseLo, lo32(code));
      mmio.write(reg::kCpCpcIcBaseHi, hi32(code));
    }
  }
  set_bits(mmio, reg::kCpMecDcOpCntl, reg::kCpMecDcOpCntl_InvalidateDcache.mask());
  if (!poll_set(mmio, reg::kCpMecDcOpCntl, reg::kCpMecDcOpCntl_InvalidateDcacheComplete.mask())) [[unlikely]] return UcodeStatus::kTimeout;
  set_bits(mmio, reg::kCpCpcIcOpCntl, reg::kCpCpcIcOpCntl_InvalidateCache.mask());
  if (!poll_set(mmio, reg::kCpCpcIcOpCntl, reg::kCpCpcIcOpCntl_InvalidateCacheComplete.mask())) [[unlikely]] return UcodeStatus::kTimeout;
  program_rs64_start(mmio, banks, Rs64Engine::kMec, start, static_cast<uint32_t>(pipes));
  return UcodeStatus::kOk;
}

void mes_halt(AmdNavi4xMmio& mmio) {
  const uint32_t active = reg::kCpMesCntl_MesPipe0Active.mask() | reg::kCpMesCntl_MesPipe1Active.mask();
  const uint32_t set = reg::kCpMesCntl_MesInvalidateIcache.mask() | reg::kCpMesCntl_MesPipe0Reset.mask() |
                       reg::kCpMesCntl_MesPipe1Reset.mask() | reg::kCpMesCntl_MesHalt.mask();
  (void)mmio.update(reg::kCpMesCntl, active | set, set);
}

void mes_program_pipe(AmdNavi4xMmio& mmio, GrbmBanks& banks, uint32_t pipe, uint64_t code, uint64_t data) {
  GrbmBanks::Selection selection(banks, 3, pipe, 0, 0);
  mmio.write(reg::kCpMesIcBaseCntl, 0);
  mmio.write(reg::kCpMesIcBaseLo, lo32(code));
  mmio.write(reg::kCpMesIcBaseHi, hi32(code));
  mmio.write(reg::kCpMesMiboundLo, kMesCodeBound);
  mmio.write(reg::kCpMesMdbaseLo, lo32(data));
  mmio.write(reg::kCpMesMdbaseHi, hi32(data));
  mmio.write(reg::kCpMesMdboundLo, kMesDataBound);
}

void mes_prime_icache(AmdNavi4xMmio& mmio) {
  const uint32_t prime = reg::kCpMesIcOpCntl_PrimeIcache.mask(), invalidate = reg::kCpMesIcOpCntl_InvalidateCache.mask();
  (void)mmio.update(reg::kCpMesIcOpCntl, prime | invalidate, invalidate);
  (void)mmio.update(reg::kCpMesIcOpCntl, prime, prime);
}

reg::Reg sdma_reg(reg::Reg engine0, uint32_t engine) {
  const bool hypervisor = engine0.segment == 1 && engine0.index - 0x5880u <= 0x589Au - 0x5880u;
  const uint32_t stride = hypervisor ? 0x20u : 0x600u;
  return reg::Reg{engine0.block, engine0.segment, engine0.index + stride * engine};
}

void sdma_set_halt(AmdNavi4xMmio& mmio, uint32_t engine, bool halt) {
  (void)mmio.write_field(sdma_reg(reg::kSdma0McuCntl, engine), reg::kSdma0McuCntl_Halt, halt ? 1 : 0);
}

UcodeStatus sdma_program(AmdNavi4xMmio& mmio, uint32_t engine, uint64_t code) {
  if (engine >= kSdmaEngines) [[unlikely]] return UcodeStatus::kBadImage;
  (void)mmio.write_field(sdma_reg(reg::kSdma0IcCntl, engine), reg::kSdma0IcCntl_Gpa, 0);
  mmio.write(sdma_reg(reg::kSdma0IcBaseLo, engine), lo32(code));
  mmio.write(sdma_reg(reg::kSdma0IcBaseHi, engine), hi32(code));
  const reg::Reg op = sdma_reg(reg::kSdma0IcOpCntl, engine), status = sdma_reg(reg::kSdma0StatusReg, engine);
  set_bits(mmio, op, reg::kSdma0IcOpCntl_PrimeIcache.mask());
  const bool ready = driver::IRegisterSpace::poll(mmio.time(), kUcodeCacheTimeoutUs, kPollIntervalUs, [&] {
    return (mmio.read(op) & reg::kSdma0IcOpCntl_IcachePrimed.mask()) != 0 &&
           (mmio.read(status) & reg::kSdma0StatusReg_UcodeInitDone.mask()) != 0;
  });
  return ready ? UcodeStatus::kOk : UcodeStatus::kTimeout;
}

// --- 8.3 direct load ----------------------------------------------------------------------------------------------------------------------

UcodeStatus AmdNavi4xDirectLoad::load_cp(UcodeContext& context, const Rs64Image& pfp, const Rs64Image& me, const Rs64Image& mec,
                                         uint32_t mec_pipes) {
  if (cp_.count() != 0) [[unlikely]] return UcodeStatus::kNotReady;
  if (!has_parts(pfp) || !has_parts(me) || !has_parts(mec) || mec_pipes == 0 || mec_pipes > kMaxMecPipes) [[unlikely]] {
    return UcodeStatus::kBadImage;
  }
  const Rs64Image* images[3] = {&pfp, &me, &mec};
  const uint32_t copies[3] = {2, 2, mec_pipes};
  AmdNavi4xFirmwareVram::Buffer code[3], data[3];
  UcodeStatus status = UcodeStatus::kOk;
  for (uint32_t e = 0; e < 3 && status == UcodeStatus::kOk; ++e) {
    const Rs64Image& image = *images[e];
    const uint64_t stride = align_up(image.data.size(), kUcodeLargeAlignment);
    status = cp_.allocate(context, align_up(image.code.size(), 4), kUcodeLargeAlignment, &code[e]);
    if (status == UcodeStatus::kOk) status = cp_.allocate(context, stride * copies[e], kUcodeLargeAlignment, &data[e]);
    if (status != UcodeStatus::kOk) break;
    bool written = write_vram(context.aperture, code[e].offset, image.code, code[e].bytes);
    for (uint32_t copy = 0; copy < copies[e]; ++copy) {
      written = written && write_vram(context.aperture, data[e].offset + stride * copy, image.data, stride);
    }
    if (!written) [[unlikely]] status = UcodeStatus::kNoRoom;
  }
  if (status != UcodeStatus::kOk) [[unlikely]] {
    cp_.release(context.vram);
    return status;
  }
  hdp_flush(context.mmio, context.hdp);   // the images reach video memory before the engines fetch them
  for (uint32_t e = 0; e < 2 && status == UcodeStatus::kOk; ++e) {
    const uint64_t stride = align_up(images[e]->data.size(), kUcodeLargeAlignment);
    const uint64_t per_pipe[2] = {data[e].gpu_address, data[e].gpu_address + stride};
    status = rs64_gfx_program(context.mmio, context.banks, e == 0 ? Rs64Engine::kPfp : Rs64Engine::kMe, code[e].gpu_address, per_pipe,
                              images[e]->start_address);
  }
  if (status == UcodeStatus::kOk) {
    const uint64_t stride = align_up(mec.data.size(), kUcodeLargeAlignment);
    uint64_t per_pipe[kMaxMecPipes] = {};
    for (uint32_t pipe = 0; pipe < mec_pipes; ++pipe) per_pipe[pipe] = data[2].gpu_address + stride * pipe;
    status = mec_program(context.mmio, context.banks, code[2].gpu_address, ArrayView<const uint64_t>(per_pipe, mec_pipes), mec.start_address);
  }
  if (status != UcodeStatus::kOk) [[unlikely]] cp_.release(context.vram);
  return status;
}

UcodeStatus AmdNavi4xDirectLoad::load_mes(UcodeContext& context, const MesImage& pipe0, const MesImage& pipe1) {
  if (mes_.count() != 0) [[unlikely]] return UcodeStatus::kNotReady;
  const MesImage* images[kMesPipes] = {&pipe0, &pipe1};
  for (const MesImage* image : images) {
    if (image->code.empty() || image->data.empty()) [[unlikely]] return UcodeStatus::kBadImage;
  }
  mes_halt(context.mmio);
  AmdNavi4xFirmwareVram::Buffer code[kMesPipes], data[kMesPipes];
  UcodeStatus status = UcodeStatus::kOk;
  for (uint32_t pipe = 0; pipe < kMesPipes && status == UcodeStatus::kOk; ++pipe) {
    const MesImage& image = *images[pipe];
    status = mes_.allocate(context, align_up(image.code.size(), kGpuPageBytes), kGpuPageBytes, &code[pipe]);
    if (status == UcodeStatus::kOk) {
      status = mes_.allocate(context, align_up(image.data.size(), kUcodeLargeAlignment), kUcodeLargeAlignment, &data[pipe]);
    }
    if (status == UcodeStatus::kOk && (!write_vram(context.aperture, code[pipe].offset, image.code, code[pipe].bytes) ||
                                       !write_vram(context.aperture, data[pipe].offset, image.data, data[pipe].bytes))) [[unlikely]] {
      status = UcodeStatus::kNoRoom;
    }
  }
  if (status != UcodeStatus::kOk) [[unlikely]] {
    mes_.release(context.vram);
    return status;
  }
  hdp_flush(context.mmio, context.hdp);
  for (uint32_t pipe = 0; pipe < kMesPipes; ++pipe) {
    mes_program_pipe(context.mmio, context.banks, pipe, code[pipe].gpu_address, data[pipe].gpu_address);
  }
  mes_prime_icache(context.mmio);
  return UcodeStatus::kOk;
}

UcodeStatus AmdNavi4xDirectLoad::load_sdma(UcodeContext& context, const SdmaImage& sdma) {
  if (sdma_.count() != 0) [[unlikely]] return UcodeStatus::kNotReady;
  if (sdma.code.empty()) [[unlikely]] return UcodeStatus::kBadImage;
  AmdNavi4xFirmwareVram::Buffer code;
  UcodeStatus status = sdma_.allocate(context, align_up(sdma.code.size(), kGpuPageBytes), kGpuPageBytes, &code);
  if (status == UcodeStatus::kOk && !write_vram(context.aperture, code.offset, sdma.code, code.bytes)) [[unlikely]] {
    status = UcodeStatus::kNoRoom;
  }
  if (status != UcodeStatus::kOk) [[unlikely]] {
    sdma_.release(context.vram);
    return status;
  }
  hdp_flush(context.mmio, context.hdp);
  for (uint32_t engine = 0; engine < kSdmaEngines && status == UcodeStatus::kOk; ++engine) {
    sdma_set_halt(context.mmio, engine, true);
    status = sdma_program(context.mmio, engine, code.gpu_address);
  }
  if (status != UcodeStatus::kOk) [[unlikely]] sdma_.release(context.vram);
  return status;
}

void AmdNavi4xDirectLoad::release(AmdNavi4xVram& vram) {
  cp_.release(vram);
  mes_.release(vram);
  sdma_.release(vram);
}

// --- 8.4 backdoor autoload ------------------------------------------------------------------------------------------------------------

UcodeStatus parse_navi4x_toc(ConstByteView file, amd_fw::AutoloadToc* out, ConstByteView* payload) {
  amd_fw::CommonHeader header;
  ConstByteView entries;
  if (amd_fw::parse_common(file, &header, &entries) != HeaderError::None || header.header_major != 1) [[unlikely]] {
    return UcodeStatus::kBadToc;
  }
  amd_fw::AutoloadToc toc;
  if (amd_fw::parse_autoload_toc(entries, amd_fw::AutoloadGc::Gc12, &toc) != amd_fw::LayoutError::None) [[unlikely]] {
    return UcodeStatus::kBadToc;
  }
  const amd_fw::AutoloadEntry& rlc = toc.entries[autoload_id::kRlcGUcode];
  const amd_fw::AutoloadEntry& self = toc.entries[autoload_id::kRlcToc];
  if (!rlc.present || rlc.bytes == 0 || !self.present || self.bytes < 8) [[unlikely]] return UcodeStatus::kBadToc;
  *out = toc;
  *payload = entries;
  return UcodeStatus::kOk;
}

uint64_t autoload_buffer_bytes(const amd_fw::AutoloadToc& toc) {
  uint64_t sum = 0, furthest = 0;
  const uint32_t ids = toc.id_count < amd_fw::kAutoloadMaxIds ? toc.id_count : amd_fw::kAutoloadMaxIds;
  for (uint32_t id = 0; id < ids; ++id) {
    const amd_fw::AutoloadEntry& e = toc.entries[id];
    if (!e.present) continue;
    sum += e.bytes;
    const uint64_t end = uint64_t{e.offset} + e.bytes;
    furthest = end > furthest ? end : furthest;
  }
  uint64_t bytes = sum;
  if (autoload_id::kCpF32Mec2JtG2 < ids) {
    const amd_fw::AutoloadEntry& last = toc.entries[autoload_id::kCpF32Mec2JtG2];
    if (last.present && sum < last.offset) bytes = uint64_t{last.offset} + last.bytes;
  }
  bytes = bytes < amd_fw::kAutoloadGc12MinBytes ? amd_fw::kAutoloadGc12MinBytes : bytes;
  bytes = bytes < furthest ? furthest : bytes;
  return align_up(bytes, kUcodeLargeAlignment);
}

uint32_t autoload_pieces(const AutoloadImages& images, ConstByteView toc_payload, AutoloadPiece (&out)[kMaxAutoloadPieces]) {
  uint32_t n = 0;
  auto add = [&](uint32_t id, ConstByteView bytes) {
    if (bytes.empty() || n >= kMaxAutoloadPieces) return;
    out[n].id = id;
    out[n].bytes = bytes;
    ++n;
  };
  using namespace autoload_id;
  if (images.sdma) add(kSdmaUcodeTh0, images.sdma->code);
  if (images.pfp) {
    add(kRs64Pfp, images.pfp->code);
    add(kRs64PfpP0Stack, images.pfp->data);
    add(kRs64PfpP1Stack, images.pfp->data);
  }
  if (images.me) {
    add(kRs64Me, images.me->code);
    add(kRs64MeP0Stack, images.me->data);
    add(kRs64MeP1Stack, images.me->data);
  }
  if (images.mec) {
    add(kRs64Mec, images.mec->code);
    for (uint32_t pipe = 0; pipe < kMaxMecPipes; ++pipe) add(kRs64MecP0Stack + pipe, images.mec->data);
  }
  if (images.rlc) {
    const RlcImage& rlc = *images.rlc;
    add(kRlcGUcode, rlc.code);
    if (rlc.minor >= 1) {
      add(kRlcgScratch, rlc.save_restore_gpm.bytes);
      add(kRlcSrmAram, rlc.save_restore_srm.bytes);
    }
    if (rlc.minor >= 2) {
      add(kRlx6Ucode, rlc.iram);
      add(kRlx6DramBoot, rlc.dram);
    }
  }
  if (images.mes[0]) {
    add(kRs64MesP0, images.mes[0]->code);
    add(kRs64MesP0Stack, images.mes[0]->data);
  }
  if (images.mes[1]) {
    add(kRs64MesP1, images.mes[1]->code);
    add(kRs64MesP1Stack, images.mes[1]->data);
  }
  add(kRlcToc, toc_payload);
  return n;
}

UcodeStatus AmdNavi4xAutoload::build(UcodeContext& context, ConstByteView toc_file, const AutoloadImages& images) {
  if (built_) [[unlikely]] return UcodeStatus::kNotReady;
  amd_fw::AutoloadToc toc;
  ConstByteView payload;
  UcodeStatus status = parse_navi4x_toc(toc_file, &toc, &payload);
  if (status != UcodeStatus::kOk) [[unlikely]] return status;
  AmdNavi4xFirmwareVram::Buffer buffer;
  status = vram_.allocate(context, autoload_buffer_bytes(toc), kUcodeLargeAlignment, &buffer);
  if (status != UcodeStatus::kOk) [[unlikely]] return status;

  AutoloadPiece pieces[kMaxAutoloadPieces];
  const uint32_t count = autoload_pieces(images, payload, pieces);
  uint32_t copied = 0;
  for (uint32_t i = 0; i < count; ++i) {
    const AutoloadPiece& piece = pieces[i];
    const amd_fw::AutoloadEntry& entry = toc.entries[piece.id];
    if (!entry.present || entry.bytes == 0) continue;   // the TOC gives it no room: nothing of it fits
    const uint64_t at = buffer.offset + entry.offset;
    if (!write_vram(context.aperture, at, piece.bytes, entry.bytes)) [[unlikely]] {
      vram_.release(context.vram);
      return UcodeStatus::kNoRoom;
    }
    if (piece.id == autoload_id::kRlcToc) {
      // The format dword: index size/4 - 2 of the entry (parse_navi4x_toc checked size >= 8).
      context.aperture.write32(at + (uint64_t{entry.bytes} / 4 - 2) * 4, amd_fw::kAutoloadGc12TocMagic);
    }
    ++copied;
  }
  hdp_flush(context.mmio, context.hdp);
  toc_ = toc;
  buffer_ = buffer;
  vram_start_ = context.plan.mc.vram_start;
  copied_ = copied;
  built_ = true;
  return UcodeStatus::kOk;
}

UcodeStatus AmdNavi4xAutoload::program_bootloader(AmdNavi4xMmio& mmio) const {
  if (!built_) [[unlikely]] return UcodeStatus::kNotReady;
  const amd_fw::AutoloadEntry& rlc = toc_.entries[autoload_id::kRlcGUcode];
  if (!program_rlc_bootloader(mmio, buffer_.gpu_address + rlc.offset, vram_start_, rlc.bytes)) [[unlikely]] return UcodeStatus::kBadToc;
  return UcodeStatus::kOk;
}

UcodeStatus AmdNavi4xAutoload::start(AmdNavi4xMmio& mmio, bool dpm, const ImuImage* imu, bool imu_debug_mode) {
  if (!built_) [[unlikely]] return UcodeStatus::kNotReady;
  if (!dpm) {
    backdoor_start_without_dpm(mmio);
    return UcodeStatus::kOk;
  }
  if (imu == nullptr || imu->iram.empty()) [[unlikely]] return UcodeStatus::kBadImage;
  imu_load(mmio, *imu);
  imu_setup(mmio, imu_debug_mode);
  if (!imu_start(mmio)) [[unlikely]] return UcodeStatus::kTimeout;
  disable_gpa_mode(mmio);
  return UcodeStatus::kOk;
}

void AmdNavi4xAutoload::release(AmdNavi4xVram& vram) {
  vram_.release(vram);
  buffer_ = AmdNavi4xFirmwareVram::Buffer();
  copied_ = 0;
  built_ = false;
}

}  // namespace hardware::amd_navi4x
