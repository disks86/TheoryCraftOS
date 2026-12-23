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

// PMPEG, the MPEG-2 IDCT / motion-compensation engine of NV31, NV34, NV36 and every Curie chip (docs/Hardware/Nvidia/NV30NV40.md sections
// 5 "PMPEG", 13 "PMPEG", 14, 15 "Reset and power gating"):
//   - the init sequence, with the wait for STATUS bit 0, and the engine reset through PMC ENABLE bit 1;
//   - the three engine variants of section 1: the single-context NV31 engine and the NV40 engine (one channel owns the engine at a time:
//     claim() / release()), and the NV44 engine with a 1056-byte context per channel bound through RAMFC + 0x54 (create_context());
//   - the interrupt half: the DMA-object methods of class 0x3174 (0x0190 command, 0x01a0 data, 0x01b0 image) trap with type 0x10 and are
//     carried out here from the DMA object in instance memory; a type-0x20 trap of method 0 is the object bind; SYNC, FETCH_DONE and the
//     ERROR bit are reported with ERROR_STATUS, ERROR_CMD and the two error addresses;
//   - unloading a channel's context (NV44) and stopping the engine for suspend.
//
// Threads: initialize, claim, create/destroy_context and suspend run under the device's channel lock; interrupt() runs in the interrupt
// routine (it reads instance memory through Nv30Instmem::read32, which takes no lock: the device holds the instance-memory lock across the
// interrupt thread half, which is where the unit calls it).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Fifo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Instmem.hpp"

namespace hardware::nv_nv30 {

// PMPEG INTR bits (section 5).
inline constexpr uint32_t kNv30MpegIntrSync = 1u << 0;
inline constexpr uint32_t kNv30MpegIntrFetchDone = 1u << 8;
inline constexpr uint32_t kNv30MpegIntrError = 1u << 16;
inline constexpr uint32_t kNv30MpegIntrUnknown20 = 1u << 20;
inline constexpr uint32_t kNv30MpegIntrFifoErr = 1u << 24;
// The trap types of 0x00b230.
inline constexpr uint32_t kNv30MpegTrapMethod = 0x10;
inline constexpr uint32_t kNv30MpegTrapBind = 0x20;
// The class 0x3174 methods that trap.
inline constexpr uint32_t kNv30MpegDmaCmd = 0x0190;
inline constexpr uint32_t kNv30MpegDmaData = 0x01a0;
inline constexpr uint32_t kNv30MpegDmaImage = 0x01b0;
// NV44 context (section 13): 264 words, the word at 0x78 = 0x02001ec1.
inline constexpr uint32_t kNv30MpegContextBytes = 1056;
inline constexpr uint32_t kNv30MpegContextConfigOffset = 0x78;
inline constexpr uint32_t kNv30MpegConfigInit = 0x02001ec1;

// A DMA object as the trap handler reads it (section 13): linear (word 0 bit 13), base = (word2 & 0xfffff000) | word0 >> 20, size =
// word1 + 1, target = word0 bits 17:16 (VRAM 0, PCI 2, AGP 3).
struct Nv30MpegDma {
  uint32_t base = 0;
  uint64_t size = 0;
  uint32_t target = 0;
};
// Decodes the three words; empty for an object that is not linear or names target 1 (no such target).
[[nodiscard]] Optional<Nv30MpegDma> nv30_mpeg_decode_dma(uint32_t word0, uint32_t word1, uint32_t word2);

// Why a trapped method was not carried out.
enum class Nv30MpegTrapFault : uint8_t {
  None,
  UnknownMethod,     // a type-0x10 trap of a method that is not one of the three DMA methods
  UnknownType,       // a trap type other than 0x10 and 0x20 (or 0x20 of a method other than 0)
  BadObject,         // the instance is outside instance memory, the object is not linear, or names no target
  ImageNotVram,      // DMA_IMAGE naming a GART object: the image buffer is VRAM only
};

// One pass of the interrupt half.
struct Nv30MpegReport {
  uint32_t intr = 0;            // INTR & INTR_EN as read, all acknowledged
  uint32_t trap_type = 0;       // 0x00b230
  uint32_t trap_method = 0;     // 0x00b234
  uint32_t trap_data = 0;       // 0x00b238
  bool trap_handled = false;    // the FIFO_ERR bit was a method this unit carries out
  Nv30MpegTrapFault fault = Nv30MpegTrapFault::None;
  Nv30MpegDma dma{};            // the object the trap programmed
  bool sync = false;
  bool fetch_done = false;
  bool error = false;           // INTR bit 16: the four error registers below
  uint32_t error_status = 0, error_cmd = 0, error_mmio_address = 0, error_memory_address = 0;
  uint32_t unhandled = 0;       // bits no part of the procedure handled (INTR bit 20, an unhandled trap)
  bool device_gone = false;
};

class Nv30Mpeg {
 public:
  Nv30Mpeg() = default;
  Nv30Mpeg(const Nv30Mpeg&) = delete;
  Nv30Mpeg& operator=(const Nv30Mpeg&) = delete;

