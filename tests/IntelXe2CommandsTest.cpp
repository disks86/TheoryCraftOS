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

// The command encoders (Xe2Xe3.md 10.1, 10.7): exact dwords worked out from the document's tables, every emitter refusing a buffer
// one dword too short without writing, bad operands, and the bits of 10.1 checked against the packet companion (the generated
// IntelXe2CommandTables.hpp, a second reading of the same layouts).
#include <stdio.h>
#include <functional>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2CommandTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Commands.hpp"

using namespace hardware::intel_xe2;
namespace c2 = hardware::intel_xe2::cmd::xe2;
using hardware::intel_xe2::cmd::CmdField;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Emit = std::function<bool(Xe2CommandWriter&)>;

std::vector<uint32_t> run(const Emit& emit, uint32_t room = 64) {
  std::vector<uint32_t> buffer(room, 0xDEADBEEF);
  Xe2CommandWriter w(ArrayView<uint32_t>(buffer.data(), buffer.size()));
  const bool ok = emit(w);
  std::vector<uint32_t> out;
  if (ok && w.ok()) out.assign(buffer.begin(), buffer.begin() + w.size());
  return out;
}

// Emits once with room, then with every shorter buffer: each must fail and leave the buffer untouched.
void check_exact(const Emit& emit, const std::vector<uint32_t>& want, int line) {
  const std::vector<uint32_t> got = run(emit);
  if (got != want) {
    printf("FAILED line %d: dwords differ:", line);
    for (uint32_t d : got) printf(" %08x", d);
    printf("\n");
    ++g_failed;
  }
  for (uint32_t room = 0; room < want.size(); ++room) {
    std::vector<uint32_t> buffer(room + 1, 0xDEADBEEF);
    Xe2CommandWriter w(ArrayView<uint32_t>(buffer.data(), room));
    const bool ok = emit(w);
    bool untouched = true;
    for (uint32_t d : buffer) untouched = untouched && d == 0xDEADBEEF;
    if (ok || w.ok() || w.size() != 0 || !untouched) {
      printf("FAILED line %d: room %u accepted or wrote\n", line, room);
      ++g_failed;
    }
  }
}
#define EXACT(emit, ...) check_exact(emit, std::vector<uint32_t>{__VA_ARGS__}, __LINE__)

bool refused(const Emit& emit) {
  std::vector<uint32_t> buffer(64, 0xDEADBEEF);
  Xe2CommandWriter w(ArrayView<uint32_t>(buffer.data(), buffer.size()));
  const bool ok = emit(w);
  bool untouched = true;
  for (uint32_t d : buffer) untouched = untouched && d == 0xDEADBEEF;
  return !ok && !w.ok() && w.size() == 0 && untouched;
}

constexpr uint32_t bit(const CmdField& f) { return 1u << f.shift; }

void test_mi_simple() {
  EXACT([](Xe2CommandWriter& w) { return mi_noop(w, 3); }, 0, 0, 0);
  EXACT([](Xe2CommandWriter& w) { return mi_user_interrupt(w); }, 0x01000000);
  EXACT([](Xe2CommandWriter& w) { return mi_arb_check(w); }, 0x02800000);
  EXACT([](Xe2CommandWriter& w) { return mi_arb_check_pre_parser(w, true); }, 0x02800101);
  EXACT([](Xe2CommandWriter& w) { return mi_arb_check_pre_parser(w, false); }, 0x02800100);
  EXACT([](Xe2CommandWriter& w) { return mi_arb_on_off(w, true); }, 0x04000001);
  EXACT([](Xe2CommandWriter& w) { return mi_arb_on_off(w, false); }, 0x04000000);
  EXACT([](Xe2CommandWriter& w) { return mi_batch_buffer_end(w); }, 0x05000000);
  EXACT([](Xe2CommandWriter& w) { return mi_set_appid(w, 0x45); }, 0x07000045);
  CHECK(refused([](Xe2CommandWriter& w) { return mi_set_appid(w, 0x80); }));
  EXACT([](Xe2CommandWriter& w) { return mi_force_wakeup(w, 0x00010001); }, 0x0E800000, 0x00010001);
  EXACT([](Xe2CommandWriter& w) { return mi_batch_buffer_start(w, 0x123456789000ull, true); }, 0x18800101, 0x56789000, 0x1234);
  EXACT([](Xe2CommandWriter& w) { return mi_batch_buffer_start(w, 0x10000, false); }, 0x18800001, 0x10000, 0);
  CHECK(refused([](Xe2CommandWriter& w) { return mi_batch_buffer_start(w, 0x10002, false); }));
}

