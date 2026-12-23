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

// Fault decoding against docs/Hardware/Nvidia/MemoryAndFifo.md 14.3-14.5 and the Tables companion section 2: the NV50 VM trap in both
// field widths with its sub-tables and the read-out sequence on a register model (index writes, acknowledgement, no trap, a dead GPU);
// the GF100, GK104, GM107 and GP100 fault-unit type words; the GV100+ fault-buffer entry with every truncation and every single-bit flip;
// the GV100 and TU102 info-fault registers and their clears; the TU102 fault status word; and the names, all hand-computed.
#include <string.h>
#include <string>
#include <vector>
#include "FakeNvMemFifoCheck.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoFault.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoFaultNames.hpp"

using namespace hardware::nv_memfifo;
using drivertest::RegisterModel;
using namespace hardware::nv_memfifo::names;

namespace {

bool is(const char* a, const char* b) { return a != nullptr && b != nullptr && std::string(a) == b; }

void nv50_decode() {
  // NV50 (narrow): engine 5 PFIFO, reason 3 PAGE_SYSTEM_ONLY, client 1 (PFIFO's sub-table: SEMAPHORE).
  const uint32_t words[6] = {0x0135, 0x2345, 0x0001, 0xffffbeef, 0xffffdead, 0xfffff112};
  NvMemFifoNv50Trap t;
  CHECK(nvmf_nv50_decode_trap(nvmftest::chip(0x50), words, &t));
  CHECK(t.engine == 5 && t.reason == 3 && t.client == 1 && t.subclient == 0);
  CHECK(t.instance == 0x12345000 && t.address == 0x12deadbeefull && t.read);
  CHECK(is(t.engine_name, "PFIFO") && is(t.reason_name, "PAGE_SYSTEM_ONLY") && is(t.client_name, "SEMAPHORE") && t.subclient_name == nullptr);
  // PGRAPH, PROP client with subclient 9 (LOCAL), reason 2, a write.
  const uint32_t prop[6] = {0x9b20, 0, 0, 0x1000, 0, 0};
  CHECK(nvmf_nv50_decode_trap(nvmftest::chip(0x84), prop, &t));
  CHECK(t.engine == 0 && t.reason == 2 && t.client == 0xb && t.subclient == 9 && !t.read && t.address == 0x1000);
  CHECK(is(t.engine_name, "PGRAPH") && is(t.reason_name, "PAGE_NOT_PRESENT") && is(t.client_name, "PROP") && is(t.subclient_name, "LOCAL"));
  // The wide form (0xa3 and later except 0xaa/0xac): four 8-bit fields.
  const uint32_t wide[6] = {0x090b0200, 0, 0, 0, 0, 0};
  CHECK(nvmftest::chip(0xa3).known() && !nvmf_nv50_trap_narrow(nvmftest::chip(0xa3)));
  CHECK(nvmf_nv50_trap_narrow(nvmftest::chip(0xa0)) && nvmf_nv50_trap_narrow(nvmftest::chip(0xaa)) && nvmf_nv50_trap_narrow(nvmftest::chip(0xac)));
  CHECK(nvmf_nv50_decode_trap(nvmftest::chip(0xa3), wide, &t));
  CHECK(t.engine == 0 && t.reason == 2 && t.client == 0xb && t.subclient == 9 && is(t.subclient_name, "LOCAL"));
  // The same word read narrow means something else.
  CHECK(nvmf_nv50_decode_trap(nvmftest::chip(0xaa), wide, &t));
  CHECK(t.engine == 0 && t.reason == 0 && t.client == 2 && t.subclient == 0);
  // BAR engine: its sub-table names the client (IN); unknown values.
  const uint32_t bar[6] = {0x0f56, 0, 0, 0, 0, 0};
  CHECK(nvmf_nv50_decode_trap(nvmftest::chip(0x50), bar, &t));
  CHECK(is(t.engine_name, "BAR") && is(t.client_name, "UNKNOWN") && is(t.reason_name, "UNKNOWN"));
  const uint32_t bar_in[6] = {0x0116, 0, 0, 0, 0, 0};
  CHECK(nvmf_nv50_decode_trap(nvmftest::chip(0x50), bar_in, &t) && is(t.client_name, "IN"));
  const uint32_t dispatch[6] = {0x5307, 0, 0, 0, 0, 0};   // engine 7 (none), client DISPATCH, subclient 5 M2M_OUT
  CHECK(nvmf_nv50_decode_trap(nvmftest::chip(0x50), dispatch, &t));
  CHECK(is(t.engine_name, "UNKNOWN") && is(t.client_name, "DISPATCH") && is(t.subclient_name, "M2M_OUT"));
  CHECK(!nvmf_nv50_decode_trap(nvmftest::chip(0xc0), words, &t));
  CHECK(!nvmf_nv50_decode_trap(nvmftest::chip(0x40), words, &t));
}

void nv50_readout() {
  const uint32_t trap[6] = {0x0135, 0x2345, 0x0001, 0xbeef, 0xdead, 0x112};
  RegisterModel pfb("pfb", 0x200000);
  pfb.poke(kNvmfNv50VmTrap, 0x80000042);
  pfb.define(kNvmfNv50VmTrap).on_write([&](uint64_t v) {
    if ((v & 0x80000000u) == 0 && (v >> 24) < 6) pfb.poke(kNvmfNv50VmTrapData, trap[v >> 24]);
  });
  pfb.poke(kNvmfNv50VmTrap, 0x80000042);
  NvMemFifoNv50Trap t;
  CHECK(nvmf_nv50_vm_trap(nvmftest::chip(0x50), pfb, &t));
  CHECK(pfb.wrote_exactly({{kNvmfNv50VmTrap, 0x42},
                           {kNvmfNv50VmTrap, 0x01000042},
                           {kNvmfNv50VmTrap, 0x02000042},
                           {kNvmfNv50VmTrap, 0x03000042},
                           {kNvmfNv50VmTrap, 0x04000042},
                           {kNvmfNv50VmTrap, 0x05000042},
                           {kNvmfNv50VmTrap, 0x80000042}}));
  CHECK(pfb.read_count(kNvmfNv50VmTrapData) == 6);
  CHECK(t.instance == 0x12345000 && t.address == 0x12deadbeefull && is(t.client_name, "SEMAPHORE"));
  for (uint32_t i = 0; i < 6; ++i) CHECK(t.words[i] == trap[i]);
  // No trap pending: nothing written.
  RegisterModel idle("idle", 0x200000);
  idle.poke(kNvmfNv50VmTrap, 0x00000042);
  CHECK(!nvmf_nv50_vm_trap(nvmftest::chip(0x84), idle, &t) && idle.write_count() == 0);
  idle.set_dead(true);
  CHECK(!nvmf_nv50_vm_trap(nvmftest::chip(0x84), idle, &t) && idle.write_count() == 0);
  CHECK(!nvmf_nv50_vm_trap(nvmftest::chip(0xc0), pfb, &t));
}

void fault_units() {
  NvMemFifoMmuFault f;
  // GF100: [28:24] GPC 3, [12:8] client 7, bit 7 write, bit 6 hub, [3:0] reason 6.
  CHECK(nvmf_decode_fault_unit(nvmftest::chip(0xc0), 5, 0x12345, 0xdeadb000, 0x12, 0x030007c6, &f));
  CHECK(f.engine == 5 && f.instance == 0x12345000 && f.address == 0x12deadb000ull && f.gpc == 3 && f.client == 7 && f.access == 1 && f.hub &&
        f.reason == 6 && f.write());
  CHECK(is(f.engine_name, "BAR3") && is(f.reason_name, "PAGE_READ_ONLY") && is(f.client_name, "BAR_READ") && is(f.access_name, "WRITE"));
  // A GPC client, read; the 5-bit client field drops bit 13.
  CHECK(nvmf_decode_fault_unit(nvmftest::chip(0xc0), 0, 0, 0, 0, 0x00002f00, &f));
  CHECK(f.client == 0x0f && !f.hub && f.access == 0 && !f.write() && is(f.client_name, "PROP") && is(f.engine_name, "PGRAPH") &&
        is(f.access_name, "READ"));
  // GK104: the GK104 tables.
  CHECK(nvmf_decode_fault_unit(nvmftest::chip(0xe4), 0x1b, 0, 0, 0, 0x0000004e, &f));
  CHECK(is(f.engine_name, "CE2") && is(f.reason_name, "BOTH_PTES_VALID") && f.hub && f.client == 0 && is(f.client_name, "VIP"));
  // GM107: client [13:8].
  CHECK(nvmf_decode_fault_unit(nvmftest::chip(0x117), 0, 0, 0, 0, 0x00002500, &f));
  CHECK(f.client == 0x25 && is(f.client_name, kGk104FifoMmuFaultGpcclient.name(0x25)) && is(f.engine_name, "UNKNOWN"));   // GR: from PTOP
  CHECK(nvmf_decode_fault_unit(nvmftest::chip(0xe4), 0, 0, 0, 0, 0x00002500, &f) && f.client == 0x05);
  // GP100: [28:24] GPC 2, bit 20 hub, [18:16] access 1, [14:8] client 0x41, [4:0] reason 0x11.
  CHECK(nvmf_decode_fault_unit(nvmftest::chip(0x130), 0x1f, 0, 0, 0, 0x02114111, &f));
  CHECK(f.gpc == 2 && f.hub && f.access == 1 && f.client == 0x41 && f.reason == 0x11);
  CHECK(is(f.engine_name, "PHYSICAL") && is(f.reason_name, "UNKNOWN") && is(f.access_name, "VIRT_WRITE") && f.write());
  CHECK(nvmf_decode_fault_unit(nvmftest::chip(0x130), 0, 0, 0, 0, 0x00060000, &f) && f.access == 6 && is(f.access_name, "UNKNOWN"));
  // Not fault-unit chips.
  CHECK(!nvmf_decode_fault_unit(nvmftest::chip(0x140), 0, 0, 0, 0, 0, &f));
  CHECK(!nvmf_decode_fault_unit(nvmftest::chip(0x50), 0, 0, 0, 0, 0, &f));

  // Reading unit 3 at 0x002830.
  RegisterModel bar0("bar0", 0x1000000);
  bar0.poke(0x002830, 0x00abc);
  bar0.poke(0x002834, 0x00042000);
  bar0.poke(0x002838, 0x1);
  bar0.poke(0x00283c, 0x00000102);
  CHECK(nvmf_read_fault_unit(nvmftest::chip(0xf0), bar0, 3, &f));
  CHECK(f.engine == 3 && f.instance == 0xabc000 && f.address == 0x100042000ull && f.client == 1 && f.reason == 2 && is(f.engine_name, "IFB") &&
        is(f.reason_name, "PTE"));
  CHECK(bar0.write_count() == 0);
  CHECK(!nvmf_read_fault_unit(nvmftest::chip(0xf0), bar0, 32, &f));
  CHECK(!nvmf_read_fault_unit(nvmftest::chip(0x162), bar0, 3, &f));
}

std::vector<uint8_t> entry_bytes(const uint32_t (&w)[8]) {
  std::vector<uint8_t> b(32);
  for (uint32_t i = 0; i < 8; ++i)
    for (uint32_t j = 0; j < 4; ++j) b[4 * i + j] = static_cast<uint8_t>(w[i] >> (8 * j));
  return b;
}

bool same(const NvMemFifoMmuFault& a, const NvMemFifoMmuFault& b) {
  return a.engine == b.engine && a.client == b.client && a.hub == b.hub && a.gpc == b.gpc && a.access == b.access && a.reason == b.reason &&
         a.instance == b.instance && a.instance_aperture == b.instance_aperture && a.address == b.address &&
         a.address_aperture == b.address_aperture && a.timestamp == b.timestamp && a.replayable == b.replayable &&
         a.replayable_enabled == b.replayable_enabled && a.valid == b.valid;
}

void fault_entries() {
  // Undefined bits are set to show they are ignored: w0 [7:0], w2 [11:2], w6 [31:9].
  const uint32_t w[8] = {0x123452ffu, 0x1, 0xabcdeff3u, 0x7, 0x11111111u, 0x2, 0xfffffe40u, 0xc501108fu};
  const std::vector<uint8_t> bytes = entry_bytes(w);
  const ConstByteView view(bytes.data(), bytes.size());
  NvMemFifoMmuFault f;
  const NvMemFifoChip gv100 = nvmftest::chip(0x140);
  CHECK(nvmf_decode_fault_entry(gv100, view, &f));
  CHECK(f.instance == 0x112345000ull && f.instance_aperture == 2 && f.address == 0x7abcde000ull && f.address_aperture == 3);
  CHECK(f.timestamp == 0x211111111ull && f.engine == 0x40 && f.reason == 0xf && f.replayable && f.client == 0x10 && f.access == 1 &&
        !f.hub && f.gpc == 5 && f.replayable_enabled && f.valid && f.write() && !f.physical());
  CHECK(is(f.engine_name, "GRAPHICS") && is(f.reason_name, "ATOMIC_VIOLATION") && is(f.access_name, "VIRT_WRITE") &&
        is(f.client_name, kGv100FifoMmuFaultGpcclient.name(0x10)));
  // Every truncation is refused.
  for (uint64_t n = 0; n < 32; ++n) CHECK(!nvmf_decode_fault_entry(gv100, ConstByteView(bytes.data(), n), &f));
  // Every single-bit flip decodes; a flip in a defined bit changes the result, one in an undefined bit does not.
  NvMemFifoMmuFault base;
  CHECK(nvmf_decode_fault_entry(gv100, view, &base));
  const uint32_t defined[8] = {0xfffff300u, 0xffffffffu, 0xfffff003u, 0xffffffffu, 0xffffffffu, 0xffffffffu, 0x000001ffu, 0xdf1f7f9fu};
  for (uint32_t bit = 0; bit < 256; ++bit) {
    std::vector<uint8_t> flipped = bytes;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    NvMemFifoMmuFault g;
    CHECK(nvmf_decode_fault_entry(gv100, ConstByteView(flipped.data(), flipped.size()), &g));
    const bool is_defined = ((defined[bit / 32] >> (bit % 32)) & 1) != 0;
    CHECK(same(g, base) != is_defined);
  }
  // TU102: its engine table (0xc0 BAR2); hub client; physical access.
  const uint32_t t[8] = {0, 0, 0x5000, 0, 0, 0, 0xc0, 0x80190105u};
  const std::vector<uint8_t> tb = entry_bytes(t);
  CHECK(nvmf_decode_fault_entry(nvmftest::chip(0x162), ConstByteView(tb.data(), tb.size()), &f));
  CHECK(is(f.engine_name, "BAR2") && f.hub && f.access == 9 && f.physical() && f.write() && is(f.access_name, "PHYS_WRITE") &&
        is(f.client_name, kGv100FifoMmuFaultHubclient.name(1)) && is(f.reason_name, "PRIV_VIOLATION") && !f.replayable);
  // GV100's table has no BAR2 at 0xc0; GV100 fixed ids.
  CHECK(nvmf_decode_fault_entry(gv100, ConstByteView(tb.data(), tb.size()), &f) && is(f.engine_name, "UNKNOWN"));
  CHECK(is(nvmf_gv100_fixed_engine_name(5), "BAR2") && is(nvmf_gv100_fixed_engine_name(2), "GSP") && is(nvmf_gv100_fixed_engine_name(10), "NVDEC") &&
        is(nvmf_gv100_fixed_engine_name(13), "NVENC2") && is(nvmf_gv100_fixed_engine_name(14), "SEC") &&
        is(nvmf_gv100_fixed_engine_name(15), "CE0") && is(nvmf_gv100_fixed_engine_name(23), "CE8") &&
        is(nvmf_gv100_fixed_engine_name(24), "UNKNOWN") && is(nvmf_gv100_fixed_engine_name(0x2d), "HOST13"));
  // GP100-GP10x read the same entry from their single replayable buffer; GM107 has no buffer.
  CHECK(nvmf_decode_fault_entry(nvmftest::chip(0x130), view, &f) && f.valid && f.address == 0x7abcde000ull);
  CHECK(!nvmf_decode_fault_entry(nvmftest::chip(0x117), view, &f));
}

void info_faults() {
  NvMemFifoMmuFault f;
  // GV100: 0x100e4c-0x100e5c, cleared at 0x100e60.
  RegisterModel bar0("bar0", 0x1000000);
  bar0.poke(0x100e4c, 0x00345002);
  bar0.poke(0x100e50, 0x1);
  bar0.poke(0x100e54, 0xabcde000u | (3u << 10) | 0x115);   // engine [8:0] = 0x115, aperture 3
  bar0.poke(0x100e58, 0x2);
  bar0.poke(0x100e5c, 0x00030003);                         // access 3 (prefetch), reason 3
  CHECK(nvmf_read_info_fault(nvmftest::chip(0x140), bar0, &f));
  CHECK(f.address == 0x100345000ull && f.address_aperture == 2 && f.instance == 0x2abcde000ull && f.instance_aperture == 3 &&
        f.engine == 0x115 && f.access == 3 && f.reason == 3 && is(f.reason_name, "VA_LIMIT_VIOLATION") && is(f.access_name, "VIRT_PREFETCH") &&
        !f.write() && f.valid);
  CHECK(nvmf_clear_info_fault(nvmftest::chip(0x140), bar0));
  CHECK(bar0.wrote_exactly({{0x100e60, 0x80000000u}}));
  // TU102: only while the status word's VALID is set; the clear goes to the status word.
  RegisterModel tu("tu", 0x1000000);
  tu.poke(0xb83094, 0x00000300);
  CHECK(!nvmf_read_info_fault(nvmftest::chip(0x162), tu, &f));
  CHECK(tu.read_count(0xb83088) == 0);
  tu.poke(0xb83094, 0x80000000u);
  tu.poke(0xb83080, 0x7000);
  tu.poke(0xb83088, 0x80);
  CHECK(nvmf_read_info_fault(nvmftest::chip(0x172), tu, &f) && f.address == 0x7000 && f.engine == 0x80 && is(f.engine_name, "BAR1"));
  CHECK(nvmf_clear_info_fault(nvmftest::chip(0x172), tu) && tu.wrote_exactly({{0xb83094, 0x80000000u}}));
  tu.set_dead(true);
  CHECK(!nvmf_read_info_fault(nvmftest::chip(0x162), tu, &f));
  // No registers: before GV100, and GSP-only chips.
  CHECK(!nvmf_info_fault_registers(nvmftest::chip(0x130)).has_value());
  CHECK(!nvmf_info_fault_registers(nvmftest::chip(0x180)).has_value());
  CHECK(!nvmf_read_info_fault(nvmftest::chip(0x130), bar0, &f) && !nvmf_clear_info_fault(nvmftest::chip(0x180), bar0));
  CHECK(nvmf_info_fault_registers(nvmftest::chip(0x162)).value().info1 == 0xb83090);
  CHECK(!nvmf_decode_info_fault(nvmftest::chip(0x130), 0, 0, 0, 0, 0, &f));
}

void status() {
  const NvMemFifoFaultStatus s = nvmf_decode_fault_status(0xd000a305u);
  CHECK(s.dropped == 0x05 && s.replayable_pending && s.non_replayable_pending && !s.replayable_error && !s.non_replayable_error);
  CHECK(!s.replayable_overflow && s.non_replayable_overflow && !s.replayable_getptr_corrupted && s.non_replayable_getptr_corrupted);
  CHECK(s.busy_type == 1 && s.busy && s.info_valid);
  const NvMemFifoFaultStatus z = nvmf_decode_fault_status(0x00001400u);
  CHECK(z.dropped == 0 && z.replayable_error && z.replayable_overflow && !z.busy && !z.info_valid && z.busy_type == 0);
  CHECK(is(nvmf_dropped_fault_name(0), "BAR1_PHYS") && is(nvmf_dropped_fault_name(7), "OTHER_VIRT") && is(nvmf_dropped_fault_name(8), "UNKNOWN"));
}

}  // namespace

int main() {
  nv50_decode();
  nv50_readout();
  fault_units();
  fault_entries();
  info_faults();
  status();
  return nvmftest::report("NvMemFifoFaultTest");
}
