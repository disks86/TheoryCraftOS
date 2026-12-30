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

// PDS programs of a PowerVR Rogue core (docs/Hardware/Imagination/PowerVrRogue.md section 11, "PDS programs"; instruction words in
// PowerVrRogue.PdsIsa.md, generated into PvrRoguePdsIsa.hpp; the 64-bit DOUT source words in the pds section of PowerVrRogue.ControlStream.md).
//
// The PDS runs before every USC task: it copies constants, buffer contents and the values the hardware preloads into its PTEMP registers
// (vertex and instance index, workgroup and local IDs) into the USC's common store (shared registers) or unified store (per-instance
// registers), then starts the USC program with DOUTU.
//
//   Encoders     one function per instruction form of the packing table; every operand is checked against its operand class (bank, range,
//                64-bit operands on an even register) and every value against its field. Nothing is written on failure.
//   PdsProgram   code words, the data segment (the CONST registers, loaded from the program's data address), the temporaries it uses, and the
//                named slots of the data segment a caller may rewrite for the next use of the same code (patching).
//   Programs     kick_usc, pixel_event (end of tile), pixel_event_eor, compute, vertex, and the data-upload programs (texture/uniform,
//                descriptor, set_view_index) built on one upload generator.
//
// The data segment is laid out by the builder as it allocates: 64-bit constants on even registers, 32-bit ones packed into the remaining
// registers, in the order the program asks for them. Its size goes to PDS_STATE0 / STATE_PDS_SIZEINFO1 / PDS_BGRND (`data_bytes()`), the
// temporaries to the matching temp-size field (`temp_bytes()`).
//
// Locking: none; programs are plain values.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRoguePdsIsa.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::pvr_rogue {

enum class PdsStatus : uint8_t {
  Ok,
  Invalid,    // an operand outside its class, a value that does not fit its field, an unaligned address
  NoSpace,    // the program needs more code words, constants or temporaries than a PDS program has
};

// A PDS register, counted in 32-bit registers of its bank (a 64-bit operand names the even register of its pair).
struct PdsReg {
  pds_isa::Bank bank = pds_isa::Bank::Const;
  uint16_t index = 0;
};
constexpr PdsReg pds_const(uint16_t index) { return PdsReg{pds_isa::Bank::Const, index}; }
constexpr PdsReg pds_temp(uint16_t index) { return PdsReg{pds_isa::Bank::Temp, index}; }
constexpr PdsReg pds_ptemp(uint16_t index) { return PdsReg{pds_isa::Bank::PTemp, index}; }

// The core's PDS: whether DOUT has the three-source form (DOUT_EXT; the cores of the supported list use the two-source form).
struct PdsTarget {
  bool dout_ext = false;
};

// ---- Instruction encoders ----------------------------------------------------------------------------------------------------------------------
// The encoded code of `reg` in `operand`'s class, or false.
[[nodiscard]] bool pds_operand_code(const pds_isa::Operand& operand, PdsReg reg, uint32_t* code);