void test_mi_memory() {
  const uint32_t data[3] = {7, 8, 9};
  EXACT([&](Xe2CommandWriter& w) { return mi_store_data_imm(w, 0x1000, ArrayView<const uint32_t>(data), true); },
        0x10400004, 0x1000, 0, 7, 8, 9);
  const uint32_t q[2] = {0x11, 0x22};
  EXACT([&](Xe2CommandWriter& w) { return mi_store_data_imm(w, 0x2000000008ull, ArrayView<const uint32_t>(q), false, true); },
        0x10200003, 8, 0x20, 0x11, 0x22);
  CHECK(refused([&](Xe2CommandWriter& w) { return mi_store_data_imm(w, 0x1004, ArrayView<const uint32_t>(q), false, true); }));
  CHECK(refused([&](Xe2CommandWriter& w) { return mi_store_data_imm(w, 0x1000, ArrayView<const uint32_t>(data), false, true); }));
  CHECK(refused([&](Xe2CommandWriter& w) { return mi_store_data_imm(w, 0x1001, ArrayView<const uint32_t>(data), false); }));
  CHECK(refused([&](Xe2CommandWriter& w) { return mi_store_data_imm(w, 0x1000, ArrayView<const uint32_t>(), false); }));
  // The largest store fills the 10-bit length field: 1022 data dwords, length 0x3FF.
  std::vector<uint32_t> big(kMaxStoreDataDwords, 5);
  std::vector<uint32_t> buffer(big.size() + 3);
  Xe2CommandWriter wb(ArrayView<uint32_t>(buffer.data(), buffer.size()));
  CHECK(mi_store_data_imm(wb, 0x40, ArrayView<const uint32_t>(big.data(), big.size()), false) && (buffer[0] & 0x3FF) == 0x3FF);
  std::vector<uint32_t> bigger(kMaxStoreDataDwords + 1, 5);
  CHECK(refused([&](Xe2CommandWriter& w) { return mi_store_data_imm(w, 0x40, ArrayView<const uint32_t>(bigger.data(), bigger.size()), false); }));

  const uint32_t pairs[4] = {0x2244, 0x10001, 0x229C, 0xFFFF0000};
  EXACT([&](Xe2CommandWriter& w) { return mi_load_register_imm(w, ArrayView<const uint32_t>(pairs), kMiLriEngineRelative); },
        0x11080003, 0x2244, 0x10001, 0x229C, 0xFFFF0000);
  EXACT([&](Xe2CommandWriter& w) { return mi_load_register_imm(w, ArrayView<const uint32_t>(pairs, 2), kMiLriForcePosted | kMiLriRemap); },
        0x11021001, 0x2244, 0x10001);
  const uint32_t odd[3] = {0x2244, 1, 0x2248};
  CHECK(refused([&](Xe2CommandWriter& w) { return mi_load_register_imm(w, ArrayView<const uint32_t>(odd), 0); }));
  const uint32_t misaligned[2] = {0x2246, 1};
  CHECK(refused([&](Xe2CommandWriter& w) { return mi_load_register_imm(w, ArrayView<const uint32_t>(misaligned), 0); }));
  CHECK(refused([&](Xe2CommandWriter& w) { return mi_load_register_imm(w, ArrayView<const uint32_t>(pairs), 1u << 5); }));

  EXACT([](Xe2CommandWriter& w) { return mi_store_register_mem(w, 0x2358, 0xABC0, true, true); }, 0x12480002, 0x2358, 0xABC0, 0);
  EXACT([](Xe2CommandWriter& w) { return mi_load_register_mem(w, 0x2358, 0x1ABC0ull << 20, false, true); }, 0x14A00002, 0x2358,
        static_cast<uint32_t>(0x1ABC0ull << 20), static_cast<uint32_t>((0x1ABC0ull << 20) >> 32));
  EXACT([](Xe2CommandWriter& w) { return mi_load_register_reg(w, 0x600, 0x2358, true, false); }, 0x15040001, 0x600, 0x2358);
  EXACT([](Xe2CommandWriter& w) { return mi_copy_mem_mem(w, 0x1000, 0x2000, true, false); }, 0x17200003, 0x1000, 0, 0x2000, 0);
  EXACT([](Xe2CommandWriter& w) { return mi_semaphore_wait(w, 0x100004, 5, SemaphoreCompare::GreaterOrEqual, true, true, false, 3); },
        0x0E409003, 5, 0x100004, 0, 3u << 2);
  CHECK(refused([](Xe2CommandWriter& w) { return mi_semaphore_wait(w, 0x100004, 5, SemaphoreCompare::Equal, true, true, false, 256); }));

  EXACT([](Xe2CommandWriter& w) { return mi_flush_dw(w, kFlushDwInvalidateTlb, 0, false); }, 0x13040002, 0, 0, 0);
  EXACT([](Xe2CommandWriter& w) { return mi_flush_dw(w, kFlushDwPostSyncImmediate | kFlushDwStoreIndex, 0x40, true, 0x99); },
        0x13204002, 0x44, 0, 0x99);
  EXACT([](Xe2CommandWriter& w) { return mi_flush_dw(w, kFlushDwPostSyncImmediate, 0x1000, false, 0x1122334455667788ull, true); },
        0x13004003, 0x1000, 0, 0x55667788, 0x11223344);
  CHECK(refused([](Xe2CommandWriter& w) { return mi_flush_dw(w, 1u << 7, 0, false); }));
  CHECK(refused([](Xe2CommandWriter& w) { return mi_flush_dw(w, 0, 0x1004, false); }));
}

