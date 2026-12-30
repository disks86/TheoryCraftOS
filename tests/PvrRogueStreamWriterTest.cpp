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

// PvrRogueStreamWriter (the user-mode side of PowerVrRogue.KernelStreams.md): every stream kind on cores with and without the conditional entries
// and the uAPI quirks, written and read back through the kernel's process_stream, each member landing where it was set; the layout by hand for one
// stream; the refusals; an allocation failure at every point.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFwif.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueStreamWriter.hpp"
#include "DmaArena.hpp"

using namespace hardware;
using namespace hardware::pvr_rogue;
using streams::StreamKind;

static int g_failed = 0;
static int g_checks = 0;
#define CHECK(...) do { ++g_checks; if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

drivertest::DmaArena g_arena(4ull << 20);

constexpr StreamKind kKinds[] = {StreamKind::Geom, StreamKind::Frag, StreamKind::Compute, StreamKind::Transfer, StreamKind::StaticRenderContext,
                                 StreamKind::StaticComputeContext};

uint8_t byte_at(uint32_t offset, uint32_t seed) { return static_cast<uint8_t>(offset * 13u + seed * 5u + 1u); }

// The members a kind carries, each once (main and extension entries; FRAG's isp_oclqry_stride has one of each), and whether a value set for it
// reaches the firmware on `info`: a main entry present on the core, or an extension entry present whose bit the core sends (its uAPI quirk, inside
// the header's valid mask).
struct Member {
  uint32_t offset;
  uint32_t bytes;
  streams::EntryKind kind;
  bool reaches;
};
std::vector<Member> members(StreamKind kind, const PvrRogueDeviceInfo& info) {
  std::vector<Member> out;
  auto add = [&](const streams::Entry& entry, bool reaches) {
    for (Member& m : out) {
      if (m.offset == entry.offset) {
        CHECK(m.bytes == entry.bytes && m.kind == entry.kind);
        m.reaches = m.reaches || reaches;
        return;
      }
    }
    out.push_back({entry.offset, entry.bytes, entry.kind, reaches});
  };
  const streams::StreamDef& def = streams::kStreams[static_cast<uint32_t>(kind)];
  for (uint32_t i = 0; i < def.main_count; ++i) add(streams::kEntries[def.main_first + i], stream_entry_present(streams::kEntries[def.main_first + i], info));
  for (uint32_t h = 0; h < def.header_count; ++h) {
    const streams::HeaderType& header = streams::kHeaders[def.header_first + h];
    for (uint32_t b = 0; b < header.bit_count; ++b) {
      const streams::HeaderBit& bit = streams::kBits[header.bit_first + b];
      const bool sent = has_uapi_quirk(info, bit.quirk) && (bit.mask & header.valid_mask) != 0;
      for (uint32_t e = 0; e < bit.entry_count; ++e) {
        const streams::Entry& entry = streams::kEntries[bit.entry_first + e];
        add(entry, sent && stream_entry_present(entry, info));
      }
    }
  }
  return out;
}

// Sets every member, writes, processes, and compares the destination byte for byte: the members that reach the firmware hold their values, all
// other bytes are zero.
void round_trip(StreamKind kind, const PvrRogueDeviceInfo& info, uint32_t seed, bool sends_extension) {
  ByteBuffer out(g_arena);
  PvrRogueStreamWriter writer(kind, info);
  const uint32_t dest_bytes = stream_dest_bytes(kind);
  std::vector<uint8_t> want(dest_bytes, 0);
  bool sets = true;
  for (const Member& m : members(kind, info)) {
    CHECK(writer.present(m.offset) == m.reaches);
    std::vector<uint8_t> bytes(m.bytes);
    for (uint32_t b = 0; b < m.bytes; ++b) bytes[b] = byte_at(m.offset + b, seed);
    bool ok;
    if (m.kind == streams::EntryKind::Array) {
      ok = writer.set_array(m.offset, ConstByteView(bytes.data(), bytes.size()));
    } else {
      uint64_t v = 0;
      for (uint32_t b = 0; b < m.bytes; ++b) v |= uint64_t{bytes[b]} << (8 * b);
      ok = writer.set(m.offset, v);
      sets = sets && writer.value(m.offset) == (ok ? v : 0);
    }
    sets = sets && ok == m.reaches;
    if (m.reaches) memcpy(want.data() + m.offset, bytes.data(), m.bytes);
  }
  CHECK(sets);
  CHECK(writer.write(out) == GpuStatus::Ok);
  std::vector<uint8_t> dest(dest_bytes, 0xEE);
  CHECK(process_stream(kind, info, out.view(), ByteView(dest.data(), dest.size())) == GpuStatus::Ok);
  CHECK(dest == want);
  if (dest != want) {
    for (uint32_t i = 0; i < dest_bytes; ++i)
      if (dest[i] != want[i]) {
        printf("  kind %u: first difference at 0x%X (%02X, want %02X)\n", static_cast<uint32_t>(kind), i, dest[i], want[i]);
        break;
      }
  }
  // main_stream_len: the end of the main entries; the padding word 0.
  uint32_t length = 0, padding = 1;
  memcpy(&length, out.view().data(), 4);
  memcpy(&padding, out.view().data() + 4, 4);
  CHECK(length >= 8 && length <= out.size() && padding == 0 && (length == out.size()) == !sends_extension);
}