[[nodiscard]] PdsStatus pds_encode_add32(PdsReg dst, PdsReg src0, PdsReg src1, bool subtract, bool is_signed, bool cc, uint32_t* word);
[[nodiscard]] PdsStatus pds_encode_add64(PdsReg dst, PdsReg src0, PdsReg src1, bool subtract, bool is_signed, bool cc, uint32_t* word);
// MAD: dst(64) = src0 * src1 + src2 (or - src2 with `subtract`).
[[nodiscard]] PdsStatus pds_encode_mad(PdsReg dst, PdsReg src0, PdsReg src1, PdsReg src2, bool subtract, bool is_signed, bool cc, uint32_t* word);
// SFTLP32 / SFTLP64: dst = (src0 lop src1) shifted by the raw `shift` field.
[[nodiscard]] PdsStatus pds_encode_sftlp32(PdsReg dst, PdsReg src0, PdsReg src1, pds_isa::Lop lop, uint32_t shift, bool im, bool cc, uint32_t* word);
[[nodiscard]] PdsStatus pds_encode_sftlp64(PdsReg dst, PdsReg src0, PdsReg src1, pds_isa::Lop lop, uint32_t shift, bool im, bool cc, uint32_t* word);
[[nodiscard]] PdsStatus pds_encode_cmp(PdsReg src0, PdsReg src1, pds_isa::Cop cop, bool cc, uint32_t* word);
[[nodiscard]] PdsStatus pds_encode_cmpi(PdsReg src0, uint32_t imm16, pds_isa::Cop cop, bool cc, uint32_t* word);
[[nodiscard]] PdsStatus pds_encode_bra(pds_isa::Pred srcc, bool negate, pds_isa::Pred setc, uint32_t address, uint32_t* word);
// LIMM: a temporary = a 16-bit immediate.
[[nodiscard]] PdsStatus pds_encode_limm(PdsReg dst, uint32_t imm16, bool global, bool cc, uint32_t* word);
[[nodiscard]] PdsStatus pds_encode_idiv(PdsReg dst, PdsReg src0, PdsReg src1, bool cc, uint32_t* word);
// LD / ST: src0 is a 64-bit constant holding the LD_LD_SRC0_* / ST_ST_SRC0_* word.
[[nodiscard]] PdsStatus pds_encode_ld(PdsReg src0, bool cc, uint32_t* word);
[[nodiscard]] PdsStatus pds_encode_st(PdsReg src0, bool cc, uint32_t* word);
[[nodiscard]] PdsStatus pds_encode_idf(PdsReg src0, bool cc, uint32_t* word);
[[nodiscard]] PdsStatus pds_encode_aa(PdsReg src0, PdsReg src1, bool cc, uint32_t* word);
[[nodiscard]] PdsStatus pds_encode_pol(PdsReg src0, PdsReg src1, bool cc, uint32_t* word);
[[nodiscard]] PdsStatus pds_encode_stmc(uint32_t somask, bool cc, uint32_t* word);
struct PdsStmFlags {
  bool cc_global_ovf = false, cc_so_ovf = false, cc = false, test = false;
  uint32_t so = 0;   // stream-out buffer 0..3
};
[[nodiscard]] PdsStatus pds_encode_stm(const PdsStmFlags& flags, PdsReg src0, PdsReg src1, PdsReg src2, PdsReg src3, uint32_t* word);
[[nodiscard]] PdsStatus pds_encode_stmp(const PdsStmFlags& flags, PdsReg src0, PdsReg src1, PdsReg src2, uint32_t* word);
enum class PdsSimpleOp : uint8_t { Wdf, Lock, Release, Halt, Nop };
[[nodiscard]] PdsStatus pds_encode_simple(PdsSimpleOp op, bool cc, uint32_t* word);
// DDMAD: a DMA from src2 (64-bit base address) + src0 * src1, controlled by the 64-bit constant src3 (DDMAD_FIELDS_SRC3).
[[nodiscard]] PdsStatus pds_encode_ddmad(PdsReg src0, PdsReg src1, PdsReg src2, PdsReg src3, bool end, bool cc, uint32_t* word);
// DOUT: src0 the 64-bit source, src1 the 32-bit control word (DOUTD, DOUTW; ignored by DOUTU), src2 only in the DOUT_EXT form.
struct PdsDout {
  pds_isa::Dstdout dst = pds_isa::Dstdout::kU;
  PdsReg src0{}, src1{}, src2{};
  bool end = false, cc = false;
};
[[nodiscard]] PdsStatus pds_encode_dout(const PdsTarget& target, const PdsDout& dout, uint32_t* word);

// ---- DOUT source words -------------------------------------------------------------------------------------------------------------------------
// A USC task: the program's offset in the USC code heap (4-byte aligned, below 4 GiB), its temporaries (allocated in blocks of
// kPdsUscTempsAlign), the sample rate and dual-phase execution.
inline constexpr uint32_t kPdsUscTempsAlign = 4;   // DOUT_FIELDS_DOUTU_TEMPS_ALIGNSIZE
struct PdsUscTask {
  uint64_t usc_offset = 0;
  uint32_t temps = 0;
  pds_isa::DoutuSampleRate sample_rate = pds_isa::DoutuSampleRate::kInstance;
  bool dual_phase = false;
};
[[nodiscard]] PdsStatus pds_doutu_word(const PdsUscTask& task, uint64_t* out);