void test_math() {
  CHECK(alu(AluOp::Load, kAluSrcA, alu_gpr(0)) == 0x08008000u);
  CHECK(alu(AluOp::Add) == 0x10000000u);
  CHECK(alu(AluOp::Store, alu_gpr(1), kAluAccu) == 0x18000431u);
  CHECK(alu(AluOp::StoreInv, alu_gpr(2), kAluZf) == 0x58000832u);
  CHECK(alu(AluOp::Load0, kAluSrcB) == 0x08108400u);
  CHECK(gpr_offset(0x2000, 3) == 0x2618);
  const uint32_t prog[4] = {alu(AluOp::Load, kAluSrcA, 0), alu(AluOp::Load, kAluSrcB, 1), alu(AluOp::Add), alu(AluOp::Store, 0, kAluAccu)};
  EXACT([&](Xe2CommandWriter& w) { return mi_math(w, ArrayView<const uint32_t>(prog)); }, 0x0D000003, prog[0], prog[1], prog[2], prog[3]);
  CHECK(refused([](Xe2CommandWriter& w) { return mi_math(w, ArrayView<const uint32_t>()); }));
}

void test_pipe_control() {
  PipeControl pc;
  pc.dw0_flags = PipeControlBits::kFlushCcs;
  pc.dw1_flags = PipeControlBits::kCsStall | PipeControlBits::kAddressGgtt | PipeControlBits::kTlbInvalidate;
  pc.post_sync = PostSync::WriteImmediate;
  pc.address = 0x1000;
  pc.data = 0xCAFE;
  EXACT([&](Xe2CommandWriter& w) { return pipe_control(w, pc); }, 0x7A002004, (1u << 20) | (1u << 24) | (1u << 18) | (1u << 14), 0x1000, 0,
        0xCAFE, 0);
  pc.post_sync = PostSync::WriteTimestamp;
  pc.address = 0x1004;
  CHECK(refused([&](Xe2CommandWriter& w) { return pipe_control(w, pc); }));   // a timestamp is 8 bytes
  pc.post_sync = PostSync::None;
  pc.dw1_flags = 1u << 6;   // not a flag of 10.1
  CHECK(refused([&](Xe2CommandWriter& w) { return pipe_control(w, pc); }));
  pc.dw1_flags = 0;
  pc.dw0_flags = 1u << 8;
  CHECK(refused([&](Xe2CommandWriter& w) { return pipe_control(w, pc); }));
}

