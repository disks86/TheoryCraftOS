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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconLegacyEngine.hpp"

namespace hardware::nv_falcon {
namespace {

constexpr uint32_t kSwgen0 = 0x40;
constexpr uint32_t kHalt = 0x10;
constexpr uint32_t kImemcBootRomBusy = 1u << 31;   // IMEMC(0) bit 31 while the boot ROM of a v1..3 secret falcon runs (7.6 step 2)
constexpr uint32_t kItfenMethodAndContext = 0x3;

constexpr bool fermi_or_later(uint32_t chipset) { return chipset >= 0x0c0; }

uint32_t word_of(ConstByteView bytes, uint64_t index) {
  uint32_t word = 0;
  for (uint32_t i = 0; i < 4; ++i) {
    uint8_t byte = 0;
    (void)bytes.try_get(index * 4 + i, &byte);
    word |= uint32_t{byte} << (8 * i);
  }
  return word;
}

}  // namespace

// --- Firmware

NvFalconStatus nv_falcon_legacy_read_firmware(driver::IFirmwareSource* source, uint32_t chipset, uint32_t falcon_base, ByteBuffer& code,
                                              ByteBuffer& data, NvFalconLegacyImages* images, FixedString<64>* missing) {
  if (!images) [[unlikely]] return NvFalconStatus::BadArgument;
  FixedString<64> single, data_name, code_name;
  if (!nv_falcon_legacy_firmware_name(chipset, falcon_base, 0, &single) || !nv_falcon_legacy_firmware_name(chipset, falcon_base, 'd', &data_name) ||
      !nv_falcon_legacy_firmware_name(chipset, falcon_base, 'c', &code_name)) [[unlikely]] {
    return NvFalconStatus::BadArgument;
  }
  if (missing) *missing = single;
  if (source == nullptr) return NvFalconStatus::NoFirmware;   // (no file system yet: an ordinary outcome)
  data.clear();
  if (source->read(single.view(), code)) {
    images->self_bootstrap = true;
    return NvFalconStatus::Ok;
  }
  if (!source->read(data_name.view(), data)) {
    if (missing) *missing = data_name;
    return NvFalconStatus::NoFirmware;
  }
  if (!source->read(code_name.view(), code)) {
    if (missing) *missing = code_name;
    data.clear();
    return NvFalconStatus::NoFirmware;
  }
  images->self_bootstrap = false;
  return NvFalconStatus::Ok;
}

// --- Dispatch errors (10)

const char* nv_falcon_dispatch_status_name(NvFalconDispatchStatus status) {
  switch (status) {
    case NvFalconDispatchStatus::IllegalMethod: return "ILLEGAL_MTHD";
    case NvFalconDispatchStatus::InvalidBitfield: return "INVALID_BITFIELD";
    case NvFalconDispatchStatus::InvalidEnum: return "INVALID_ENUM";
    case NvFalconDispatchStatus::Query: return "QUERY";
    case NvFalconDispatchStatus::Unknown: break;
  }
  return "unknown";
}

NvFalconDispatchError nv_falcon_decode_dispatch(NvFalconEngine engine, uint32_t error, uint32_t data, uint32_t curctx) {
  using S = NvFalconDispatchStatus;
  static constexpr S kSec[4] = {S::IllegalMethod, S::InvalidBitfield, S::InvalidEnum, S::Query};
  static constexpr S kCe[4] = {S::Unknown, S::IllegalMethod, S::InvalidEnum, S::InvalidBitfield};
  NvFalconDispatchError out;
  out.raw_status = static_cast<uint16_t>(error & 0xffff);
  out.address = static_cast<uint16_t>(error >> 16);
  out.method = (uint32_t{out.address} & 0x7ffu) << 2;
  out.subchannel = static_cast<uint8_t>((out.address & 0x3800u) >> 11);
  out.data = data;
  out.instance = uint64_t{reg::kCurctx_Inst.take(curctx)} << 12;
  if (out.raw_status < 4) {
    if (engine == NvFalconEngine::Sec) out.status = kSec[out.raw_status];
    if (engine == NvFalconEngine::Ce) out.status = kCe[out.raw_status];
  }
  return out;
}

// --- Bring-up (7.6)

bool NvFalconLegacyEngine::video() const {
  const NvFalconEngine e = falcon_.config().engine;
  return e == NvFalconEngine::Msvld || e == NvFalconEngine::Mspdec || e == NvFalconEngine::Msppp;
}

NvFalconStatus NvFalconLegacyEngine::init() {
  const NvFalconEngine e = falcon_.config().engine;
  if (chip_.generation != NvFalconGeneration::Unsecured || !(video() || e == NvFalconEngine::Sec || e == NvFalconEngine::Ce)) [[unlikely]] {
    return NvFalconStatus::Unsupported;
  }
  initialized_ = loaded_ = started_ = false;
  // 1. Capabilities.
  NvFalconStatus status = falcon_.probe();
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  const NvFalconCapabilities& caps = falcon_.capabilities();
  // 2. A secret falcon below version 4 runs its boot ROM (the crypto scrubber) first; nothing may be loaded until it halts.
  if (caps.secret && caps.version < 4) {
    status = caps.version == 0 ? falcon_.wait(reg::kIrqstat, kHalt, kHalt, kBootRomHaltTimeoutUs, kLongPollUs)
                               : falcon_.wait(reg::kImemc, kImemcBootRomBusy, 0, kBootRomHaltTimeoutUs, kLongPollUs);
    if (status != NvFalconStatus::Ok) [[unlikely]] return status;
    falcon_.clear_interrupts(kHalt);
  }
  // 3. No interrupts until started.
  falcon_.disable_interrupts();
  initialized_ = true;
  return NvFalconStatus::Ok;
}

NvFalconStatus NvFalconLegacyEngine::load_self_bootstrap(uint64_t address) {
  if (!initialized_ || started_) [[unlikely]] return NvFalconStatus::BadArgument;
  if ((address & (kBlockBytes - 1)) != 0 || (address >> 40) != 0) [[unlikely]] return NvFalconStatus::BadArgument;   // DMATRFBASE holds address >> 8
  falcon_.write(kLegacyDmaConfig, fermi_or_later(chip_.chipset) ? kLegacyDmaConfigFermi : kLegacyDmaConfigTesla);
  falcon_.write(reg::kDmatrffboffs, 0);
  falcon_.write(reg::kDmatrfbase, static_cast<uint32_t>(address >> 8));
  falcon_.write(reg::kDmatrfmoffs, 0);
  falcon_.write(reg::kDmatrfcmd, kLegacyBootstrapCommand);   // the image's own bootstrap code fetches the rest
  loaded_ = true;
  return NvFalconStatus::Ok;
}

NvFalconStatus NvFalconLegacyEngine::load(ConstByteView code, ConstByteView data) {
  if (!initialized_ || started_) [[unlikely]] return NvFalconStatus::BadArgument;
  if (code.empty()) [[unlikely]] return NvFalconStatus::BadImage;
  const NvFalconCapabilities& caps = falcon_.capabilities();
  if (code.size() > caps.imem_bytes || data.size() > caps.dmem_bytes) [[unlikely]] return NvFalconStatus::OutOfRange;
  NvFalconStatus status;
  if (caps.version >= 3) {
    status = falcon_.imem_write(0, code, 0, false, 0, false);   // IMEMC = auto-increment, a tag every 64 words, no padding (7.6)
    if (status != NvFalconStatus::Ok) [[unlikely]] return status;
    status = falcon_.dmem_write(0, data);
    if (status != NvFalconStatus::Ok) [[unlikely]] return status;
    status = falcon_.dmem_zero_from(static_cast<uint32_t>((data.size() + 3) & ~uint64_t{3}));
  } else {
    status = falcon_.legacy_upload(true, code);
    if (status != NvFalconStatus::Ok) [[unlikely]] return status;
    status = falcon_.legacy_upload(false, data, caps.dmem_bytes);
  }
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  loaded_ = true;
  return NvFalconStatus::Ok;
}

NvFalconStatus NvFalconLegacyEngine::start() {
  if (!loaded_ || started_) [[unlikely]] return NvFalconStatus::BadArgument;
  // 5.
  falcon_.write(reg::kDmactl, 1);   // require a context
  falcon_.write(reg::kBootvec, 0);
  falcon_.write(reg::kCpuctl, 2);
  falcon_.write(reg::kItfen, kItfenMethodAndContext);
  // 6.
  if (video()) {
    falcon_.enable_interrupts(fermi_or_later(chip_.chipset) ? kLegacyVideoIrqMaskFermi : kLegacyVideoIrqMaskTesla);
    falcon_.set_interrupt_routing(kLegacyVideoIrqDest);
  } else if (falcon_.config().engine == NvFalconEngine::Ce && fermi_or_later(chip_.chipset)) {
    falcon_.write(kLegacyCeInstance, falcon_.config().instance);
  }
  started_ = true;
  return NvFalconStatus::Ok;
}

void NvFalconLegacyEngine::stop() {
  (void)falcon_.mask(reg::kItfen, kItfenMethodAndContext, 0);
  falcon_.disable_interrupts();
  started_ = false;
  loaded_ = false;
}

bool NvFalconLegacyEngine::take_dispatch_error(NvFalconDispatchError* out) {
  const NvFalconEngine e = falcon_.config().engine;
  if (!out || (e != NvFalconEngine::Sec && e != NvFalconEngine::Ce)) [[unlikely]] return false;
  const uint32_t pending = falcon_.read(reg::kIrqstat);
  if (pending == 0xffffffffu || (pending & kSwgen0) == 0) return false;
  *out = nv_falcon_decode_dispatch(e, falcon_.read(reg::kMailbox0), falcon_.read(reg::kMailbox1), falcon_.read(reg::kCurctx));
  falcon_.clear_interrupts(kSwgen0);
  return true;
}

// --- VUC (13.1)

NvFalconStatus nv_falcon_vuc_prepare(NvFalconVucCodec codec, ConstByteView file, ByteView buffer, NvFalconVuc* out) {
  struct CodecRow {
    uint32_t prefix;
    uint8_t last_byte;
  };
  static constexpr CodecRow kCodecs[3] = {{0x2e0, 0xe0}, {0x3ac, 0xac}, {0x370, 0x70}};
  const uint32_t index = static_cast<uint32_t>(codec);
  if (!out || index >= 3 || buffer.size() < kVucBufferBytes) [[unlikely]] return NvFalconStatus::BadArgument;
  if (file.empty() || file.size() >= kVucBufferBytes || (file.size() & (kBlockBytes - 1)) != 0) [[unlikely]] return NvFalconStatus::BadImage;
  const uint64_t words = file.size() / 4;
  const uint32_t final_word = word_of(file, words - 1);
  uint64_t used_words = words;
  while (used_words > 0 && word_of(file, used_words - 1) == final_word) --used_words;
  const uint32_t used = static_cast<uint32_t>(used_words * 4);
  const CodecRow& row = kCodecs[index];
  if ((used & 0xffu) != row.last_byte || used < row.prefix) [[unlikely]] return NvFalconStatus::BadImage;
  ByteView target = buffer.first(kVucBufferBytes);
  target.fill(0);
  (void)target.first(file.size()).copy_from(file);   // (file.size() < kVucBufferBytes)
  out->used_size = used;
  out->size_word = (row.prefix << 16) | (used - row.prefix);
  return NvFalconStatus::Ok;
}

}  // namespace hardware::nv_falcon