enum class PdsStore : uint8_t { Unified = 0, Common = 1 };
// DOUTW control word: write the 64-bit source (both halves, the lower or the upper) to register `offset` of `store`.
enum class PdsWordPart : uint8_t { Lower = 0, Upper = 1, All64 = 2 };
[[nodiscard]] PdsStatus pds_doutw_control(PdsStore store, uint32_t offset, PdsWordPart part, bool last, uint32_t* out);
// DOUTD source and control words: a DMA of `dwords` dwords from `address` (4-byte aligned, 40-bit) to register `offset` of `store`.
[[nodiscard]] PdsStatus pds_doutd_words(uint64_t address, PdsStore store, uint32_t offset, uint32_t dwords, bool last, uint64_t* src0,
                                        uint32_t* src1);
// DDMAD control word (DDMAD_FIELDS_SRC3): `dwords` per element to register `offset` of `store`.
[[nodiscard]] PdsStatus pds_ddmad_control(PdsStore store, uint32_t offset, uint32_t dwords, bool last, uint64_t* out);
// DOUTI source word (DOUT_FIELDS_DOUTI_SRC0: ISSUE bit 63, DEST 61:54, ISSUE0 28:0 = DOUT_FIELDS_DOUTI_SRC): one iteration the TSP sets up
// for the fragment program, `size` + 1 consecutive F32 values of the TSP vertex from `f32_offset` to coefficient sets `dest` .. `dest + size`
// (four coefficient registers a set). The units of f32_offset and dest are not in the document: the status file's open gap "Graphics device:
// varyings" gives the reading the device uses (f32_offset in 16-bit units of the TSP vertex, dest in coefficient sets).
struct PdsIterator {
  uint32_t dest = 0;                                       // DOUT_FIELDS_DOUTI_DEST, 7:0
  uint32_t f32_offset = 0;                                 // DOUT_FIELDS_DOUTI_F32_OFFSET, 7:0
  pds_isa::DoutiSize size = pds_isa::DoutiSize::k1d;
  pds_isa::DoutiShademodel shademodel = pds_isa::DoutiShademodel::kGouraud;
  bool perspective = false;
  bool point_sprite = false;
  bool depth_bias = false;
};
[[nodiscard]] PdsStatus pds_douti_word(const PdsIterator& iterator, bool last, uint64_t* out);

// ---- Programs ----------------------------------------------------------------------------------------------------------------------------------
inline constexpr uint32_t kPdsMaxCodeWords = 96;
inline constexpr uint32_t kPdsConstRegisters = 128;   // CONST32 0..127
inline constexpr uint32_t kPdsTempRegisters = 32;     // TEMP32 0..31
inline constexpr uint32_t kPdsPtempRegisters = 32;    // PTEMP32 0..31
inline constexpr uint32_t kPdsMaxSlots = 40;     // every patchable value of the largest program (16 attributes or uploads, DOUTU)
inline constexpr uint32_t kPdsSizeUnitBytes = 16;     // PDS data and temp sizes count 16-byte units

// What a slot of the data segment holds, for patching.
enum class PdsSlotKind : uint8_t { DoutuSource, DoutwData, DoutwControl, DoutdSource, DoutdControl, DdmadBase, DdmadControl, Value, DoutiSource };
struct PdsSlot {
  PdsSlotKind kind = PdsSlotKind::Value;
  uint8_t item = 0;      // which entry of the program's input (emit word, upload entry, attribute)
  uint8_t reg = 0;       // CONST register
  bool wide = false;     // 64-bit (reg, reg + 1)
};

struct PdsProgram {
  uint32_t code[kPdsMaxCodeWords] = {};
  uint32_t code_words = 0;
  uint32_t data[kPdsConstRegisters] = {};
  uint32_t data_words = 0;   // CONST registers in use (the data segment's length)
  uint32_t temps = 0;        // TEMP registers in use
  PdsSlot slots[kPdsMaxSlots] = {};
  uint32_t slot_count = 0;

