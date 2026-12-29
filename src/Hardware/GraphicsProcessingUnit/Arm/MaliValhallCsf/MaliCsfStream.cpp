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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfStream.hpp"

namespace hardware::mali_csf {

namespace {

// The companion's instruction names, in CsOp order.
constexpr const char* kOpNames[] = {
    "NOP", "MOVE48", "MOVE32", "WAIT", "RUN_COMPUTE", "RUN_IDVS", "RUN_IDVS2", "RUN_FRAGMENT", "RUN_FRAGMENT2", "RUN_FULLSCREEN", "FINISH_TILING",
    "FINISH_FRAGMENT", "HEAP_SET", "HEAP_OPERATION", "SET_SB_ENTRY", "SET_STATE_IMM32", "FLUSH_CACHE2", "SYNC_ADD64", "SYNC_SET64", "SYNC_WAIT64",
    "STORE_STATE", "LOAD_MULTIPLE", "STORE_MULTIPLE", "CALL", "JUMP", "REQ_RESOURCE", "ERROR_BARRIER", "BRANCH", "SET_EXCEPTION_HANDLER",
};
static_assert(sizeof(kOpNames) / sizeof(kOpNames[0]) == static_cast<uint32_t>(CsOp::Count));

// CS Set State Type (Commands companion): SB Sel Endpoint 0, SB Sel Other 1.
constexpr uint32_t kStateSbSelEndpoint = 0, kStateSbSelOther = 1;

}  // namespace

const char* cs_op_name(CsOp op) {
  const uint32_t index = static_cast<uint32_t>(op);
  return index < static_cast<uint32_t>(CsOp::Count) ? kOpNames[index] : "?";
}

const char* cs_error_name(CsError error) {
  switch (error) {
    case CsError::None: return "none";
    case CsError::NotReady: return "encoding not resolved";
    case CsError::Missing: return "instruction missing on this architecture";
    case CsError::BadField: return "bad field";
    case CsError::BadRegister: return "bad register";
    case CsError::BadScoreboard: return "bad scoreboard entry";
    case CsError::Full: return "stream full";
  }
  return "unknown";
}

const CsTemplate::Slot* CsTemplate::find(const char* name) const {
  for (uint32_t i = 0; i < field_count; ++i)
    if (cs::text_equal(fields[i].name, name)) return &fields[i];
  return nullptr;
}

bool CsEncoding::resolve(uint32_t arch_major) {
  arch_ = 0;
  if (arch_major < 10 || arch_major > 14) [[unlikely]] return false;
  for (uint32_t i = 0; i < static_cast<uint32_t>(CsOp::Count); ++i) {
    CsTemplate& t = templates_[i];
    t = CsTemplate();
    const int opcode = cs::cs_opcode(kOpNames[i], arch_major);
    if (opcode < 0) continue;
    t.base = cs::kOpcodeField.place(static_cast<uint64_t>(opcode));
    const char* name = kOpNames[i];
    for (const cs::Field& f : cs::kFields) {
      if (arch_major < f.first_arch || arch_major > f.last_arch || !cs::text_equal(f.instruction, name)) continue;
      const cs::Placement placement{f.shift, f.bits};
      if (cs::text_equal(f.name, "Opcode")) continue;
      if (t.field_count >= CsTemplate::kMaxFields) [[unlikely]] return false;
      t.fields[t.field_count++] = {f.name, placement};
      if (f.has_default) t.base |= placement.place(f.default_value);
    }
    t.valid = true;
  }
  arch_ = arch_major;
  return true;
}

const CsTemplate* CsEncoding::instruction(CsOp op) const {
  const uint32_t index = static_cast<uint32_t>(op);
  if (arch_ == 0 || index >= static_cast<uint32_t>(CsOp::Count) || !templates_[index].valid) return nullptr;
  return &templates_[index];
}

CsInstruction& CsInstruction::set(const char* field, uint64_t value) {
  if (template_ == nullptr) return *this;
  const CsTemplate::Slot* slot = template_->find(field);
  if (slot == nullptr || !slot->placement.fits(value)) [[unlikely]] {
    builder_->fail(CsError::BadField);
    return *this;
  }
  word_ = (word_ & ~slot->placement.mask()) | slot->placement.place(value);
  return *this;
}

CsInstruction& CsInstruction::set_signed(const char* field, int64_t value) {
  if (template_ == nullptr) return *this;
  const CsTemplate::Slot* slot = template_->find(field);
  if (slot == nullptr) [[unlikely]] {
    builder_->fail(CsError::BadField);
    return *this;
  }
  const uint32_t bits = slot->placement.bits;
  const int64_t limit = bits >= 64 ? INT64_MAX : int64_t{1} << (bits - 1);
  if (bits < 64 && (value < -limit || value >= limit)) [[unlikely]] {
    builder_->fail(CsError::BadField);
    return *this;
  }
  const uint64_t stored = bits >= 64 ? static_cast<uint64_t>(value) : static_cast<uint64_t>(value) & ((uint64_t{1} << bits) - 1);
  word_ = (word_ & ~slot->placement.mask()) | slot->placement.place(stored);
  return *this;
}

CsBuilder::CsBuilder(const CsEncoding& encoding, ArrayView<uint64_t> words, uint32_t cs_reg_count, uint32_t unpreserved)
    : encoding_(encoding), words_(words) {
  const uint32_t reserved = unpreserved > 4 ? unpreserved : 4;
  usable_ = cs_reg_count > reserved ? cs_reg_count - reserved : 0;
  if (!encoding.ready()) [[unlikely]] fail(CsError::NotReady);
}

CsInstruction CsBuilder::emit(CsOp op) {
  const CsTemplate* t = encoding_.instruction(op);
  if (!encoding_.ready()) [[unlikely]] {
    fail(CsError::NotReady);
    return CsInstruction(this, nullptr, nullptr);
  }
  if (t == nullptr) [[unlikely]] {
    fail(CsError::Missing);
    return CsInstruction(this, nullptr, nullptr);
  }
  if (count_ >= words_.size()) [[unlikely]] {
    fail(CsError::Full);
    return CsInstruction(this, nullptr, nullptr);
  }
  uint64_t* slot = &words_[count_++];
  return CsInstruction(this, t, slot);
}

bool CsBuilder::check_register(uint32_t reg, bool wide) {
  const bool bad = reg >= usable_ || (wide && ((reg & 1) != 0 || reg + 1 >= usable_));
  if (bad) [[unlikely]] {
    fail(CsError::BadRegister);
    return false;
  }
  return true;
}

bool CsBuilder::check_scoreboard(uint32_t wait_mask, uint32_t signal) {
  const uint32_t entries = encoding_.scoreboards();
  const bool bad = (wait_mask >> entries) != 0 || signal >= entries || ((wait_mask >> signal) & 1) != 0;
  if (bad) [[unlikely]] {
    fail(CsError::BadScoreboard);
    return false;
  }
  return true;
}

void CsBuilder::move32(uint32_t reg, uint32_t value) {
  if (!check_register(reg, false)) [[unlikely]] return;
  emit(CsOp::Move32).set("Destination", reg).set("Immediate", value);
}

void CsBuilder::move48(uint32_t reg, uint64_t value) {
  if (!check_register(reg, true)) [[unlikely]] return;
  if ((value >> 48) != 0) [[unlikely]] {
    fail(CsError::BadField);
    return;
  }
  emit(CsOp::Move48).set("Destination", reg).set("Immediate", value);
}

void CsBuilder::move64(uint32_t reg, uint64_t value) {
  if (!check_register(reg, true)) [[unlikely]] return;
  if ((value >> 48) == 0) {
    move48(reg, value);
    return;
  }
  move32(reg, static_cast<uint32_t>(value));
  move32(reg + 1, static_cast<uint32_t>(value >> 32));
}

void CsBuilder::wait(uint32_t mask) {
  if ((mask >> encoding_.scoreboards()) != 0) [[unlikely]] {
    fail(CsError::BadScoreboard);
    return;
  }
  emit(CsOp::Wait).set("Wait Mask", mask);
}

void CsBuilder::select_scoreboards(uint32_t endpoint, uint32_t other) {
  const uint32_t entries = encoding_.scoreboards();
  if (endpoint >= entries || other >= entries) [[unlikely]] {
    fail(CsError::BadScoreboard);
    return;
  }
  if (encoding_.has(CsOp::SetSbEntry) && !encoding_.has(CsOp::SetStateImm32)) {
    emit(CsOp::SetSbEntry).set("Endpoint entry", endpoint).set("Other Entry", other);
    return;
  }
  emit(CsOp::SetStateImm32).set("State", kStateSbSelEndpoint).set("Value", endpoint);
  emit(CsOp::SetStateImm32).set("State", kStateSbSelOther).set("Value", other);
}

void CsBuilder::flush_caches(uint32_t l2, uint32_t lsc, uint32_t other, uint32_t wait_mask, uint32_t signal, uint32_t flush_id_reg) {
  if (!check_scoreboard(wait_mask, signal) || !check_register(flush_id_reg, false)) [[unlikely]] return;
  emit(CsOp::FlushCache2)
      .set("L2 Flush Mode", l2)
      .set("LSC Flush Mode", lsc)
      .set("Other Flush Mode", other)
      .set("Wait Mask", wait_mask)
      .set("Signal slot", signal)
      .set("Latest Flush ID", flush_id_reg);
}

void CsBuilder::load_multiple(uint32_t base, uint32_t mask, uint32_t address_reg, int32_t offset) {
  if (mask == 0 || (mask >> 16) != 0 || !check_register(address_reg, true)) [[unlikely]] {
    fail(CsError::BadRegister);
    return;
  }
  const uint32_t last = base + 31 - static_cast<uint32_t>(__builtin_clz(mask));
  if (!check_register(base, false) || !check_register(last, false)) [[unlikely]] return;
  emit(CsOp::LoadMultiple).set("Base Register", base).set("Mask", mask).set("Address", address_reg).set_signed("Offset", offset);
}

void CsBuilder::store_multiple(uint32_t base, uint32_t mask, uint32_t address_reg, int32_t offset) {
  if (mask == 0 || (mask >> 16) != 0 || !check_register(address_reg, true)) [[unlikely]] {
    fail(CsError::BadRegister);
    return;
  }
  const uint32_t last = base + 31 - static_cast<uint32_t>(__builtin_clz(mask));
  if (!check_register(base, false) || !check_register(last, false)) [[unlikely]] return;
  emit(CsOp::StoreMultiple).set("Base Register", base).set("Mask", mask).set("Address", address_reg).set_signed("Offset", offset);
}

void CsBuilder::heap_set(uint32_t address_reg) {
  if (!check_register(address_reg, true)) [[unlikely]] return;
  emit(CsOp::HeapSet).set("Address", address_reg);
}

void CsBuilder::heap_operation(uint32_t operation, uint32_t wait_mask, uint32_t signal) {
  if (!check_scoreboard(wait_mask, signal)) [[unlikely]] return;
  emit(CsOp::HeapOperation).set("Operation", operation).set("Wait Mask", wait_mask).set("Signal slot", signal);
}

void CsBuilder::sync_add64(uint32_t data_reg, uint32_t address_reg, uint32_t wait_mask, uint32_t signal) {
  if (!check_register(data_reg, true) || !check_register(address_reg, true) || !check_scoreboard(wait_mask, signal)) [[unlikely]] return;
  emit(CsOp::SyncAdd64)
      .set("Error Propagate", 1)
      .set("Scope", 0)
      .set("Data", data_reg)
      .set("Address", address_reg)
      .set("Wait Mask", wait_mask)
      .set("Signal slot", signal);
}

void CsBuilder::sync_set64(uint32_t data_reg, uint32_t address_reg, uint32_t wait_mask, uint32_t signal) {
  if (!check_register(data_reg, true) || !check_register(address_reg, true) || !check_scoreboard(wait_mask, signal)) [[unlikely]] return;
  emit(CsOp::SyncSet64)
      .set("Error Propagate", 1)
      .set("Scope", 0)
      .set("Data", data_reg)
      .set("Address", address_reg)
      .set("Wait Mask", wait_mask)
      .set("Signal slot", signal);
}

void CsBuilder::request_resources(uint32_t bits) {
  if ((bits >> 4) != 0) [[unlikely]] {
    fail(CsError::BadField);
    return;
  }
  emit(CsOp::ReqResource).set("Compute", bits & 1).set("Fragment", (bits >> 1) & 1).set("Tiler", (bits >> 2) & 1).set("IDVS", (bits >> 3) & 1);
}

uint32_t CsBuilder::branch_forward(CsCondition condition, uint32_t reg) {
  if (!check_register(reg, false)) [[unlikely]] return kNoBranch;
  const uint32_t index = count_;
  emit(CsOp::Branch).set("Condition", static_cast<uint32_t>(condition)).set("Value", reg).set_signed("Offset", 0);
  return ok() ? index : kNoBranch;
}

void CsBuilder::bind_branch(uint32_t index) {
  const CsTemplate* t = encoding_.instruction(CsOp::Branch);
  if (index == kNoBranch || t == nullptr || index >= count_) [[unlikely]] {
    fail(CsError::BadField);
    return;
  }
  const CsTemplate::Slot* slot = t->find("Offset");
  const uint32_t distance = count_ - index - 1;
  if (slot == nullptr || distance >= (1u << (slot->placement.bits - 1))) [[unlikely]] {
    fail(CsError::BadField);
    return;
  }
  uint64_t& word = words_[index];
  word = (word & ~slot->placement.mask()) | slot->placement.place(distance);
}

void CsBuilder::set_exception_handler(uint32_t type, uint32_t address_reg, uint32_t length_reg) {
  if (!check_register(address_reg, true) || !check_register(length_reg, false)) [[unlikely]] return;
  if (length_reg == address_reg || length_reg == address_reg + 1) [[unlikely]] {
    fail(CsError::BadRegister);
    return;
  }
  emit(CsOp::SetExceptionHandler).set("Exception Type", type).set("Address", address_reg).set("Length", length_reg);
}

bool CsBuilder::finish() {
  while (ok() && (count_ & 7) != 0) nop();
  return ok();
}

bool fau_register_value(uint64_t address, uint32_t count64, uint64_t* value) {
  if ((address >> 56) != 0 || count64 > 0xFF || (address & 7) != 0) [[unlikely]] return false;
  *value = address | static_cast<uint64_t>(count64) << 56;
  return true;
}

}  // namespace hardware::mali_csf
