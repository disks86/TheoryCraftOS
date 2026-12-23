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

// Pushbuffer headers, host methods and GPFIFO entries of the NvMemFifo unit against sections 10.3, 10.4 and 10.8 of
// docs/Hardware/Nvidia/MemoryAndFifo.md. Expected words are worked out by hand from the field tables; every stream the writer produces is
// decoded again by the reader, and the reader is run on every truncated prefix and every single-bit flip of valid streams.
#include <vector>
#include "FakeNvMemFifoCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPush.hpp"

using namespace hardware::nv_memfifo;

namespace {

using Words = std::vector<uint32_t>;

Words written(const NvMemFifoPushWriter& w) { return Words(w.words().begin(), w.words().end()); }
ArrayView<const uint32_t> view(const Words& words) { return ArrayView<const uint32_t>(words.data(), words.size()); }

std::vector<NvMemFifoPushCommand> decode_all(const NvMemFifoChip& chip, const Words& words, NvMemFifoPushError* error) {
  NvMemFifoPushReader reader(chip, view(words));
  std::vector<NvMemFifoPushCommand> out;
  NvMemFifoPushCommand c;
  while (reader.next(&c)) out.push_back(c);
  *error = reader.error();
  return out;
}

void nv04_headers() {
  const NvMemFifoChip nv04 = nvmftest::chip(0x04);
  const NvMemFifoChip nv17 = nvmftest::chip(0x17);
  const NvMemFifoChip nv25 = nvmftest::chip(0x25);
  CHECK(nvmf_header_format(nv04) == NvMemFifoHeaderFormat::Nv04);
  CHECK(nvmf_nv04_increasing(1, 0x150, 1) == 0x00042150);
  CHECK(nvmf_nv04_non_increasing(2, 0x400, 3) == 0x400c4400);
  CHECK(nvmf_nv04_jump(0x1000) == 0x20001000);
  CHECK(nvmf_nv04_jump_long(0x12345678) == 0x12345679);
  CHECK(nvmf_nv04_call(0x100) == 0x00000102);

  uint32_t buffer[64] = {};
  NvMemFifoPushWriter w(nv04, ArrayView<uint32_t>(buffer));
  const uint32_t one[1] = {7};
  CHECK(w.increasing(1, 0x150, ArrayView<const uint32_t>(one)));
  CHECK(w.nop());
  CHECK(w.jump(0x80));
  CHECK((written(w) == Words{0x00042150, 7, 0, 0x20000080}));
  // Not on NV04: JUMP_LONG, CALL, RETURN, the GF100 forms, subdevice masks, SET_REFERENCE (0x006e+).
  NvMemFifoPushWriter w2(nv04, ArrayView<uint32_t>(buffer));
  CHECK(!w2.jump_long(0x100) && w2.failed());
  CHECK(!w2.nop());                     // refused after a failure
  w2.reset();
  CHECK(!w2.call(0x100));
  w2.reset();
  CHECK(!w2.immediate(0, 0x100, 1));
  w2.reset();
  CHECK(!w2.set_subdevice_mask(1));
  w2.reset();
  CHECK(!w2.set_reference(0, 1));
  w2.reset();
  CHECK(!w2.jump(0x81) && !(w2.reset(), w2.jump(0x20000000)));
  w2.reset();
  CHECK(!w2.increasing(8, 0x100, ArrayView<const uint32_t>(one)));
  w2.reset();
  CHECK(!w2.increasing(0, 0x102, ArrayView<const uint32_t>(one)));
  w2.reset();
  CHECK(!w2.increasing(0, 0x2000, ArrayView<const uint32_t>(one)));
  w2.reset();
  const uint32_t two[2] = {1, 2};
  CHECK(!w2.increasing(0, 0x1ffc, ArrayView<const uint32_t>(two)));    // the run would pass 0x1ffc
  w2.reset();
  CHECK(w2.non_increasing(0, 0x1ffc, ArrayView<const uint32_t>(two)));

  // NV17: JUMP_LONG; NV25: CALL and RETURN.
  NvMemFifoPushWriter w17(nv17, ArrayView<uint32_t>(buffer));
  CHECK(w17.jump_long(0x40000000) && !w17.call(0x40));
  NvMemFifoPushWriter w25(nv25, ArrayView<uint32_t>(buffer));
  CHECK(w25.call(0x4000) && w25.ret() && w25.set_reference(0, 0x55));
  CHECK((written(w25) == Words{0x00004002, 0x00020000, 0x00040050, 0x55}));

  // A run longer than 2047 is split into headers.
  Words data(3000);
  for (size_t i = 0; i < data.size(); ++i) data[i] = static_cast<uint32_t>(i);
  std::vector<uint32_t> big(4000);
  NvMemFifoPushWriter wb(nvmftest::chip(0x30), ArrayView<uint32_t>(big.data(), big.size()));
  CHECK(wb.non_increasing(3, 0x200, view(data)));
  CHECK(wb.size() == 3002);
  CHECK(big[0] == nvmf_nv04_non_increasing(3, 0x200, 2047) && big[2048] == nvmf_nv04_non_increasing(3, 0x200, 953));
  CHECK(big[1] == 0 && big[2049] == 2047);
}

void nv50_headers() {
  const NvMemFifoChip nv50 = nvmftest::chip(0x50);
  CHECK(nvmf_header_format(nv50) == NvMemFifoHeaderFormat::Nv50);
  CHECK(nvmf_nv50_double_header(2, 0x1000) == 0x00035000);
  CHECK(nvmf_subdevice_mask_set(0x3) == 0x00010030);
  Words data(2500, 0xabcd);
  std::vector<uint32_t> big(3000);
  NvMemFifoPushWriter w(nv50, ArrayView<uint32_t>(big.data(), big.size()));
  CHECK(w.non_increasing(2, 0x1000, view(data)));
  CHECK(w.size() == 2502 && big[0] == 0x00035000 && big[1] == 2500);
  CHECK(w.set_subdevice_mask(0xfff));
  CHECK(big[2502] == 0x0001fff0);
  CHECK(!w.store_subdevice_mask(1));
  // Increasing runs are split instead, and may not pass 0x1ffc.
  NvMemFifoPushWriter wi(nv50, ArrayView<uint32_t>(big.data(), big.size()));
  CHECK(!wi.increasing(0, 0x1000, view(data)));
  Words fill(2048, 3);
  wi.reset();
  CHECK(wi.increasing(0, 0, view(fill)) && wi.size() == 2050 && big[0] == nvmf_nv04_increasing(0, 0, 2047) &&
        big[2048] == nvmf_nv04_increasing(0, 0x1ffc, 1));
  NvMemFifoPushWriter w2(nv50, ArrayView<uint32_t>(big.data(), big.size()));
  CHECK(!w2.jump(0));                   // no JUMP in GPFIFO channels
  w2.reset();
  CHECK(!w2.semaphore(0, 0x1000, 1, 2));   // SEMAPHOREA-D from 0x826f
  w2.reset();
  CHECK(w2.dma_semaphore(0, 0xbeef0001, 0xfffc, true, 9));
  CHECK((written(w2) == Words{nvmf_nv04_increasing(0, 0x60, 2), 0xbeef0001, 0xfffc, nvmf_nv04_increasing(0, 0x6c, 1), 9}));
  w2.reset();
  CHECK(!w2.dma_semaphore(0, 1, 0x10000, false, 1));
  // NV17-NV4x take a 12-bit offset.
  NvMemFifoPushWriter w3(nvmftest::chip(0x40), ArrayView<uint32_t>(big.data(), big.size()));
  CHECK(!w3.dma_semaphore(0, 1, 0x1000, false, 1));
  w3.reset();
  CHECK(w3.dma_semaphore(0, 1, 0xffc, false, 1) && big[3] == nvmf_nv04_increasing(0, 0x68, 1));
  w3.reset();
  CHECK(!w3.dma_semaphore(0, 1, 2, false, 1));
}

void gf100_headers() {
  const NvMemFifoChip gf = nvmftest::chip(0xc0);
  CHECK(nvmf_gf100_increasing(0, 0x10, 4) == 0x20040004);
  CHECK(nvmf_gf100_immediate(3, 0x50, 0x1fff) == 0x9fff6014);
  CHECK(nvmf_gf100_increase_once(1, 0x200, 3) == 0xa0032080);
  CHECK(nvmf_gf100_non_increasing(7, 0x3ffc, 1) == 0x6001efff);
  uint32_t buffer[64] = {};
  NvMemFifoPushWriter w(gf, ArrayView<uint32_t>(buffer));
  CHECK(w.method(3, 0x50, 0x1fff));                 // fits the immediate form
  CHECK(w.method(3, 0x50, 0x2000));                 // does not
  const uint32_t three[3] = {1, 2, 3};
  CHECK(w.increase_once(1, 0x200, ArrayView<const uint32_t>(three)));
  CHECK(w.store_subdevice_mask(5) && w.use_subdevice_mask() && w.end_segment());
  CHECK(w.legacy_increasing(1, 0x150, ArrayView<const uint32_t>(three)));
  CHECK((written(w) == Words{0x9fff6014, 0x20016014, 0x2000, 0xa0032080, 1, 2, 3, 0x00020050, 0x00030000, 0xe0000000, 0x000c2150, 1, 2, 3}));
  NvMemFifoPushWriter w2(gf, ArrayView<uint32_t>(buffer));
  CHECK(!w2.immediate(0, 0x100, 0x2000));
  w2.reset();
  CHECK(!w2.ret());
  w2.reset();
  CHECK(!w2.increasing(0, 0x4000, ArrayView<const uint32_t>(three)));
  w2.reset();
  CHECK(!w2.legacy_increasing(0, 0x2000, ArrayView<const uint32_t>(three)));    // the old format reaches 0x1ffc only
  w2.reset();
  CHECK(!w2.increase_once(0, 0x3ffc, ArrayView<const uint32_t>(three)));
  // Capacity: nothing partial is written.
  uint32_t small[3] = {};
  NvMemFifoPushWriter ws(gf, ArrayView<uint32_t>(small));
  CHECK(!ws.increasing(0, 0x100, ArrayView<const uint32_t>(three)) && ws.size() == 0 && ws.failed());
  // An increase-once run over 8191 words continues non-increasing at method + 4.
  Words data(9000, 1);
  std::vector<uint32_t> big(9100);
  NvMemFifoPushWriter wb(gf, ArrayView<uint32_t>(big.data(), big.size()));
  CHECK(wb.increase_once(2, 0x300, view(data)));
  CHECK(big[0] == nvmf_gf100_increase_once(2, 0x300, 8191) && big[8192] == nvmf_gf100_non_increasing(2, 0x304, 809));
}

void host_methods() {
  uint32_t d = 0;
  const NvMemFifoChip g84 = nvmftest::chip(0x84), gf = nvmftest::chip(0xc4), gv = nvmftest::chip(0x140), gb = nvmftest::chip(0x1b0);
  // SEMAPHORED: GF100 release with WFI and 16-byte release = 2; without WFI, 4-byte = 0x01100002; ACQ_GEQ | ACQUIRE_SWITCH = 0x1004.
  CHECK(nvmf_semaphored_value(gf, NvMemFifoSemaphoreOp::Release, false, true, false, &d) && d == 0x00000002);
  CHECK(nvmf_semaphored_value(gf, NvMemFifoSemaphoreOp::Release, false, false, true, &d) && d == 0x01100002);
  CHECK(nvmf_semaphored_value(gf, NvMemFifoSemaphoreOp::AcquireGeq, true, false, false, &d) && d == 0x00001004);
  CHECK(nvmf_semaphored_value(gf, NvMemFifoSemaphoreOp::AcquireAnd, false, false, false, &d) && d == 0x8);
  CHECK(!nvmf_semaphored_value(gf, NvMemFifoSemaphoreOp::Acquire, false, true, false, &d));
  CHECK(!nvmf_semaphored_value(gf, NvMemFifoSemaphoreOp::Release, true, true, false, &d));
  CHECK(nvmf_semaphored_value(g84, NvMemFifoSemaphoreOp::AcquireGeq, false, false, false, &d) && d == 4);
  CHECK(!nvmf_semaphored_value(g84, NvMemFifoSemaphoreOp::AcquireAnd, false, false, false, &d));
  CHECK(!nvmf_semaphored_value(g84, NvMemFifoSemaphoreOp::Release, false, true, false, &d));
  CHECK(!nvmf_semaphored_value(nvmftest::chip(0x50), NvMemFifoSemaphoreOp::Release, false, false, false, &d));
  CHECK(!nvmf_semaphored_value(gb, NvMemFifoSemaphoreOp::Release, false, false, false, &d));
  // SEM_EXECUTE: RELEASE | RELEASE_WFI = 0x00100001; ACQ_CIRC_GEQ | ACQUIRE_SWITCH_TSG = 0x1003; reductions.
  NvMemFifoSemExecute op;
  op.release_wait_for_idle = true;
  CHECK(nvmf_sem_execute_value(gv, op, &d) && d == 0x00100001);
  NvMemFifoSemExecute acq;
  acq.op = NvMemFifoSemExecuteOp::AcquireCircGeq;
  acq.acquire_switch_tsg = true;
  CHECK(nvmf_sem_execute_value(gv, acq, &d) && d == 0x00001003);
  CHECK(!nvmf_sem_execute_value(gb, acq, &d));
  NvMemFifoSemExecute red;
  red.op = NvMemFifoSemExecuteOp::Reduction;
  red.reduction = NvMemFifoReduction::Iadd;
  red.reduction_unsigned = true;
  red.payload_64 = true;
  CHECK(nvmf_sem_execute_value(gv, red, &d) && d == (6u | (1u << 24) | (5u << 27) | (1u << 31)));
  CHECK(!nvmf_sem_execute_value(gb, red, &d));
  CHECK(!nvmf_sem_execute_value(gf, op, &d));
  NvMemFifoSemExecute bad = op;
  bad.reduction_unsigned = true;
  CHECK(!nvmf_sem_execute_value(gv, bad, &d));
  op.payload_64 = true;
  CHECK(nvmf_sem_execute_value(gb, op, &d) && d == 0x01100001);

  uint32_t buffer[64] = {};
  NvMemFifoPushWriter w(gf, ArrayView<uint32_t>(buffer));
  CHECK(w.semaphore(0, 0x12345678ac, 0x77, 2));
  CHECK((written(w) == Words{0x20040004, 0x12, 0x345678ac, 0x77, 2}));
  w.reset();
  CHECK(!w.semaphore(0, 0x10000000000ull, 1, 2) && (w.reset(), !w.semaphore(0, 0x1002, 1, 2)));
  w.reset();
  CHECK(w.non_stall_interrupt(0) && w.fb_flush(0) && w.yield(0, 3) && w.set_object(1, 0x9097));
  CHECK((written(w) == Words{0x20010008, 0, 0x20010009, 0, 0x20010020, 3, 0x20012000, 0x9097}));
  w.reset();
  CHECK(!w.wait_for_idle(0, true));
  w.reset();
  CHECK(!w.clear_faulted(0, 1, false));
  w.reset();
  CHECK(!w.sem_execute(0, 0x1000, 1, 0x00100001));
  // MEM_OP before Volta: A = (PDB >> 12) << 2 | target << 30, B = 9 << 27 (one PDB).
  NvMemFifoMemOpInvalidate inv;
  inv.all_pdbs = false;
  inv.pdb_address = 0x123456000;
  inv.pdb_aperture = 2;
  w.reset();
  CHECK(w.mem_op_invalidate(0, inv));
  CHECK((written(w) == Words{0x2002000a, 0x8048d158, 0x48000000}));
  w.reset();
  CHECK(w.mem_op_membar(0, true) && (written(w) == Words{0x2002000a, 0, 0x28000000}));
  w.reset();
  CHECK(!w.mem_op_membar(0, false));
  inv.replay = 1;
  w.reset();
  CHECK(!w.mem_op_invalidate(0, inv));

  // Volta: MEM_OP A-D, SEM_EXECUTE, WFI, CLEAR_FAULTED.
  NvMemFifoPushWriter v(gv, ArrayView<uint32_t>(buffer));
  inv.replay = 0;
  inv.pdb_aperture = 0;
  CHECK(v.mem_op_invalidate(0, inv));
  CHECK((written(v) == Words{0x2004000a, 0, 0, 0x23456000, 0x48000001}));
  v.reset();
  NvMemFifoMemOpInvalidate all;
  all.replay = 1;
  all.ack_type = 1;
  all.page_table_level = 1;
  all.sysmembar = true;
  CHECK(v.mem_op_invalidate(0, all));
  CHECK((written(v) == Words{0x2004000a, 0x800, 0, 0x1 | (1u << 2) | (1u << 5) | (1u << 7), 0x48000000}));
  v.reset();
  CHECK(v.mem_op_membar(0, false) && (written(v) == Words{0x2004000a, 0, 0, 1, 0x28000000}));
  v.reset();
  CHECK(v.sem_execute(0, 0xff12345678, 5, 0x00100001));
  CHECK((written(v) == Words{0x20050017, 0x12345678, 0xff, 5, 0, 0x00100001}));
  v.reset();
  CHECK(!v.sem_execute(0, 0x1000, 0x100000000ull, 0x00100001));      // 64-bit payload without PAYLOAD_SIZE
  v.reset();
  CHECK(!v.sem_execute(0, uint64_t{1} << 40, 5, 1));
  v.reset();
  CHECK(v.wait_for_idle(0, true) && v.clear_faulted(0, 0x00030012, true));
  CHECK((written(v) == Words{0x2001001e, 1, 0x20010021, 0x80030012}));
  v.reset();
  CHECK(!v.dma_semaphore(0, 1, 4, true, 1));
  // GH100: SEM_ADDR_HI is 25 bits.
  NvMemFifoPushWriter h(nvmftest::chip(0x180), ArrayView<uint32_t>(buffer));
  CHECK(h.sem_execute(0, uint64_t{1} << 50, 1, 1) && buffer[2] == (1u << 18));
  // Blackwell: no FB_FLUSH, no SEMAPHOREA-D.
  NvMemFifoPushWriter b(gb, ArrayView<uint32_t>(buffer));
  CHECK(!b.fb_flush(0) && (b.reset(), !b.semaphore(0, 0x1000, 1, 2)));
  b.reset();
  CHECK(b.non_stall_interrupt(0));
}

// Decodes what the writer wrote and checks the commands.
void round_trip() {
  const NvMemFifoChip gf = nvmftest::chip(0xe4);
  uint32_t buffer[64] = {};
  NvMemFifoPushWriter w(gf, ArrayView<uint32_t>(buffer));
  const uint32_t three[3] = {10, 11, 12};
  CHECK(w.increasing(1, 0x100, ArrayView<const uint32_t>(three)) && w.non_increasing(2, 0x200, ArrayView<const uint32_t>(three)) &&
        w.immediate(3, 0x300, 0x55) && w.increase_once(4, 0x400, ArrayView<const uint32_t>(three)) && w.set_subdevice_mask(9) &&
        w.legacy_non_increasing(5, 0x500, ArrayView<const uint32_t>(three)) && w.end_segment() && w.nop());
  NvMemFifoPushError error;
  const Words gw = written(w);
  const std::vector<NvMemFifoPushCommand> c = decode_all(gf, gw, &error);
  CHECK(error == NvMemFifoPushError::None);
  CHECK(c.size() == 7);      // the NOP after END_PB_SEGMENT is not decoded
  if (c.size() == 7) {
    CHECK(c[0].kind == NvMemFifoPushKind::Increasing && c[0].subchannel == 1 && c[0].method == 0x100 && c[0].data.size() == 3 && c[0].data[2] == 12);
    CHECK(c[1].kind == NvMemFifoPushKind::NonIncreasing && c[1].subchannel == 2 && c[1].method == 0x200);
    CHECK(c[2].kind == NvMemFifoPushKind::Immediate && c[2].value == 0x55 && c[2].method == 0x300 && c[2].subchannel == 3);
    CHECK(c[3].kind == NvMemFifoPushKind::IncreaseOnce && c[3].method == 0x400 && c[3].data.size() == 3);
    CHECK(c[4].kind == NvMemFifoPushKind::SetSubdeviceMask && c[4].value == 9);
    CHECK(c[5].kind == NvMemFifoPushKind::NonIncreasing && c[5].legacy && c[5].method == 0x500 && c[5].subchannel == 5);
    CHECK(c[6].kind == NvMemFifoPushKind::EndSegment);
  }
  // NV25 control flow and NV50 double header.
  const NvMemFifoChip nv25 = nvmftest::chip(0x25);
  Words s25 = {0x20000080, 0x00004002, 0x00020000, 0x12345679, 0x00042150, 7};
  const std::vector<NvMemFifoPushCommand> c25 = decode_all(nv25, s25, &error);
  CHECK(error == NvMemFifoPushError::None && c25.size() == 5);
  if (c25.size() == 5) {
    CHECK(c25[0].kind == NvMemFifoPushKind::Jump && c25[0].value == 0x80);
    CHECK(c25[1].kind == NvMemFifoPushKind::Call && c25[1].value == 0x4000);
    CHECK(c25[2].kind == NvMemFifoPushKind::Return);
    CHECK(c25[3].kind == NvMemFifoPushKind::JumpLong && c25[3].value == 0x12345678);
    CHECK(c25[4].kind == NvMemFifoPushKind::Increasing && c25[4].method == 0x150 && c25[4].subchannel == 1 && c25[4].data[0] == 7);
  }
  // A JUMP to an offset with bits 17:16 set is still a JUMP.
  const Words jump_stream = {nvmf_nv04_jump(0x30000)};
  const std::vector<NvMemFifoPushCommand> cj = decode_all(nvmftest::chip(0x04), jump_stream, &error);
  CHECK(error == NvMemFifoPushError::None && cj.size() == 1 && cj[0].kind == NvMemFifoPushKind::Jump && cj[0].value == 0x30000);
  // CALL on NV17 and JUMP_LONG on NV10 are not in the class.
  decode_all(nvmftest::chip(0x17), Words{0x00004002}, &error);
  CHECK(error == NvMemFifoPushError::NotInClass);
  decode_all(nvmftest::chip(0x10), Words{0x00004001}, &error);
  CHECK(error == NvMemFifoPushError::NotInClass);
  decode_all(nvmftest::chip(0x30), Words{0x00004003}, &error);
  CHECK(error == NvMemFifoPushError::ReservedOpcode);
  decode_all(nvmftest::chip(0x30), Words{0x60000000}, &error);
  CHECK(error == NvMemFifoPushError::ReservedOpcode);
  // NV50.
  const NvMemFifoChip nv50 = nvmftest::chip(0x50);
  Words s50 = {0x00035000, 2, 1, 2, 0x0001fff0, 0x40044100, 9};
  const std::vector<NvMemFifoPushCommand> c50 = decode_all(nv50, s50, &error);
  CHECK(error == NvMemFifoPushError::None && c50.size() == 3);
  if (c50.size() == 3) {
    CHECK(c50[0].double_header && c50[0].kind == NvMemFifoPushKind::NonIncreasing && c50[0].data.size() == 2 && c50[0].method == 0x1000 && c50[0].subchannel == 2);
    CHECK(c50[1].kind == NvMemFifoPushKind::SetSubdeviceMask && c50[1].value == 0xfff);
    CHECK(c50[2].kind == NvMemFifoPushKind::NonIncreasing && c50[2].method == 0x100 && c50[2].subchannel == 2);
  }
  decode_all(nv50, Words{0x00020000}, &error);
  CHECK(error == NvMemFifoPushError::ReservedOpcode);
  decode_all(nv50, Words{0x20000000}, &error);
  CHECK(error == NvMemFifoPushError::ReservedOpcode);
  decode_all(nv50, Words{0x00000001}, &error);
  CHECK(error == NvMemFifoPushError::ReservedOpcode);
  decode_all(nv50, Words{0x00035000}, &error);
  CHECK(error == NvMemFifoPushError::Truncated);
  decode_all(nv50, Words{0x00075000, 1, 1}, &error);     // a double header with a count in word 0
  CHECK(error == NvMemFifoPushError::ReservedOpcode);
  // GF100: reserved SEC_OP 6, group 2 with a tertiary, a run past 0x3ffc.
  decode_all(gf, Words{0xc0000000}, &error);
  CHECK(error == NvMemFifoPushError::ReservedOpcode);
  decode_all(gf, Words{0x40010000}, &error);
  CHECK(error == NvMemFifoPushError::ReservedOpcode);
  decode_all(gf, Words{nvmf_gf100_increasing(0, 0x3ffc, 2), 1, 2}, &error);
  CHECK(error == NvMemFifoPushError::BadMethod);
}

// Every truncated prefix and every bit flip of valid streams: the reader must never read past the end and must only accept what decodes.
void robustness(const NvMemFifoChip& chip, const Words& stream) {
  NvMemFifoPushError error;
  uint64_t commands = 0;
  CHECK(nvmf_check_push(chip, view(stream), &commands) == NvMemFifoPushError::None);
  for (size_t n = 0; n < stream.size(); ++n) {
    Words prefix(stream.begin(), stream.begin() + static_cast<long>(n));
    error = nvmf_check_push(chip, view(prefix));
    CHECK(error == NvMemFifoPushError::None || error == NvMemFifoPushError::Truncated);
  }
  uint64_t rejected = 0;
  for (size_t word = 0; word < stream.size(); ++word) {
    for (uint32_t bit = 0; bit < 32; ++bit) {
      Words flipped = stream;
      flipped[word] ^= 1u << bit;
      NvMemFifoPushReader reader(chip, view(flipped));
      NvMemFifoPushCommand c;
      while (reader.next(&c)) {
        CHECK(c.data.size() == 0 || (c.data.data() >= flipped.data() && c.data.data() + c.data.size() <= flipped.data() + flipped.size()));
      }
      rejected += reader.error() != NvMemFifoPushError::None;
    }
  }
  CHECK(rejected > 0);
}

void robustness_all() {
  uint32_t buffer[128] = {};
  const uint32_t three[3] = {1, 2, 3};
  NvMemFifoPushWriter g(nvmftest::chip(0xc0), ArrayView<uint32_t>(buffer));
  CHECK(g.increasing(0, 0x100, ArrayView<const uint32_t>(three)) && g.immediate(1, 0x200, 5) && g.increase_once(2, 0x300, ArrayView<const uint32_t>(three)) &&
        g.semaphore(0, 0x1000, 1, 2) && g.non_increasing(3, 0x3ff8, ArrayView<const uint32_t>(three)) &&
        g.legacy_increasing(4, 0x10, ArrayView<const uint32_t>(three)) && g.store_subdevice_mask(3));
  robustness(nvmftest::chip(0xc0), written(g));
  std::vector<uint32_t> big(2200);
  NvMemFifoPushWriter nb(nvmftest::chip(0x50), ArrayView<uint32_t>(big.data(), big.size()));
  CHECK(nb.increasing(1, 0x100, view(Words(3, 1))) && nb.set_subdevice_mask(2) && nb.non_increasing(2, 0x200, view(Words(4, 2))));
  robustness(nvmftest::chip(0x50), written(nb));
  Words with_double = {0x00035000, 3, 1, 2, 3, 0x00042150, 7};
  robustness(nvmftest::chip(0x50), with_double);
  NvMemFifoPushWriter o(nvmftest::chip(0x35), ArrayView<uint32_t>(buffer));
  CHECK(o.increasing(1, 0x150, ArrayView<const uint32_t>(three)) && o.call(0x100) && o.ret() && o.jump_long(0x800) && o.jump(0x40) &&
        o.non_increasing(2, 0x18, ArrayView<const uint32_t>(three)));
  robustness(nvmftest::chip(0x35), written(o));
}

void gp_entries() {
  uint32_t w0 = 0, w1 = 0;
  NvMemFifoGpEntry e;
  e.address = 0x12345678f0;
  e.length_words = 0x100;
  e.sync = true;
  e.subroutine = true;
  const NvMemFifoChip gf = nvmftest::chip(0xc0), nv50 = nvmftest::chip(0x50), gv = nvmftest::chip(0x140), tu = nvmftest::chip(0x164);
  // nouveau: word 0 address low, word 1 address high | 0x200 subroutine | words << 10 | no-prefetch 0x80000000.
  CHECK(nvmf_encode_gp_entry(gf, e, &w0, &w1) == NvMemFifoGpError::None);
  CHECK(w0 == 0x345678f0 && w1 == (0x12u | 0x200u | (0x100u << 10) | 0x80000000u));
  NvMemFifoGpEntry back;
  CHECK(nvmf_decode_gp_entry(gf, w0, w1, &back) == NvMemFifoGpError::None);
  CHECK(back.address == e.address && back.length_words == e.length_words && back.sync && back.subroutine);
  CHECK(nvmf_encode_gp_entry(nv50, e, &w0, &w1) == NvMemFifoGpError::NotInClass);   // no SYNC on NV50
  e.sync = false;
  e.disable = true;
  e.no_context_switch = true;
  e.privileged = true;
  CHECK(nvmf_encode_gp_entry(nv50, e, &w0, &w1) == NvMemFifoGpError::None && w0 == 0x345678f3 && (w1 & 0x100) != 0);
  CHECK(nvmf_decode_gp_entry(nv50, w0, w1, &back) == NvMemFifoGpError::None && back.disable && back.no_context_switch && back.privileged);
  CHECK(nvmf_encode_gp_entry(gf, e, &w0, &w1) == NvMemFifoGpError::NotInClass);    // no DISABLE on GF100
  e.disable = false;
  CHECK(nvmf_encode_gp_entry(gf, e, &w0, &w1) == NvMemFifoGpError::None);         // NO_CONTEXT_SWITCH on 0x906f
  CHECK(nvmf_encode_gp_entry(nvmftest::chip(0xe4), e, &w0, &w1) == NvMemFifoGpError::NotInClass);
  e.no_context_switch = false;
  CHECK(nvmf_encode_gp_entry(gv, e, &w0, &w1) == NvMemFifoGpError::None);          // PRIV up to 0xc36f
  CHECK(nvmf_encode_gp_entry(tu, e, &w0, &w1) == NvMemFifoGpError::NotInClass);
  e.privileged = false;
  e.conditional_fetch = true;
  CHECK(nvmf_encode_gp_entry(tu, e, &w0, &w1) == NvMemFifoGpError::None && (w0 & 1) == 1);
  // Limits: alignment, the 40-bit top, the 0x7fffff-byte segment.
  NvMemFifoGpEntry l;
  l.length_words = 1;
  l.address = 0x1002;
  CHECK(nvmf_encode_gp_entry(gf, l, &w0, &w1) == NvMemFifoGpError::BadAddress);
  l.address = (uint64_t{1} << 40) - 4;
  CHECK(nvmf_encode_gp_entry(gf, l, &w0, &w1) == NvMemFifoGpError::None);
  l.length_words = 2;
  CHECK(nvmf_encode_gp_entry(gf, l, &w0, &w1) == NvMemFifoGpError::BadAddress);
  CHECK(nvmf_decode_gp_entry(gf, 0xfffffffc, 0xff | (2u << 10), &back) == NvMemFifoGpError::BadAddress);
  l.address = 0;
  l.length_words = 0x1fffff;
  CHECK(nvmf_encode_gp_entry(gf, l, &w0, &w1) == NvMemFifoGpError::None);
  l.length_words = 0x200000;
  CHECK(nvmf_encode_gp_entry(gf, l, &w0, &w1) == NvMemFifoGpError::BadLength);
  // Control entries (GF100+), SET_PB_SEGMENT_EXTENDED_BASE from Volta.
  NvMemFifoGpEntry c;
  c.control_opcode = 3;
  CHECK(nvmf_encode_gp_entry(gf, c, &w0, &w1) == NvMemFifoGpError::None && w0 == 0 && w1 == 3);
  CHECK(nvmf_encode_gp_entry(nv50, c, &w0, &w1) == NvMemFifoGpError::BadLength);
  c.control_opcode = 4;
  c.extended_base = 0x1ffff;
  CHECK(nvmf_encode_gp_entry(gf, c, &w0, &w1) == NvMemFifoGpError::BadOpcode);
  CHECK(nvmf_encode_gp_entry(gv, c, &w0, &w1) == NvMemFifoGpError::None && w0 == 0x01ffff00 && w1 == 4);
  CHECK(nvmf_decode_gp_entry(gv, w0, w1, &back) == NvMemFifoGpError::None && back.control_opcode == 4 && back.extended_base == 0x1ffff);
  c.extended_base = 0x20000;
  CHECK(nvmf_encode_gp_entry(gv, c, &w0, &w1) == NvMemFifoGpError::BadAddress);
  CHECK(nvmf_decode_gp_entry(gf, 0, 5, &back) == NvMemFifoGpError::BadOpcode);
  CHECK(nvmf_decode_gp_entry(nv50, 0, 0, &back) == NvMemFifoGpError::BadLength);
  CHECK(nvmf_encode_gp_entry(nvmftest::chip(0x40), l, &w0, &w1) == NvMemFifoGpError::NotGpfifo);
}

}  // namespace

int main() {
  nv04_headers();
  nv50_headers();
  gf100_headers();
  host_methods();
  round_trip();
  robustness_all();
  gp_entries();
  return nvmftest::report("NvMemFifoPushTest");
}