PvrRogueDeviceInfo every_feature() {
  PvrRogueDeviceInfo info;
  for (Feature f : {Feature::ClusterGrouping, Feature::ComputeMortonCapable, Feature::GpuMulticoreSupport, Feature::IspZlsD24S8PackingOglMode,
                    Feature::S7TopInfrastructure, Feature::Tessellation, Feature::TpuDmGlobalRegisters, Feature::VdmDrawindirect,
                    Feature::VdmObjectLevelLls, Feature::ZlsSubtile})
    info.set(f);
  info.set(Feature::FbcdcAlgorithm, 2);   // REQUIRES_FB_CDC_ZLS_SETUP
  return info;
}

void test_round_trips() {
  PvrRogueDeviceInfo plain;
  PvrRogueDeviceInfo full = every_feature();
  PvrRogueDeviceInfo queue = every_feature();
  queue.set(Feature::CdmControlStreamFormat, 2);   // the CDM user-mode queue entries instead of the stream base
  PvrRogueDeviceInfo brn49927;
  brn49927.set(Quirk::Brn49927);
  PvrRogueDeviceInfo full49927 = every_feature();
  full49927.set(Quirk::Brn49927);
  uint32_t seed = 0;
  for (StreamKind kind : kKinds) {
    const bool extended = kind == StreamKind::Geom || kind == StreamKind::Frag || kind == StreamKind::Compute;
    round_trip(kind, plain, ++seed, false);
    round_trip(kind, full, ++seed, false);
    round_trip(kind, queue, ++seed, false);
    round_trip(kind, brn49927, ++seed, extended);
    round_trip(kind, full49927, ++seed, extended);
  }
}

uint32_t le32(ConstByteView v, uint32_t at) {
  uint32_t x = 0;
  memcpy(&x, v.data() + at, 4);
  return x;
}
uint64_t le64(ConstByteView v, uint32_t at) {
  uint64_t x = 0;
  memcpy(&x, v.data() + at, 8);
  return x;
}

// GEOM on a plain core, by hand from the KernelStreams table: 8 header bytes, vdm_ctrl_stream_base, tpu_border_colour_table, ppp_ctrl, te_psg,
// vdm_context_resume_task0_size, view_idx (40 bytes). With BRN49927: header 0 bit 0 and regs.tpu after it.
void test_geom_by_hand() {
  using G = fwif::RogueFwifCmdGeom;
  using R = fwif::RogueFwifGeomRegs;
  const uint32_t regs = G::regs.offset;
  PvrRogueDeviceInfo plain;
  PvrRogueStreamWriter w(StreamKind::Geom, plain);
  CHECK(w.set(regs + R::vdm_ctrl_stream_base.offset, 0x12'3456'7000ull) && w.set(regs + R::tpu_border_colour_table.offset, 0xAB'0000'0040ull));
  CHECK(w.set(regs + R::ppp_ctrl.offset, 0x11) && w.set(regs + R::te_psg.offset, 0x22) && w.set(regs + R::vdm_context_resume_task0_size.offset, 0x33));
  CHECK(w.set(regs + R::view_idx.offset, 4));
  ByteBuffer out(g_arena);
  CHECK(w.write(out) == GpuStatus::Ok && out.size() == 40);
  const ConstByteView v = out.view();
  CHECK(le32(v, 0) == 40 && le32(v, 4) == 0 && le64(v, 8) == 0x12'3456'7000ull && le64(v, 16) == 0xAB'0000'0040ull);
  CHECK(le32(v, 24) == 0x11 && le32(v, 28) == 0x22 && le32(v, 32) == 0x33 && le32(v, 36) == 4);
  // Absent on this core, and members the stream does not carry (flags, the HWRT address, padding).
  CHECK(!w.present(regs + R::vdm_draw_indirect0.offset) && !w.set(regs + R::vdm_draw_indirect0.offset, 1));
  CHECK(!w.present(regs + R::tpu.offset) && !w.set(regs + R::tpu.offset, 1));   // regs.tpu goes only in the BRN49927 header
  CHECK(!w.set(G::flags.offset, 1) && !w.set(0, 1) && !w.set(regs + 1, 1) && !w.present(G::flags.offset));
  // A u32 entry takes no value above 32 bits; a u64 entry is not an array.
  CHECK(!w.set(regs + R::ppp_ctrl.offset, 0x1'0000'0000ull) && w.value(regs + R::ppp_ctrl.offset) == 0x11);
  const uint8_t bytes[8] = {};
  CHECK(!w.set_array(regs + R::vdm_ctrl_stream_base.offset, ConstByteView(bytes, 8)));

  PvrRogueDeviceInfo quirk;
  quirk.set(Quirk::Brn49927);
  PvrRogueStreamWriter q(StreamKind::Geom, quirk);
  CHECK(q.set(regs + R::tpu.offset, 0x5A5A));
  CHECK(q.write(out) == GpuStatus::Ok && out.size() == 48);
  const ConstByteView e = out.view();
  CHECK(le32(e, 0) == 40 && le32(e, 40) == 0x1 && le32(e, 44) == 0x5A5A);
}