// The bits of 10.1 against the companion's fields (both readings must agree).
void test_against_companion() {
  CHECK(kPipeControl == c2::pkt_pipe_control::kHeader);
  CHECK(PipeControlBits::kHdcPipelineFlush == bit(c2::pkt_pipe_control::kHdcPipelineFlushEnable));
  CHECK(PipeControlBits::kL3ReadOnlyInvalidate == bit(c2::pkt_pipe_control::kL3ReadOnlyCacheInvalidationEnable));
  CHECK(PipeControlBits::kUntypedDataPortFlush == bit(c2::pkt_pipe_control::kUntypedDataPortCacheFlushEnable));
  CHECK(PipeControlBits::kFlushCcs == bit(c2::pkt_pipe_control::kCcsFlushEnable));
  CHECK(PipeControlBits::kDepthCacheFlush == bit(c2::pkt_pipe_control::kDepthCacheFlushEnable));
  CHECK(PipeControlBits::kStallAtPixelScoreboard == bit(c2::pkt_pipe_control::kStallAtPixelScoreboard));
  CHECK(PipeControlBits::kStateCacheInvalidate == bit(c2::pkt_pipe_control::kStateCacheInvalidationEnable));
  CHECK(PipeControlBits::kConstantCacheInvalidate == bit(c2::pkt_pipe_control::kConstantCacheInvalidationEnable));
  CHECK(PipeControlBits::kVfCacheInvalidate == bit(c2::pkt_pipe_control::kVfCacheInvalidationEnable));
  CHECK(PipeControlBits::kForceDeviceCoherency == bit(c2::pkt_pipe_control::kForceDeviceCoherency));
  CHECK(PipeControlBits::kFlushEnable == bit(c2::pkt_pipe_control::kPipeControlFlushEnable));
  CHECK(PipeControlBits::kIndirectStatePointersDisable == bit(c2::pkt_pipe_control::kIndirectStatePointersDisable));
  CHECK(PipeControlBits::kTextureCacheInvalidate == bit(c2::pkt_pipe_control::kTextureCacheInvalidationEnable));
  CHECK(PipeControlBits::kInstructionCacheInvalidate == bit(c2::pkt_pipe_control::kInstructionCacheInvalidateEnable));
  CHECK(PipeControlBits::kRenderTargetCacheFlush == bit(c2::pkt_pipe_control::kRenderTargetCacheFlushEnable));
  CHECK(PipeControlBits::kDepthStall == bit(c2::pkt_pipe_control::kDepthStallEnable));
  CHECK(PipeControlBits::kPsdSync == bit(c2::pkt_pipe_control::kPssStallSyncEnable));
  CHECK(PipeControlBits::kTlbInvalidate == bit(c2::pkt_pipe_control::kTlbInvalidate));
  CHECK(PipeControlBits::kCsStall == bit(c2::pkt_pipe_control::kCommandStreamerStallEnable));
  CHECK(PipeControlBits::kStoreDataIndex == bit(c2::pkt_pipe_control::kStoreDataIndex));
  CHECK(PipeControlBits::kProtectedMemory == bit(c2::pkt_pipe_control::kProtectedMemoryEnable));
  CHECK(PipeControlBits::kAddressGgtt == bit(c2::pkt_pipe_control::kDestinationAddressType));
  CHECK(PipeControlBits::kCommandCacheInvalidate == bit(c2::pkt_pipe_control::kCommandCacheInvalidateEnable));
  CHECK(c2::pkt_pipe_control::kPostSyncOperation.shift == 14 && c2::pkt_pipe_control::kPostSyncOperationWriteTimestamp == 3);
  CHECK(c2::pkt_pipe_control::kAddress.dw == 2 && c2::pkt_pipe_control::kImmediateData.dw == 4);

  CHECK(kMiFlushDw == c2::pkt_mi_flush_dw::kDw0);
  CHECK(kFlushDwInvalidateTlb == bit(c2::pkt_mi_flush_dw::kTlbInvalidate));
  CHECK(kFlushDwFlushCcs == bit(c2::pkt_mi_flush_dw::kFlushCcs));
  CHECK(kFlushDwStoreIndex == bit(c2::pkt_mi_flush_dw::kStoreDataIndex));
  CHECK(kFlushDwPostSyncImmediate == (c2::pkt_mi_flush_dw::kPostSyncOperationWriteImmediateData << c2::pkt_mi_flush_dw::kPostSyncOperation.shift));
  CHECK(kFlushDwAddressGgtt == bit(c2::pkt_mi_flush_dw::kDestinationAddressType) && c2::pkt_mi_flush_dw::kDestinationAddressType.dw == 1);

  CHECK(kMiStoreDataImm == c2::pkt_mi_store_data_imm::kDw0);
  CHECK(kMiGgtt == bit(c2::pkt_mi_store_data_imm::kUseGlobalGtt) && kMiStoreQword == bit(c2::pkt_mi_store_data_imm::kStoreQword));
  CHECK(c2::pkt_mi_store_data_imm::kDwordLength.bits == 10);
  CHECK(kMiLoadRegisterImm == c2::pkt_mi_load_register_imm::kDw0);
  CHECK(kMiLriEngineRelative == bit(c2::pkt_mi_load_register_imm::kAddCsMmioStartOffset));
  CHECK((kMiSemaphoreWait & ~0xFFu) == c2::pkt_mi_semaphore_wait::kDw0 && (kMiSemaphoreWait & 0xFF) == 3);
  CHECK(kMiGgtt == bit(c2::pkt_mi_semaphore_wait::kMemoryType));
  CHECK(kMiSemaphorePolling == (c2::pkt_mi_semaphore_wait::kWaitModePollingMode << c2::pkt_mi_semaphore_wait::kWaitMode.shift));
  CHECK(kMiSemaphoreRegisterPoll == bit(c2::pkt_mi_semaphore_wait::kRegisterPollMode));
  CHECK(c2::pkt_mi_semaphore_wait::kCompareOperation.shift == 12 && c2::pkt_mi_semaphore_wait::kCompareOperationSadGreaterThanOrEqualSdd == 1);
  CHECK(c2::pkt_mi_semaphore_wait::kWaitTokenNumber.dw == 4 && c2::pkt_mi_semaphore_wait::kWaitTokenNumber.shift == 2);
  CHECK((kMiStoreRegisterMem & ~0xFFu) == c2::pkt_mi_store_register_mem::kDw0);
  CHECK((kMiLoadRegisterMem & ~0xFFu) == c2::pkt_mi_load_register_mem::kDw0);
  CHECK((kMiLoadRegisterReg & ~0xFFu) == c2::pkt_mi_load_register_reg::kDw0);
  CHECK((kMiCopyMemMem & ~0xFFu) == c2::pkt_mi_copy_mem_mem::kDw0);
  CHECK((kMiBatchBufferStart & ~0xFFu) == c2::pkt_mi_batch_buffer_start::kDw0);
  CHECK(kMiArbCheck == c2::pkt_mi_arb_check::kDw0 && kMiBatchBufferEnd == c2::pkt_mi_batch_buffer_end::kDw0);
  CHECK(kMiUserInterrupt == c2::pkt_mi_user_interrupt::kDw0 && kMiSetAppid == c2::pkt_mi_set_appid::kDw0);
  CHECK(kMiMath == c2::pkt_mi_math::kDw0 && kMiForceWakeup == c2::pkt_mi_force_wakeup::kDw0);
  CHECK(kXyFastColorBlt == c2::pkt_xy_fast_color_blt::kDw0 && c2::pkt_xy_fast_color_blt::kLength == 16);
}