  // The init sequence of section 13. Unsupported on a chip without PMPEG (NV30, NV35); Timeout when STATUS bit 0 stays set for 2 s, in
  // which case fetching is off and INTR_EN is 0 again.
  [[nodiscard]] Nv30Status initialize(const Nv30Chip& chip, driver::IRegisterSpace& bar0, Nv30Instmem& instmem, driver::ITimeSource& time);
  bool ready() const { return instmem_ != nullptr; }
  // INTR_EN = 0 and fetching off; forgets the owner (the NV44 contexts stay with their channels).
  void shutdown();
  // Section 15: clears and sets PMC ENABLE bit 1, then runs the init sequence again. The owner of a single-context engine is kept.
  [[nodiscard]] Nv30Status reset(driver::ITimeSource& time);

  // NV31 / NV40 engines: the one channel that may use the engine. Busy when another channel owns it; Unsupported on an NV44 engine
  // (every channel has a context) and on a chip without PMPEG.
  [[nodiscard]] Nv30Status claim(uint32_t channel);
  void release(uint32_t channel);
  // The owner, or 32 when none.
  uint32_t owner() const { return owner_; }

  // NV44 engines: allocates the channel's 1056-byte context (zeroed, word 0x78 = 0x02001ec1) and binds it through RAMFC + 0x54 with
  // `fifo`. Returns its instance address. Unsupported on the other engines; empty-handed (OutOfMemory) when instance memory is full.
  [[nodiscard]] Nv30Status create_context(uint32_t channel, Nv30Fifo& fifo, uint32_t* instance);
  // Unloads the context (0xb32c bit 0 cleared; 0xb318 bit 31 cleared when it names this context; 0xb32c bit 0 set again), unbinds it
  // from RAMFC and frees it.
  [[nodiscard]] Nv30Status destroy_context(uint32_t channel, uint32_t instance, Nv30Fifo& fifo);

  // The PMPEG half of the interrupt handler (section 13 trap procedure, section 14 acknowledge). False when nothing was pending or BAR0
  // reads all-ones (report->device_gone).
  bool interrupt(Nv30MpegReport* report);
  // STATUS bit 0 clear within 2 s.
  [[nodiscard]] Nv30Status wait_idle(driver::ITimeSource& time);
  // Suspend (section 15 step 4): fetching off, the engine idle, interrupts masked. Timeout leaves fetching off.
  [[nodiscard]] Nv30Status suspend(driver::ITimeSource& time);

 private:
  [[nodiscard]] Nv30Status run_init(driver::ITimeSource& time);
  [[nodiscard]] bool handle_dma_method(uint32_t method, uint32_t data, Nv30MpegReport* out);

  Nv30Chip chip_{};
  driver::IRegisterSpace* bar0_ = nullptr;
  Nv30Instmem* instmem_ = nullptr;
  uint32_t owner_ = kNv30Channels;
};

}  // namespace hardware::nv_nv30