// FRAG arrays: a part of pbe_word set at an offset; out of range refused. FRAG on BRN47217 cannot be sent.
void test_frag_arrays_and_refusals() {
  using F = fwif::RogueFwifCmdFrag;
  using R = fwif::RogueFwifFragRegs;
  const uint32_t regs = F::regs.offset;
  PvrRogueDeviceInfo plain;
  PvrRogueStreamWriter w(StreamKind::Frag, plain);
  const uint8_t word[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  CHECK(w.set_array(regs + R::pbe_word.offset, ConstByteView(word, 8), 24));            // colour target 1, word 0
  CHECK(w.set_array(regs + R::pbe_word.offset, ConstByteView(word, 8), 184));           // the last word
  CHECK(!w.set_array(regs + R::pbe_word.offset, ConstByteView(word, 8), 185));          // past the member
  CHECK(!w.set_array(regs + R::pbe_word.offset, ConstByteView(word, 8), 0xFFFF'FFF0u));
  CHECK(!w.set(regs + R::pbe_word.offset, 1));                                           // an array takes no scalar
  CHECK(!w.set_array(regs + R::pbe_word.offset + 8, ConstByteView(word, 8)));            // not the start of an entry
  ByteBuffer out(g_arena);
  CHECK(w.write(out) == GpuStatus::Ok);
  std::vector<uint8_t> dest(F::kSize);
  CHECK(process_stream(StreamKind::Frag, plain, out.view(), ByteView(dest.data(), dest.size())) == GpuStatus::Ok);
  CHECK(memcmp(dest.data() + regs + R::pbe_word.offset + 24, word, 8) == 0 && memcmp(dest.data() + regs + R::pbe_word.offset + 184, word, 8) == 0);
  CHECK(dest[regs + R::pbe_word.offset + 32] == 0);

  PvrRogueDeviceInfo brn47217;
  brn47217.set(Quirk::Brn47217);
  PvrRogueStreamWriter refused(StreamKind::Frag, brn47217);
  out.clear();
  CHECK(out.put32(0xDEAD));
  CHECK(refused.write(out) == GpuStatus::Invalid && out.size() == 0);
  // GEOM on the same core is fine (BRN47217 is a FRAG quirk only).
  PvrRogueStreamWriter geom(StreamKind::Geom, brn47217);
  CHECK(geom.write(out) == GpuStatus::Ok && out.size() == 40);
  // An out-of-range kind.
  PvrRogueStreamWriter bad(StreamKind::Count, plain);
  CHECK(!bad.present(0x10) && !bad.set(0x10, 1) && bad.value(0x10) == 0 && bad.write(out) == GpuStatus::Invalid && out.size() == 0);
}

// Every allocation failing in turn: NoMemory and nothing left in `out`; then success.
void test_allocation_failures() {
  PvrRogueDeviceInfo quirk = every_feature();
  quirk.set(Quirk::Brn49927);
  for (StreamKind kind : kKinds) {
    PvrRogueStreamWriter w(kind, quirk);
    bool all = true;
    uint32_t n = 0;
    for (;; ++n) {
      ByteBuffer out(g_arena);
      g_arena.fail_after(n);
      const GpuStatus status = w.write(out);
      g_arena.clear_failures();
      if (status == GpuStatus::Ok) break;
      all = all && status == GpuStatus::NoMemory && out.size() == 0;
      if (n > 64) break;
    }
    CHECK(all && n <= 64);
  }
}

}  // namespace

int main() {
  test_round_trips();
  test_geom_by_hand();
  test_frag_arrays_and_refusals();
  test_allocation_failures();
  if (g_failed) {
    printf("PvrRogueStreamWriterTest: %d of %d checks failed\n", g_failed, g_checks);
    return 1;
  }
  printf("PvrRogueStreamWriterTest: all %d checks passed\n", g_checks);
  return 0;
}