void test_copy_engine() {
  // A byte clear of 64 KiB with a 4 KiB pitch: 16 rows of 1024 pixels.
  EXACT([](Xe2CommandWriter& w) { return xy_fast_color_clear(w, 0x200000000ull, 65536, 4096, 3, true); },
        0x5110000E, (3u << 24) | 4095, 0, (16u << 16) | 1024, 0, 2, 1u << 31, 0, 0, 0, 0, 0, 0, 0, 0, 0);
  CHECK(refused([](Xe2CommandWriter& w) { return xy_fast_color_clear(w, 0, 65536, 4098, 3, false); }));
  CHECK(refused([](Xe2CommandWriter& w) { return xy_fast_color_clear(w, 0, 65537, 4096, 3, false); }));
  FastColorBlt fill;
  fill.address = 0x1000;
  fill.pitch = 1u << 18;
  fill.width = 2;
  fill.height = 3;
  fill.tiling = BltTiling::Tile4;
  fill.color[0] = 0x11223344;
  EXACT([&](Xe2CommandWriter& w) { return xy_fast_color_blt(w, fill); }, 0x5110000E, (2u << 30) | 0x3FFFF, 0, (3u << 16) | 2, 0x1000, 0,
        0, 0x11223344, 0, 0, 0, 0, 0, 0, 0, 0);
  fill.pitch = (1u << 18) + 1;
  CHECK(refused([&](Xe2CommandWriter& w) { return xy_fast_color_blt(w, fill); }));

  FastCopyBlt copy;
  copy.source = 0x10000;
  copy.destination = 0x123400000000ull;
  copy.source_pitch = 256;
  copy.destination_pitch = 512;
  copy.source_x = 1;
  copy.source_y = 2;
  copy.destination_x = 3;
  copy.destination_y = 4;
  copy.width = 10;
  copy.height = 20;
  copy.depth = 3;
  copy.source_tiling = BltTiling::Tile64;
  copy.destination_tiling = BltTiling::Tile4;
  copy.source_mocs = 4;
  copy.destination_mocs = 3;
  copy.protected_access = true;
  EXACT([&](Xe2CommandWriter& w) { return xy_fast_copy_blt(w, copy); }, 0x50B04008,
        (1u << 31) | (1u << 30) | (3u << 24) | (3u << 20) | (1u << 17) | 512, (4u << 16) | 3, (24u << 16) | 13, 0, 0x1234,
        (2u << 16) | 1, (4u << 20) | 256, 0x10000, 0);
  copy.depth = 2;
  CHECK(refused([&](Xe2CommandWriter& w) { return xy_fast_copy_blt(w, copy); }));
  // The kernel's linear byte copy: both tiling fields 0, both Y-type bits still set.
  FastCopyBlt linear;
  linear.source_pitch = linear.destination_pitch = 4096;
  linear.width = 1024;
  linear.height = 1;
  linear.depth = 3;
  const std::vector<uint32_t> lin = run([&](Xe2CommandWriter& w) { return xy_fast_copy_blt(w, linear); });
  CHECK(lin.size() == 10 && lin[0] == 0x50800008 && (lin[1] >> 30) == 3);

  CHECK(mem_copy_mode(0x1000, 0x2000, 0x4000, 1) == MemCopyMode::Page);
  CHECK(mem_copy_mode(0x1000, 0x2010, 0x4000, 64) == MemCopyMode::Matrix);
  CHECK(mem_copy_mode(0x1000, 0x2010, 0x4000, 1) == MemCopyMode::Linear);
  CHECK(mem_copy_mode(0x100000000ull, 0x200000000ull, 0x100, 1) == MemCopyMode::Page);   // only the low 32 bits count
  CHECK(mem_copy_mode(0x1000, 0x2000, 0x4001, 4) == MemCopyMode::Matrix);
  EXACT([](Xe2CommandWriter& w) { return mem_copy(w, 0x100000, 0x300000000ull, 8u << 20, 1, 4, 3); }, 0x56880008, (8u << 20) / 256 - 1, 0,
        0, 0, 0x100000, 0, 0, 3, (4u << 28) | (3u << 3));
  EXACT([](Xe2CommandWriter& w) { return mem_copy(w, 0x1001, 0x2000, 300, 1, 3, 3); }, 0x56800008, 299, 0, 0, 0, 0x1001, 0, 0x2000, 0,
        (3u << 28) | (3u << 3));
  EXACT([](Xe2CommandWriter& w) { return mem_copy(w, 0x1001, 0x2000, 300, 100, 3, 3); }, 0x56820008, 99, 2, 99, 99, 0x1001, 0, 0x2000, 0,
        (3u << 28) | (3u << 3));
  CHECK(refused([](Xe2CommandWriter& w) { return mem_copy(w, 0x1001, 0x2000, 301, 100, 3, 3); }));
  CHECK(refused([](Xe2CommandWriter& w) { return mem_copy(w, 0x1000, 0x2000, 0, 1, 3, 3); }));
  CHECK(refused([](Xe2CommandWriter& w) { return mem_copy(w, 0x1000, 0x2000, 256, 1, 16, 3); }));
  EXACT([](Xe2CommandWriter& w) { return mem_copy_matrix(w, 0x10, 0x20, 64, 8, 128, 256, 1, 2); }, 0x56820008, 63, 7, 127, 255, 0x10, 0,
        0x20, 0, (1u << 28) | (2u << 3));

  // The 9.8 clear: DW0 0x56C00000 | bit 17 | 5; pitch - 1, rows - 1, pitch - 1, address, MOCS in 6:3 with fill 0.
  EXACT([](Xe2CommandWriter& w) { return mem_set_clear(w, 0x500000000ull, 8u << 20, 3); }, 0x56C20005, 4095, 2047, 4095, 0, 5, 3u << 3);
  EXACT([](Xe2CommandWriter& w) { return mem_set_clear(w, 0x1000, 100, 3); }, 0x56C20005, 99, 0, 99, 0x1000, 0, 3u << 3);
  EXACT([](Xe2CommandWriter& w) { return mem_set(w, 0x1000, 16, 2, 32, 0xAB, 4); }, 0x56C20005, 15, 1, 31, 0x1000, 0,
        (0xABu << 24) | (4u << 3));
  CHECK(refused([](Xe2CommandWriter& w) { return mem_set(w, 0x1000, 16, 2, 8, 0, 4); }));

  // CCS save: indirect source, direct destination; 1024 pages (4 MiB) at most.
  EXACT([](Xe2CommandWriter& w) { return xy_ctrl_surf_copy_blt(w, 0x100000, false, 0x800000000ull, true, 1024, 3); },
        0x52000003 | (1u << 20) | (1023u << 9), 0x100000, 3u << 28, 0, 8 | (3u << 28));
  EXACT([](Xe2CommandWriter& w) { return xy_ctrl_surf_copy_blt(w, 0x2000, true, 0x100000, false, 1, 3); },
        0x52000003 | (1u << 21), 0x2000, 3u << 28, 0x100000, 3u << 28);
  CHECK(refused([](Xe2CommandWriter& w) { return xy_ctrl_surf_copy_blt(w, 0, true, 0, false, 1025, 3); }));
  CHECK(refused([](Xe2CommandWriter& w) { return xy_ctrl_surf_copy_blt(w, 0, true, 0, false, 0, 3); }));
  CHECK(refused([](Xe2CommandWriter& w) { return xy_ctrl_surf_copy_blt(w, uint64_t{1} << 60, true, 0, false, 1, 3); }));
}

void test_writer() {
  uint32_t buffer[4] = {};
  Xe2CommandWriter w(ArrayView<uint32_t>(buffer, 4));
  CHECK(mi_noop(w, 2) && w.size() == 2 && w.space() == 2);
  CHECK(!mi_batch_buffer_start(w, 0, false) && !w.ok());
  // Once failed, nothing more is written.
  CHECK(!mi_noop(w, 1) && w.size() == 2);
  CHECK(w.written().size() == 2);
}

}  // namespace

int main() {
  test_mi_simple();
  test_mi_memory();
  test_math();
  test_pipe_control();
  test_against_companion();
  test_copy_engine();
  test_writer();
  if (g_failed) {
    printf("IntelXe2CommandsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2CommandsTest: all passed\n");
  return 0;
}
