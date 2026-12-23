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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIh.hpp"

namespace hardware::amd_core {

namespace {
constexpr bool power_of_two(uint64_t v) { return v != 0 && (v & (v - 1)) == 0; }
constexpr uint32_t log2_of(uint64_t v) { return static_cast<uint32_t>(63 - __builtin_clzll(v)); }
constexpr uint32_t kMcSpaceBusAddress = 2;
constexpr uint32_t kMcSpaceGpuVa = 4;
constexpr uint32_t kUtcl2Client = 0x0A;          // 14.3 step 7: CLIENT_ID of UTCL2 for the ring 1 redirect
constexpr uint32_t kMsiStormDelay = 3;
constexpr uint32_t kRetryCamSize = 0xF;
constexpr uint32_t kSelfIvTimeout = 8;
constexpr uint32_t kDisableWaitUs = 1000;
constexpr uint32_t kRbSizeMaxLog2 = 21;          // RB_SIZE is 5 bits of log2(dwords); the IH limits rings to 2^21 dwords
}  // namespace

// --- 14.2 ---------------------------------------------------------------------------------------------------------------------------

Optional<IvEntry> decode_iv(ArrayView<const uint32_t> words) {
  if (words.size() < kIvWords) [[unlikely]] return {};
  IvEntry iv;
  const uint32_t w0 = words[0];
  iv.client = static_cast<uint8_t>(w0);
  iv.source = static_cast<uint8_t>(w0 >> 8);
  iv.ring_id = static_cast<uint8_t>(w0 >> 16);
  iv.vmid = static_cast<uint8_t>((w0 >> 24) & 0xF);
  iv.vmid_mmhub = (w0 >> 31) != 0;
  iv.timestamp = uint64_t{words[1]} | uint64_t{words[2] & 0xFFFF} << 32;
  iv.timestamp_source = (words[2] >> 31) != 0;
  iv.pasid = static_cast<uint16_t>(words[3]);
  iv.node = static_cast<uint8_t>(words[3] >> 16);
  for (uint32_t i = 0; i < 4; ++i) iv.data[i] = words[4 + i];
  return iv;
}

// --- 14.4 ---------------------------------------------------------------------------------------------------------------------------

IhClients ih_clients_for(IpVersion osssys) { return osssys.major >= 6 ? IhClients::kSoc21 : IhClients::kSoc15; }

namespace {
// SOC15 SDMA client IDs in engine order. 0x05 is SDMA4 (Arcturus numbering); Sienna Cichlid's SDMA3 also uses 0x05 but that part has
// SDMA 5.2, whose instance 3 the caller tells apart by the IP list (open gap in the status file).
constexpr uint8_t kSoc15SdmaClients[] = {reg::client_soc15::kSdma0, reg::client_soc15::kSdma1, reg::client_soc15::kSdma2,
                                         reg::client_soc15::kSdma3, reg::client_soc15::kSdma4, reg::client_soc15::kSdma5,
                                         reg::client_soc15::kSdma6, reg::client_soc15::kSdma7};
}  // namespace

IrqClass classify_iv(const IvEntry& iv, IhClients clients) {
  const bool soc15 = clients == IhClients::kSoc15;
  const uint8_t ih = soc15 ? reg::client_soc15::kIh : reg::client_soc21::kIh;
  const uint8_t grbm_cp = soc15 ? reg::client_soc15::kGrbmCp : reg::client_soc21::kGrbmCp;
  const uint8_t vmc = soc15 ? reg::client_soc15::kVmc : reg::client_soc21::kVmc;
  const uint8_t utcl2 = soc15 ? reg::client_soc15::kUtcl2 : reg::client_soc21::kUtcl2;
  IrqClass c;
  if (iv.client == grbm_cp) {
    switch (iv.source) {
      case ih_source::kCpEndOfPipe: c.kind = IrqKind::kCpEndOfPipe; break;
      case ih_source::kCpBadOpcode: c.kind = IrqKind::kCpBadOpcode; break;
      case ih_source::kCpPrivilegedRegister: c.kind = IrqKind::kCpPrivilegedRegister; break;
      case ih_source::kCpPrivilegedInstruction: c.kind = IrqKind::kCpPrivilegedInstruction; break;
      case ih_source::kKiqFence: c.kind = IrqKind::kKiqFence; break;
      default: break;
    }
    return c;
  }
  if (iv.client == ih && iv.source == ih_source::kIhSelf) {
    c.kind = IrqKind::kIhSelf;
    return c;
  }
  if ((iv.source == ih_source::kVmFault || iv.source == ih_source::kVmRetryFault) && (iv.client == vmc || iv.client == utcl2 || (soc15 && iv.client == reg::client_soc15::kVmc1))) {
    c.kind = IrqKind::kVmFault;
    c.instance = iv.vmid_mmhub ? 1 : 0;
    return c;
  }
  if (soc15) {
    if (iv.source == ih_source::kSdmaTrapSdma) {
      for (uint8_t i = 0; i < sizeof(kSoc15SdmaClients); ++i) {
        if (kSoc15SdmaClients[i] == iv.client) {
          c.kind = IrqKind::kSdmaTrap;
          c.instance = i;
          break;
        }
      }
    }
    return c;
  }
  if (iv.client == reg::client_soc21::kGfx && iv.source == ih_source::kSdmaTrapGfx) {
    c.kind = IrqKind::kSdmaTrap;
    c.instance = iv.ring_id;
  }
  return c;
}

bool AmdCoreIrqTable::add(uint8_t client, uint8_t source, Handler handler, void* context) {
  if (sealed() || handler == nullptr || count_ >= kMaxHandlers) [[unlikely]] return false;
  for (uint32_t i = 0; i < count_; ++i) {
    if (entries_[i].client == client && entries_[i].source == source) [[unlikely]] return false;
  }
  entries_[count_++] = Entry{client, source, handler, context};
  return true;
}

bool AmdCoreIrqTable::dispatch(const IvEntry& iv) const {
  if (!sealed()) [[unlikely]] return false;
  for (uint32_t i = 0; i < count_; ++i) {
    const Entry& e = entries_[i];
    if (e.client == iv.client && e.source == iv.source) {
      e.handler(e.context, iv);
      return true;
    }
  }
  return false;
}

// --- 9.9 ----------------------------------------------------------------------------------------------------------------------------

VmFault decode_vm_fault(const IvEntry& iv, bool gc12_1, bool retry_cam) {
  VmFault f;
  const uint32_t d1 = iv.data[1];
  f.address = uint64_t{iv.data[0]} << 12;
  if (gc12_1) {
    f.address |= uint64_t{d1 & 0x1FFF} << 44;
    f.read = (d1 & 0x400000) != 0;
    f.write = (d1 & 0x200000) != 0;
    f.execute = (d1 & 0x100000) != 0;
    f.retry = iv.source == 1;
  } else {
    f.address |= uint64_t{d1 & 0xF} << 44;
    f.retry = (d1 & 0x80) != 0;
    f.read = (d1 & 0x40) != 0;
    f.write = (d1 & 0x20) != 0;
    f.execute = (d1 & 0x10) != 0;
  }
  if (retry_cam) {
    f.has_cam_index = true;
    f.cam_index = static_cast<uint16_t>((gc12_1 ? iv.data[3] : iv.data[2]) & 0x3FF);
  }
  f.vmid = iv.vmid;
  f.mmhub = iv.vmid_mmhub;
  f.pasid = iv.pasid;
  return f;
}

uint32_t AmdCoreFaultFilter::slot(uint64_t key) {
  // A multiplicative hash: the top 8 bits of key * 2^64/phi.
  return static_cast<uint32_t>((key * 0x9E3779B97F4A7C15ull) >> 56);
}

bool AmdCoreFaultFilter::seen(uint64_t address, uint16_t pasid, uint64_t timestamp) {
  const uint64_t k = key(address, pasid);
  Entry& e = entries_[slot(k)];
  const bool duplicate = e.used && e.key == k && iv_timestamp_before(timestamp, e.timestamp + kExpiryTicks);
  if (!duplicate) e = Entry{k, timestamp & 0xFFFF'FFFF'FFFFull, true};
  return duplicate;
}

void AmdCoreFaultFilter::remove(uint64_t address, uint16_t pasid) {
  const uint64_t k = key(address, pasid);
  Entry& e = entries_[slot(k)];
  if (e.used && e.key == k) e.used = false;
}

// --- 14.1 / 14.5 ring ---------------------------------------------------------------------------------------------------------------

AmdCoreIhRing::~AmdCoreIhRing() { release_slots(); }

void AmdCoreIhRing::release_slots() {
  if (wptr_slot_ != kNoSlot) wb_.free(wptr_slot_);
  if (rptr_slot_ != kNoSlot) wb_.free(rptr_slot_);
  wptr_slot_ = rptr_slot_ = kNoSlot;
}

IhError AmdCoreIhRing::init(uint32_t ring_bytes) {
  release_slots();
  ready_ = false;
  const uint64_t words = ring_bytes / 4;
  const uint64_t extra = config_.bus_address ? 2 : 0;
  if (config_.index > 2 || ring_bytes < kIvBytes || !power_of_two(ring_bytes) || log2_of(words) > kRbSizeMaxLog2 ||
      memory_.size() < words + extra || (gpu_ & 0xFF) != 0 || (config_.use_doorbell && doorbells_ == nullptr)) [[unlikely]] {
    return IhError::kBadConfig;
  }
  bytes_ = ring_bytes;
  mask_ = ring_bytes - 1;
  if (config_.bus_address) {
    wptr_gpu_ = gpu_ + ring_bytes;
    rptr_gpu_ = gpu_ + ring_bytes + 4;
  } else {
    const Optional<uint32_t> w = wb_.allocate();
    if (!w) [[unlikely]] return IhError::kNoWriteback;
    const Optional<uint32_t> r = wb_.allocate();
    if (!r) [[unlikely]] {
      wb_.free(w.value());
      return IhError::kNoWriteback;
    }
    wptr_slot_ = w.value();
    rptr_slot_ = r.value();
    wptr_gpu_ = wb_.gpu_address(wptr_slot_);
    rptr_gpu_ = wb_.gpu_address(rptr_slot_);
  }
  reset_pointers();
  ready_ = true;
  return IhError::kNone;
}

void AmdCoreIhRing::reset_pointers() {
  __atomic_store_n(&rptr_, 0u, __ATOMIC_RELAXED);
  if (config_.bus_address) {
    if (uint32_t* w = word_at(bytes_)) __atomic_store_n(w, 0u, __ATOMIC_RELAXED);
    if (uint32_t* r = word_at(bytes_ + 4)) __atomic_store_n(r, 0u, __ATOMIC_RELAXED);
  } else if (wptr_slot_ != kNoSlot) {
    wb_.write(wptr_slot_, 0);
    wb_.write(rptr_slot_, 0);
  }
}

void AmdCoreIhRing::set_registers(uint32_t rb_cntl, uint32_t rb_wptr, uint32_t rb_rptr, reg::Field overflow_clear, reg::Field wptr_overflow) {
  reg_cntl_ = rb_cntl;
  reg_wptr_ = rb_wptr;
  reg_rptr_ = rb_rptr;
  overflow_clear_ = overflow_clear;
  wptr_overflow_ = wptr_overflow;
}

uint32_t* AmdCoreIhRing::word_at(uint32_t byte_offset) const {
  const uint64_t index = byte_offset / 4;
  if (index >= memory_.size()) [[unlikely]] return nullptr;
  return &memory_[index];
}

uint32_t AmdCoreIhRing::read_wptr_copy() const {
  if (config_.bus_address) {
    const uint32_t* w = word_at(bytes_);
    return w ? __atomic_load_n(w, __ATOMIC_ACQUIRE) : 0;
  }
  const uint32_t value = wb_.read(wptr_slot_);
  __atomic_thread_fence(__ATOMIC_ACQUIRE);   // the entries are read after the pointer that announced them
  return value;
}

bool AmdCoreIhRing::pending() const {
  if (!ready_) return false;
  return (read_wptr_copy() & mask_ & ~(kIvBytes - 1)) != __atomic_load_n(&rptr_, __ATOMIC_RELAXED);
}

// 14.5: returns the write pointer to use, or 0xFFFFFFFF when a VF must stop and recover.
uint32_t AmdCoreIhRing::check_overflow(uint32_t wptr) {
  if ((wptr & 1) == 0 || reg_wptr_ == kNoRegister) return wptr;
  const uint32_t live = mmio_.read(reg_wptr_);
  if ((live & wptr_overflow_.mask()) == 0) return live;
  if (config_.virtual_function && config_.sriov_runtime) [[unlikely]] {
    __atomic_store_n(&recovery_needed_, true, __ATOMIC_RELEASE);
    return 0xFFFFFFFFu;
  }
  ++overflows_;
  // The oldest entry still intact is the one after the write pointer.
  __atomic_store_n(&rptr_, ((live & mask_ & ~(kIvBytes - 1)) + kIvBytes) & mask_, __ATOMIC_RELAXED);
  if (reg_cntl_ != kNoRegister) {
    mmio_.update(reg_cntl_, overflow_clear_.mask(), overflow_clear_.place(1));
    mmio_.update(reg_cntl_, overflow_clear_.mask(), 0);
  }
  return live;
}

void AmdCoreIhRing::write_rptr() {
  if (config_.bus_address) {
    if (uint32_t* r = word_at(bytes_ + 4)) __atomic_store_n(r, rptr_, __ATOMIC_RELAXED);
  } else {
    wb_.write(rptr_slot_, rptr_);
  }
  ring_write_barrier();
  if (!config_.use_doorbell) {
    mmio_.write(reg_rptr_, rptr_);
    return;
  }
  const uint64_t at = uint64_t{config_.doorbell_slot} * 4;
  doorbells_->write32(at, rptr_);
  if (!config_.virtual_function || reg_rptr_ == kNoRegister) return;
  // 14.5: on a VF the doorbell may be dropped; check the register and write again (re-arm).
  for (uint32_t i = 0; i < kIhVfRptrRetries; ++i) {
    if ((mmio_.read(reg_rptr_) & mask_) == rptr_) return;
    doorbells_->write32(at, rptr_);
  }
}

uint32_t AmdCoreIhRing::process(const AmdCoreIrqTable& table) {
  if (!ready_ || reg_cntl_ == kNoRegister) [[unlikely]] return 0;
  if (__atomic_exchange_n(&busy_, true, __ATOMIC_ACQUIRE)) return 0;   // another caller is processing this ring
  uint32_t handled = 0;
  if (!recovery_needed()) {
    const uint32_t budget = bytes_ / kIvBytes;
    uint32_t wptr = check_overflow(read_wptr_copy());
    while (wptr != 0xFFFFFFFFu) {
      wptr &= mask_ & ~(kIvBytes - 1);
      if (rptr_ == wptr || handled >= budget) break;
      for (uint32_t n = 0; n < kIhEntriesPerPass && rptr_ != wptr && handled < budget; ++n) {
        const Optional<IvEntry> iv = decode_iv(ArrayView<const uint32_t>(memory_.subview(rptr_ / 4, kIvWords)));
        if (iv && !table.dispatch(iv.value())) ++unhandled_;
        __atomic_store_n(&rptr_, (rptr_ + kIvBytes) & mask_, __ATOMIC_RELAXED);
        ++handled;
      }
      write_rptr();
      wptr = check_overflow(read_wptr_copy());
    }
  }
  __atomic_store_n(&busy_, false, __ATOMIC_RELEASE);
  return handled;
}

// --- 14.3 / 14.6 controller ---------------------------------------------------------------------------------------------------------

bool AmdCoreIh::word(reg::Reg r, uint32_t* out) const {
  if (!r.present() || r.segment >= bases_.size()) [[unlikely]] return false;
  const uint32_t base = bases_[r.segment];
  if (r.offset > 0xFFFFFFFFu - base) [[unlikely]] return false;
  *out = base + r.offset;
  return true;
}

void AmdCoreIh::update(reg::Reg r, reg::Field f, uint32_t value) {
  uint32_t w = 0;
  if (f.bits == 0 || !word(r, &w)) return;   // an absent register or field writes nothing (the layout's rule)
  mmio_.update(w, f.mask(), f.place(value));
}

AmdCoreIh::RingRegs AmdCoreIh::ring_regs(uint32_t index) const {
  const reg::IhLayout& l = layout_;
  switch (index) {
    case 0: return RingRegs{l.rb_cntl, l.rb_base, l.rb_base_hi, l.rb_rptr, l.rb_wptr, l.doorbell_rptr};
    case 1: return RingRegs{l.rb_cntl_ring1, l.rb_base_ring1, l.rb_base_hi_ring1, l.rb_rptr_ring1, l.rb_wptr_ring1, l.doorbell_rptr_ring1};
    default: return RingRegs{l.rb_cntl_ring2, l.rb_base_ring2, l.rb_base_hi_ring2, l.rb_rptr_ring2, l.rb_wptr_ring2, l.doorbell_rptr_ring2};
  }
}

IhInitError AmdCoreIh::init(const IhInitConfig& config, IIhPlatform& platform, AmdCoreIhRing* ring0, AmdCoreIhRing* ring1, AmdCoreIhRing* ring2) {
  if (ring0 == nullptr || ring0->bytes() == 0) [[unlikely]] return IhInitError::kNoRing0;
  AmdCoreIhRing* const given[3] = {ring0, ring1, ring2};
  // Every ring must sit at its own index and have its registers in this OSSSYS version; check before touching the device.
  for (uint32_t i = 0; i < 3; ++i) {
    if (given[i] == nullptr) continue;
    if (given[i]->index() != i || given[i]->bytes() == 0) [[unlikely]] return IhInitError::kBadRing;
    const RingRegs r = ring_regs(i);
    uint32_t dummy = 0;
    if (!word(r.cntl, &dummy) || !word(r.base, &dummy) || !word(r.base_hi, &dummy) || !word(r.rptr, &dummy) || !word(r.wptr, &dummy) ||
        (given[i]->uses_doorbell() && !word(r.doorbell, &dummy))) [[unlikely]] {
      return IhInitError::kMissingRegister;
    }
  }
  const reg::IhLayout& l = layout_;
  // Step 1.
  disable();
  // Step 2.
  platform.nbio_interrupt_control();
  // Step 3.
  if (config.direct_firmware_load && ring0->bus_address()) update(l.chicken, l.chicken_mc_space_gpa_enable, 1);
  // Step 4.
  for (uint32_t i = 0; i < 3; ++i) {
    AmdCoreIhRing* ring = given[i];
    if (ring == nullptr) continue;
    const RingRegs r = ring_regs(i);
    uint32_t cntl = 0, base = 0, base_hi = 0, rptr = 0, wptr = 0;
    (void)word(r.cntl, &cntl);
    (void)word(r.base, &base);
    (void)word(r.base_hi, &base_hi);
    (void)word(r.rptr, &rptr);
    (void)word(r.wptr, &wptr);
    mmio_.write(base, static_cast<uint32_t>(ring->gpu_address() >> 8));
    mmio_.write(base_hi, static_cast<uint32_t>(ring->gpu_address() >> 40) & 0xFF);
    const bool bus = ring->bus_address();
    uint32_t value = mmio_.read(cntl);
    auto set = [&value](reg::Field f, uint32_t v) { value = (value & ~f.mask()) | f.place(v); };
    set(l.rb_cntl_mc_space, bus ? kMcSpaceBusAddress : kMcSpaceGpuVa);
    set(l.rb_cntl_wptr_overflow_clear, 1);
    set(l.rb_cntl_wptr_overflow_enable, i == 1 ? 0 : 1);
    set(l.rb_cntl_rb_full_drain_enable, i == 1 ? 1 : 0);
    set(l.rb_cntl_rb_size, log2_of(ring->bytes() / 4));
    set(l.rb_cntl_wptr_writeback_enable, 1);
    set(l.rb_cntl_mc_snoop, 1);
    set(l.rb_cntl_mc_ro, 0);
    set(l.rb_cntl_mc_vmid, 0);
    set(l.rb_cntl_rptr_rearm, (i == 0 && config.msi) ? 1 : 0);
    set(l.rb_cntl_rb_enable, 0);
    set(l.rb_cntl_enable_intr, 0);
    mmio_.write(cntl, value);
    if (i == 0) {
      uint32_t lo = 0, hi = 0;
      if (word(l.rb_wptr_addr_lo, &lo) && word(l.rb_wptr_addr_hi, &hi)) {
        mmio_.write(lo, static_cast<uint32_t>(ring->wptr_address()) & ~3u);
        mmio_.write(hi, static_cast<uint32_t>(ring->wptr_address() >> 32) & 0xFFFF);
      }
    }
    mmio_.write(wptr, 0);
    mmio_.write(rptr, 0);
    ring->reset_pointers();
    uint32_t doorbell = 0;
    if (word(r.doorbell, &doorbell)) {
      const uint32_t v = ring->uses_doorbell() ? (l.doorbell_rptr_offset.place(ring->doorbell_slot()) | l.doorbell_rptr_enable.place(1)) : 0;
      mmio_.write(doorbell, v);
    }
    ring->set_registers(cntl, wptr, rptr, l.rb_cntl_wptr_overflow_clear, l.rb_wptr_rb_overflow);
    rings_[i] = ring;
  }
  // Step 5.
  platform.nbio_ih_doorbell_range(ih_ring_doorbell(config.ih_doorbell, 0), 2);
  // Step 6.
  update(l.storm_client_list_cntl, l.storm_client_list_cntl_client18_is_storm_client, 1);
  update(l.int_flood_cntl, l.int_flood_cntl_flood_cntl_enable, 1);
  update(l.msi_storm_ctrl, l.msi_storm_ctrl_delay, kMsiStormDelay);
  // Step 7.
  if (ring1 != nullptr) {
    uint32_t index = 0, data = 0;
    if (word(l.ring1_client_cfg_index, &index) && word(l.ring1_client_cfg_data, &data)) {
      mmio_.write(index, l.ring1_client_cfg_index_index.place(0));
      mmio_.write(data, l.ring1_client_cfg_data_client_id.place(kUtcl2Client) | l.ring1_client_cfg_data_source_id.place(0) |
                            l.ring1_client_cfg_data_source_id_match_enable.place(1));
    }
  }
  // Step 8.
  if (!platform.enable_bus_mastering()) [[unlikely]] {
    for (AmdCoreIhRing*& r : rings_) r = nullptr;
    return IhInitError::kBusMaster;
  }
  // Step 9.
  if (config.dgpu && config.retry_cam) {
    uint32_t cam = 0;
    if (word(l.doorbell_retry_cam, &cam)) {
      mmio_.write(cam, l.doorbell_retry_cam_offset.place(ih_ring_doorbell(config.ih_doorbell, 2)) | l.doorbell_retry_cam_enable.place(1));
    }
    update(l.retry_int_cam_cntl, l.retry_int_cam_cntl_enable, 1);
    update(l.retry_int_cam_cntl, l.retry_int_cam_cntl_cam_size, kRetryCamSize);
  }
  // Step 10.
  for (uint32_t i = 0; i < 3; ++i) {
    if (rings_[i] == nullptr) continue;
    const reg::Reg cntl = ring_regs(i).cntl;
    update(cntl, l.rb_cntl_wptr_overflow_clear, 0);
    update(cntl, l.rb_cntl_wptr_overflow_clear, 1);
    update(cntl, l.rb_cntl_wptr_overflow_clear, 0);
    update(cntl, l.rb_cntl_rb_enable, 1);
    if (i == 0) update(cntl, l.rb_cntl_enable_intr, 1);
  }
  // Step 11.
  update(l.cntl2, l.cntl2_self_iv_force_wptr_update_timeout, kSelfIvTimeout);
  update(l.cntl2, l.cntl2_self_iv_force_wptr_update_enable, 1);
  if (rings_[1] != nullptr) update(l.rb_cntl_ring1, l.rb_cntl_rb_used_int_threshold, 0);
  enabled_ = true;
  return IhInitError::kNone;
}

void AmdCoreIh::disable() {
  const reg::IhLayout& l = layout_;
  update(l.cntl2, l.cntl2_self_iv_force_wptr_update_enable, 0);
  for (uint32_t i = 0; i < 3; ++i) {
    const reg::Reg cntl = ring_regs(i).cntl;
    uint32_t w = 0;
    if (!word(cntl, &w)) continue;
    uint32_t mask = l.rb_cntl_rb_enable.mask();
    if (i == 0) mask |= l.rb_cntl_enable_intr.mask();
    mmio_.update(w, mask, 0);
  }
  mmio_.time().delay_us(kDisableWaitUs);
  enabled_ = false;
}

uint32_t AmdCoreIh::process_all(const AmdCoreIrqTable& table) {
  uint32_t handled = 0;
  for (AmdCoreIhRing* ring : rings_) {
    if (ring != nullptr) handled += ring->process(table);
  }
  return handled;
}

bool AmdCoreIh::interrupt_routine(void* context) {
  AmdCoreIh* self = static_cast<AmdCoreIh*>(context);
  AmdCoreIhRing* ring0 = self->rings_[0];
  if (ring0 == nullptr || !ring0->pending()) return false;
  if (self->work_ != nullptr) self->work_->signal();
  return true;
}

bool AmdCoreIh::attach(driver::IInterruptLines& lines, uint32_t line, driver::DeferredWork& work) {
  work_ = &work;
  return lines.attach(line, false, true, &interrupt_routine, this, "amdgpu-ih");
}

void AmdCoreIh::detach(driver::IInterruptLines& lines, uint32_t line) { lines.detach(line, &interrupt_routine, this); }

}  // namespace hardware::amd_core