  ArrayView<const uint32_t> code_view() const { return ArrayView<const uint32_t>(code, code_words); }
  ArrayView<const uint32_t> data_view() const { return ArrayView<const uint32_t>(data, data_words); }
  uint32_t code_bytes() const { return code_words * 4; }
  // Sizes as the state words count them: whole 16-byte units, in bytes.
  uint32_t data_bytes() const { return (data_words * 4 + kPdsSizeUnitBytes - 1) / kPdsSizeUnitBytes * kPdsSizeUnitBytes; }
  uint32_t temp_bytes() const { return (temps * 4 + kPdsSizeUnitBytes - 1) / kPdsSizeUnitBytes * kPdsSizeUnitBytes; }
  // The slot of `kind` for input `item`, or nullptr.
  const PdsSlot* find_slot(PdsSlotKind kind, uint32_t item) const;
};

// Rewrites a slot's value in a data segment of this program's layout (a copy of `data_view()` the caller keeps per use).
[[nodiscard]] PdsStatus pds_patch(const PdsProgram& program, PdsSlotKind kind, uint32_t item, uint64_t value, ArrayView<uint32_t> data);

// Builds one program: allocates constants and temporaries and appends instructions. Every call checks its operands; the first failure
// sticks (`status()`), later calls do nothing, and `finish` returns it.
class PvrRoguePdsBuilder {
 public:
  explicit PvrRoguePdsBuilder(const PdsTarget& target, PdsProgram* out);

  [[nodiscard]] bool const32(uint32_t value, PdsReg* reg, PdsSlotKind kind = PdsSlotKind::Value, uint32_t item = 0);
  [[nodiscard]] bool const64(uint64_t value, PdsReg* reg, PdsSlotKind kind = PdsSlotKind::Value, uint32_t item = 0);
  [[nodiscard]] bool temp32(PdsReg* reg);
  [[nodiscard]] bool temp64(PdsReg* reg);
  // Appends `word` when `encoded` is Ok. The word is taken by reference so that `emit(pds_encode_x(..., &word), word)` reads it after the
  // encoder has run (the order in which arguments are evaluated is unspecified).
  void emit(PdsStatus encoded, const uint32_t& word);

  PdsStatus status() const { return status_; }
  const PdsTarget& target() const { return target_; }
  [[nodiscard]] PdsStatus finish();

 private:
  void fail(PdsStatus status);
  [[nodiscard]] bool add_slot(PdsSlotKind kind, uint32_t item, uint32_t reg, bool wide);

  PdsTarget target_;
  PdsProgram* out_;
  uint64_t const_used_[2] = {};   // a bit per CONST register
  PdsStatus status_ = PdsStatus::Ok;
};

// kick_usc: DOUTU of the task, then HALT.
[[nodiscard]] PdsStatus pds_build_kick_usc(const PdsTarget& target, const PdsUscTask& task, PdsProgram* out);

// pixel_event (end of tile): the PBE state words of the tile as DOUTW of 64-bit words to the common store (registers `common_offset`,
// + 2, + 4, ...), then DOUTU of the end-of-tile USC program with the end flag, then HALT. pixel_event_eor: only the DOUTU with the end flag and
// HALT.
inline constexpr uint32_t kPdsMaxEmitWords = 8;
struct PdsPixelEvent {
  uint64_t emit_words[kPdsMaxEmitWords] = {};
  uint32_t emit_count = 3;
  uint32_t common_offset = 0;
  PdsUscTask task;
};
[[nodiscard]] PdsStatus pds_build_pixel_event(const PdsTarget& target, const PdsPixelEvent& event, PdsProgram* out);
[[nodiscard]] PdsStatus pds_build_pixel_event_eor(const PdsTarget& target, const PdsUscTask& task, PdsProgram* out);

