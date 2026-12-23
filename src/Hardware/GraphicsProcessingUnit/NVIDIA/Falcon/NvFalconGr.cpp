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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconGr.hpp"

namespace hardware::nv_falcon {

namespace {

// DMEMC values of the csdata upload (NVC0Fermi.md 8.2): bit 24 auto-increment on write, bit 25 on read.
constexpr uint32_t kDmemcWrite = 0x01000000;
constexpr uint32_t kDmemcRead = 0x02000000;
constexpr uint32_t kCsdataOffsetLimit = 1u << 26;   // the word keeps the offset in bits 25:0

[[nodiscard]] NvFalconStatus read_status(uint32_t value) {
  if (value == 0xffffffffu) [[unlikely]] return NvFalconStatus::DeviceLost;
  if (nv_falcon_priv_error(value)) [[unlikely]] return NvFalconStatus::PrivBlocked;
  return NvFalconStatus::Ok;
}

[[nodiscard]] NvFalconStatus ensure_probed(NvFalcon& falcon) { return falcon.probed() ? NvFalconStatus::Ok : falcon.probe(); }

// Walks the registers of `rows` in order and calls emit(word) for every run (NVC0Fermi.md 8.2 step 3). False for a register the list
// cannot encode, or when more than `max_words` words would come out.
template <class Emit>
[[nodiscard]] NvFalconStatus walk_csdata(ArrayView<const NvFalconCsdataRow> rows, uint32_t base, uint64_t max_words, Emit&& emit) {
  bool open = false;
  uint32_t first = 0, previous = 0, length = 0;
  uint64_t words = 0;
  for (const NvFalconCsdataRow& row : rows) {
    if (row.count == 0) continue;
    const uint64_t last = uint64_t{row.address} + uint64_t{row.count - 1} * row.pitch;
    if (last > 0xffffffffu) [[unlikely]] return NvFalconStatus::BadArgument;
    for (uint32_t i = 0; i < row.count; ++i) {
      const uint32_t address = row.address + i * row.pitch;
      if (address < base || address - base >= kCsdataOffsetLimit) [[unlikely]] return NvFalconStatus::BadArgument;
      if (open && address == previous + 4 && length < kCsdataMaxRun) {
        ++length;
        previous = address;
        continue;
      }
      if (open) {
        if (++words > max_words) [[unlikely]] return NvFalconStatus::OutOfRange;
        emit(((length - 1) << 26) | (first - base));
      }
      open = true;
      first = previous = address;
      length = 1;
    }
  }
  if (!open) [[unlikely]] return NvFalconStatus::BadArgument;
  if (++words > max_words) [[unlikely]] return NvFalconStatus::OutOfRange;
  emit(((length - 1) << 26) | (first - base));
  return NvFalconStatus::Ok;
}

}  // namespace

NvFalconCsdataTarget nv_falcon_csdata_target(NvFalconCsdataKind kind) {
  switch (kind) {
    case NvFalconCsdataKind::Hub: return {NvFalconEngine::Fecs, 0x000, 0x000000};
    case NvFalconCsdataKind::Gpc: return {NvFalconEngine::Gpccs, 0x000, 0x418000};
    case NvFalconCsdataKind::Tpc: return {NvFalconEngine::Gpccs, 0x004, 0x419800};
    case NvFalconCsdataKind::Ppc: return {NvFalconEngine::Gpccs, 0x008, 0x41be00};
  }
  return {NvFalconEngine::Fecs, 0, 0};
}

const char* nv_falcon_fecs_error_name(uint32_t code) {
  switch (code) {
    case 0: return "none";
    case 1: return "BAD_COMMAND";
    case 2: return "CMD_OVERFLOW";
    case 3: return "BAD_FWMTHD";
    default: return "unknown";
  }
}

bool NvFalconGr::supported() const {
  if (chip_.chipset < 0x0c0) return false;
  return chip_.generation != NvFalconGeneration::GspRmOnly && chip_.generation != NvFalconGeneration::Fsp;
}

bool NvFalconGr::writes_unk260() const { return chip_.chipset >= 0x0c0 && chip_.chipset <= 0x0f1; }

// --- Reset

NvFalconStatus NvFalconGr::reset() {
  if (!supported()) [[unlikely]] return NvFalconStatus::Unsupported;
  driver::ITimeSource& time = fecs_.time();
  if (!chip_.ga102_or_later) {
    wr(gr::kFecsReset, 0x70);
    time.delay_us(kGrResetDelayUs);
    (void)fecs_.bar0().update32(gr::kFecsReset, 0x700, 0x700);
    time.delay_us(kGrResetDelayUs);
    return read_status(rd(gr::kFecsReset));
  }
  wr(gr::kFecsReset, 0x10);
  wr(gr::kGpccsResetGa102, 0x20);
  time.delay_us(kGrResetDelayUs);
  wr(gr::kFecsReset, 0x110);
  wr(gr::kGpccsResetGa102, 0xa20);
  time.delay_us(kGrResetDelayUs);
  NvFalconStatus status = read_status(rd(gr::kFecsReset));
  const NvFalconStatus gpccs = read_status(rd(gr::kGpccsResetGa102));
  if (status == NvFalconStatus::Ok) status = gpccs;
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  wr(gr::kGpccsCtlGa102, 0);
  time.delay_us(kGrGpccsResetDelayUs);
  wr(gr::kGpccsCtlGa102, 1);
  return NvFalconStatus::Ok;
}

// --- Loading

NvFalconStatus NvFalconGr::load(NvFalcon& falcon, ConstByteView code, ConstByteView data) {
  NvFalconStatus status = ensure_probed(falcon);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  if (data.size() != 0) {
    status = falcon.dmem_write(0, data);
    if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  }
  return falcon.imem_write(0, code, 0, false);
}

NvFalconStatus NvFalconGr::load_images(const NvFalconGrImages& images, bool all) {
  const bool fecs = images.fecs_code.size() != 0, gpccs = images.gpccs_code.size() != 0;
  // Data without code is a caller's mistake; the built-in firmware needs all four images.
  if ((!fecs && images.fecs_data.size() != 0) || (!gpccs && images.gpccs_data.size() != 0)) [[unlikely]] return NvFalconStatus::BadArgument;
  if (all && (!fecs || !gpccs || images.fecs_data.size() == 0 || images.gpccs_data.size() == 0)) [[unlikely]] return NvFalconStatus::BadArgument;
  if (!fecs && !gpccs) return NvFalconStatus::Ok;
  const bool unk260 = writes_unk260();
  if (unk260) wr(reg::kPmcUnk260, 0);
  NvFalconStatus status = NvFalconStatus::Ok;
  if (fecs) status = load(fecs_, images.fecs_code, images.fecs_data);
  if (status == NvFalconStatus::Ok && gpccs) status = load(gpccs_, images.gpccs_code, images.gpccs_data);
  if (unk260) wr(reg::kPmcUnk260, 1);   // restored even after a failed upload
  return status;
}

// --- Starts

NvFalconStatus NvFalconGr::start_external(const NvFalconGrImages& images, NvFalconGrSizes* sizes) {
  if (!supported()) [[unlikely]] return NvFalconStatus::Unsupported;
  NvFalconStatus status = load_images(images, false);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  wr(gr::kScratch0, 0);
  wr(gr::kGpccsDmactl, 0);
  wr(gr::kFecsDmactl, 0);
  gpccs_.start_cpu();
  fecs_.start_cpu();
  uint32_t last = 0;
  status = wait_scratch(gr::kScratch0, kGrStartTimeoutUs, &last, [](uint32_t v) { return (v & 1u) != 0; });
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  set_watchdog(kGrDefaultWatchdog);
  NvFalconGrSizes result;
  status = query_context_size(&result.context);
  if (status == NvFalconStatus::Ok) status = query_zcull_size(&result.zcull);
  if (status == NvFalconStatus::Ok) status = query_pm_size(&result.pm);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  if (sizes) *sizes = result;
  return NvFalconStatus::Ok;
}

NvFalconStatus NvFalconGr::start_builtin(const NvFalconGrImages& images, ArrayView<const NvFalconCsdataList> lists, uint32_t* context_size) {
  if (!supported() || chip_.generation != NvFalconGeneration::Unsecured) [[unlikely]] return NvFalconStatus::Unsupported;
  NvFalconStatus status = load_images(images, true);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  for (const NvFalconCsdataList& list : lists) {
    status = upload_csdata(list);
    if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  }
  wr(gr::kFecsDmactl, 0);
  wr(gr::kFecsCpuctl, reg::kCpuctl_Startcpu.mask());   // FECS starts the GPCCS units itself
  uint32_t last = 0;
  status = wait_scratch(gr::kScratch0, kGrStartTimeoutUs, &last, [](uint32_t v) { return (v & 0x80000000u) != 0; });
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  const uint32_t size = rd(gr::kScratch1);
  status = read_status(size);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  if (context_size) *context_size = size;
  return NvFalconStatus::Ok;
}

NvFalconStatus NvFalconGr::upload_csdata(const NvFalconCsdataList& list) {
  const NvFalconCsdataTarget target = nv_falcon_csdata_target(list.kind);
  NvFalcon& falcon = target.falcon == NvFalconEngine::Fecs ? fecs_ : gpccs_;
  NvFalconStatus status = ensure_probed(falcon);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  const uint32_t dmem = falcon.capabilities().dmem_bytes;
  // First pass: validate the whole list and count its words, so that nothing is written for a list that cannot be encoded.
  uint64_t words = 0;
  status = walk_csdata(list.rows, target.base, dmem / 4, [&](uint32_t) { ++words; });
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;

  falcon.write(reg::kDmemc, kDmemcRead + target.slot);
  const uint32_t start = falcon.read(reg::kDmemd);
  const uint32_t end = falcon.read(reg::kDmemd);
  status = read_status(start);
  if (status == NvFalconStatus::Ok) status = read_status(end);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  const uint32_t star = start > end ? start : end;
  if ((star & 3) != 0) [[unlikely]] return NvFalconStatus::BadImage;   // the firmware's table does not hold a word address
  if (star > dmem || words > (dmem - star) / 4) [[unlikely]] return NvFalconStatus::OutOfRange;

  falcon.write(reg::kDmemc, kDmemcWrite + star);
  status = walk_csdata(list.rows, target.base, words, [&](uint32_t word) { falcon.write(reg::kDmemd, word); });
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  falcon.write(reg::kDmemc, kDmemcWrite + 4 + target.slot);
  falcon.write(reg::kDmemd, star + static_cast<uint32_t>(words) * 4);   // the new end of the list, just past its last word
  return NvFalconStatus::Ok;
}

// --- Methods

template <class Done>
NvFalconStatus NvFalconGr::wait_scratch(uint32_t reg, uint64_t timeout_us, uint32_t* last, Done&& done) {
  NvFalconStatus status = NvFalconStatus::Timeout;
  const bool ended = driver::IRegisterSpace::poll(fecs_.time(), timeout_us, kLongPollUs, [&] {
    const uint32_t value = rd(reg);
    *last = value;
    if (value == 0xffffffffu) [[unlikely]] {
      status = NvFalconStatus::DeviceLost;
      return true;
    }
    if (done(value)) {
      status = NvFalconStatus::Ok;
      return true;
    }
    const uint32_t intr = rd(gr::kIntrUp);
    if (intr != 0xffffffffu && (intr & gr::kIntrUpError) != 0) [[unlikely]] {
      status = NvFalconStatus::FirmwareError;   // FECS refused the method (BAD_COMMAND, CMD_OVERFLOW): no completion will come
      return true;
    }
    return false;
  });
  if (!ended && nv_falcon_priv_error(*last)) [[unlikely]] return NvFalconStatus::PrivBlocked;
  return status;
}

NvFalconStatus NvFalconGr::bind_pointer(uint32_t instance_word) {
  wr(gr::kScratchClr0, 0x30);
  wr(gr::kFecsMethodData, instance_word);
  wr(gr::kFecsMethodPush, seq::kFecsMethodBindPointer);
  uint32_t last = 0;
  const NvFalconStatus status = wait_scratch(gr::kScratch0, kGrMethodTimeoutUs, &last, [](uint32_t v) { return (v & 0x30u) != 0; });
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  if ((last & 0x20u) != 0) [[unlikely]] return NvFalconStatus::FirmwareError;
  return NvFalconStatus::Ok;
}

NvFalconStatus NvFalconGr::wfi_golden_save(uint32_t instance_word) {
  wr(gr::kScratchClr0, 0x3);
  wr(gr::kFecsMethodData, instance_word);
  wr(gr::kFecsMethodPush, seq::kFecsMethodWfiAndSaveGoldenContext);
  uint32_t last = 0;
  const NvFalconStatus status = wait_scratch(gr::kScratch0, kGrMethodTimeoutUs, &last, [](uint32_t v) { return (v & 0x3u) != 0; });
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  if ((last & 0x2u) != 0) [[unlikely]] return NvFalconStatus::FirmwareError;
  return NvFalconStatus::Ok;
}

NvFalconStatus NvFalconGr::halt_like(uint32_t method) {
  wr(gr::kScratch1, 0xffffffffu);
  wr(gr::kScratch0, 0);
  wr(gr::kFecsMethodData, 0xffffffffu);
  wr(gr::kFecsMethodPush, method);
  uint32_t last = 0;
  // CC_SCRATCH[1] holds the all-ones marker until FECS answers; any other read of all-ones is not possible here, so the device check is
  // made on CC_SCRATCH[0], which was cleared.
  const bool ended = driver::IRegisterSpace::poll(fecs_.time(), kGrMethodTimeoutUs, kLongPollUs, [&] {
    last = rd(gr::kScratch1);
    if (last == 1 || last == 2) return true;
    if (rd(gr::kScratch0) == 0xffffffffu) [[unlikely]] {
      last = 0xffffffffu;
      return true;
    }
    const uint32_t intr = rd(gr::kIntrUp);
    if (intr != 0xffffffffu && (intr & gr::kIntrUpError) != 0) [[unlikely]] {
      last = 3;
      return true;
    }
    return false;
  });
  if (!ended) [[unlikely]] return nv_falcon_priv_error(last) ? NvFalconStatus::PrivBlocked : NvFalconStatus::Timeout;
  if (last == 0xffffffffu) [[unlikely]] return NvFalconStatus::DeviceLost;
  if (last != 1) [[unlikely]] return NvFalconStatus::FirmwareError;
  return NvFalconStatus::Ok;
}

NvFalconStatus NvFalconGr::halt_pipeline() { return halt_like(seq::kFecsMethodHaltPipeline); }
NvFalconStatus NvFalconGr::stop_context_switching() { return halt_like(seq::kFecsMethodStopContextSwitching); }
NvFalconStatus NvFalconGr::start_context_switching() { return halt_like(seq::kFecsMethodStartContextSwitching); }

NvFalconStatus NvFalconGr::query(uint32_t method, uint32_t argument, uint32_t* bytes) {
  wr(gr::kScratch0, 0);
  wr(gr::kFecsMethodData, argument);
  wr(gr::kFecsMethodPush, method);
  uint32_t last = 0;
  const NvFalconStatus status = wait_scratch(gr::kScratch0, kGrMethodTimeoutUs, &last, [](uint32_t v) { return v != 0; });
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  if (nv_falcon_priv_error(last)) [[unlikely]] return NvFalconStatus::PrivBlocked;
  if (bytes) *bytes = last;
  return NvFalconStatus::Ok;
}

NvFalconStatus NvFalconGr::query_context_size(uint32_t* bytes) { return query(seq::kFecsMethodQueryContextImageSize, 0, bytes); }
NvFalconStatus NvFalconGr::query_zcull_size(uint32_t* bytes) { return query(seq::kFecsMethodQueryZcullImageSize, 0, bytes); }
NvFalconStatus NvFalconGr::query_pm_size(uint32_t* bytes) { return query(seq::kFecsMethodQueryPmImageSize, 0, bytes); }
NvFalconStatus NvFalconGr::query_register_list_size(uint32_t* bytes) { return query(seq::kFecsMethodQueryRegisterListSize, 1, bytes); }

void NvFalconGr::set_watchdog(uint32_t timeout) {
  wr(gr::kScratch0, 0);
  wr(gr::kFecsMethodData, timeout);
  wr(gr::kFecsMethodPush, seq::kFecsMethodSetWatchdogTimeout);
}

NvFalconStatus NvFalconGr::register_list(uint32_t method, uint32_t word) {
  wr(gr::kScratch4, word);
  wr(gr::kScratch0, 0);
  wr(gr::kFecsMethodData, 1);
  wr(gr::kFecsMethodPush, method);
  uint32_t last = 0;
  const NvFalconStatus status = wait_scratch(gr::kScratch0, kGrMethodTimeoutUs, &last, [](uint32_t v) { return v != 0; });
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  if (last != 1) [[unlikely]] return nv_falcon_priv_error(last) ? NvFalconStatus::PrivBlocked : NvFalconStatus::FirmwareError;
  return NvFalconStatus::Ok;
}

NvFalconStatus NvFalconGr::bind_register_list(uint32_t instance_word) { return register_list(seq::kFecsMethodBindRegisterListInstance, instance_word); }

NvFalconStatus NvFalconGr::set_register_list_address(uint64_t address) {
  if ((address & 0xff) != 0 || (address >> 8) > 0xffffffffu) [[unlikely]] return NvFalconStatus::BadArgument;
  return register_list(seq::kFecsMethodSetRegisterListVirtualAddress, static_cast<uint32_t>(address >> 8));
}

// --- Errors

NvFalconStatus NvFalconGr::read_error(NvFalconFecsError* out, bool acknowledge) {
  NvFalconFecsError error;
  error.status = rd(gr::kIntrUp);
  if (error.status == 0xffffffffu) [[unlikely]] return NvFalconStatus::DeviceLost;
  if (nv_falcon_priv_error(error.status)) [[unlikely]] return NvFalconStatus::PrivBlocked;
  error.firmware_error = (error.status & gr::kIntrUpError) != 0;
  error.watchdog = (error.status & gr::kIntrUpWatchdog) != 0;
  if (error.firmware_error) {
    error.code = rd(gr::kScratch5);
    if (error.code == static_cast<uint32_t>(NvFalconFecsErrorCode::BadFirmwareMethod)) {
      error.has_method = true;
      error.class_id = rd(gr::kScratch2);
      const uint32_t address = rd(gr::kScratch3);
      error.subchannel = static_cast<uint8_t>((address >> 16) & 7);
      error.method = address & 0x3ffc;   // bits 13:2, a byte offset
      error.data = rd(gr::kScratch4);
    }
  }
  const uint32_t handled = error.status & (gr::kIntrUpError | gr::kIntrUpWatchdog);
  if (acknowledge && handled != 0) wr(gr::kIntrUpAck, handled);
  if (out) *out = error;
  return NvFalconStatus::Ok;
}

}  // namespace hardware::nv_falcon