// compute: the workgroup IDs and local IDs the CDM preloads (PTEMP WGID_X, WGID_Y, LID_XYZ, WGID_Z), with an optional base workgroup added,
// and the workgroup counts, written to the USC registers the kernel reads them from; then DOUTU and HALT.
inline constexpr uint32_t kPdsNoRegister = 0xFFFFFFFFu;
struct PdsCompute {
  uint32_t workgroup_id_reg = kPdsNoRegister;    // unified store: x, y, z in three consecutive registers
  uint32_t local_id_reg = kPdsNoRegister;        // unified store: the packed LID_XYZ word
  uint32_t workgroup_count_reg = kPdsNoRegister; // common store: x, y, z in three consecutive registers
  uint32_t workgroup_count[3] = {1, 1, 1};
  bool base_workgroup = false;                   // add base_workgroup[] to the IDs
  uint32_t base_workgroup_id[3] = {};
  PdsUscTask task;
};
[[nodiscard]] PdsStatus pds_build_compute(const PdsTarget& target, const PdsCompute& compute, PdsProgram* out);

// Data upload: DMA of buffer contents (DOUTD) and immediate 32- or 64-bit values (DOUTW) to USC registers, the last one marked as the last
// issue; then, when `kick` is given, DOUTU of that task; then HALT.
//   texture/uniform: the shader's uniform and texture-state words (STATE_PDS_TEXUNICODEBASE program);
//   descriptor:      descriptor-set and push-constant buffer addresses and contents;
//   set_view_index:  one 32-bit value, the view index.
enum class PdsUploadKind : uint8_t { Dma, Word32, Word64 };
struct PdsUploadEntry {
  PdsUploadKind kind = PdsUploadKind::Word32;
  PdsStore store = PdsStore::Common;
  uint32_t offset = 0;      // destination register
  uint64_t value = 0;       // Word32 / Word64: the value; Dma: the source address
  uint32_t dwords = 0;      // Dma: the length
};
inline constexpr uint32_t kPdsMaxUploadEntries = 16;
[[nodiscard]] PdsStatus pds_build_data_upload(const PdsTarget& target, ArrayView<const PdsUploadEntry> entries, const PdsUscTask* kick,
                                              PdsProgram* out);
[[nodiscard]] PdsStatus pds_build_set_view_index(const PdsTarget& target, PdsStore store, uint32_t offset, uint32_t view_index,
                                                 PdsProgram* out);

// coefficient loading (STATE_PDS_VARYINGBASE): one DOUTI per iteration (its source word a patchable constant, slot DoutiSource of its
// index), the last one with the ISSUE flag; then HALT. At least one and at most kPdsMaxIterators iterations.
inline constexpr uint32_t kPdsMaxIterators = 32;
[[nodiscard]] PdsStatus pds_build_coefficient_loading(const PdsTarget& target, ArrayView<const PdsIterator> iterators, PdsProgram* out);

// vertex: for each attribute a DDMAD from its buffer address + index * stride (index: the vertex index the VDM preloads, or the instance
// index divided by the divisor, or 0 for a divisor of 0) to the unified-store registers of the attribute; the vertex and instance index
// themselves when the shader reads them; then DOUTU of the vertex shader and HALT.
inline constexpr uint32_t kPdsMaxAttributes = 16;
struct PdsVertexAttribute {
  uint64_t address = 0;       // 40-bit byte address: DDMAD_FIELDS_ADDRESS (39:0) carries no ALIGNSHIFT, so it need not be 4-byte aligned
  uint32_t stride = 0;        // bytes, below 65536
  uint32_t dwords = 1;        // per vertex
  uint32_t reg = 0;           // unified store
  bool per_instance = false;
  uint32_t divisor = 1;       // per instance: index = instance / divisor (0: every instance reads element 0)
};
struct PdsVertex {
  PdsVertexAttribute attributes[kPdsMaxAttributes] = {};
  uint32_t attribute_count = 0;
  uint32_t vertex_id_reg = kPdsNoRegister;     // unified store
  uint32_t instance_id_reg = kPdsNoRegister;   // unified store
  PdsUscTask task;
};
[[nodiscard]] PdsStatus pds_build_vertex(const PdsTarget& target, const PdsVertex& vertex, PdsProgram* out);

}  // namespace hardware::pvr_rogue
