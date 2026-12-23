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

// The Ethos-U command stream (docs/Hardware/Arm/EthosU.md 10.2-10.5, 17): a writer that packs commands for one device, the validator that walks a
// stream (untrusted bytes) and bounds every memory access it makes per region, and the submit-time check of a job's region buffers against that result.
//
//   List<uint32_t> words(allocator);
//   EthosUStreamWriter writer(words, Product::U65);
//   writer.set(cmd::kNpuSetIfmRegion, 1);
//   writer.address(cmd::kNpuSetIfmBase0, 0x1000);
//   ...
//   writer.stop();
//   if (writer.error() != WriterError::None) [[unlikely]] return ...;
//
// The validator is the gate before the hardware: the device runs it on every stream it is about to start, whoever built it, and refuses what it cannot
// bound. It is stricter than Linux's (17) where the document leaves a hole: NPU_OP_BRANCH, NPU_OP_RESIZE, U85 matmul (weights from IFM2), indexed DMA,
// an internal DMA source, OFM transpose and reverse, the U55 custom DMA and user-defined commands are refused; every field an operation's bounds depend on
// must have been set earlier in the same stream (the parameter registers keep whatever the previous job left, so "unset" means "unknown"); every weight
// and scale stream the device reads is bounded, not only stream 0; and the alignment rules of 9.2 are enforced. Where the document gives two readings of
// a field (the U85 DMA strides: a stride between rows, or a skip after a row as on U65), the bound covers both.
#pragma once
#include <stdint.h>
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUCommands.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUIdentity.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::ethos_u {

inline constexpr uint32_t kStreamRegions = 8;
inline constexpr uint16_t kStopMaskDefault = 0xFFFF;   // 10.2: Mesa and Vela end with NPU_OP_STOP 0xffff
inline constexpr uint32_t kU85LutBytes = 2048;         // 11.3: the U85 LUT memory, every configuration

// The device's entry for a command code, or nullptr when the device has no such command (EthosU.Commands.md, Arm's definitions; U55.md 7).
const cmd::CommandInfo* command_info(Product product, uint16_t code);
constexpr bool is_cmd1(uint16_t code) { return (code & 0x4000) != 0; }
constexpr uint32_t command_word(uint16_t code, uint16_t param) { return uint32_t{code} | (uint32_t{param} << 16); }

// ------------------------------------------------------------------------------------------------------------------------------------ writer

enum class WriterError : uint8_t {
  None,
  OutOfMemory,
  UnknownCommand,   // the device has no such command, or the code's CMD0/CMD1 form does not match the call
  ReservedBits,     // a parameter or payload bit the device's command does not define
  AddressTooWide,   // above 40 bits, or above 32 bits on the U55 (11.9)
  Refused,          // a command the validator refuses (NPU_OP_RESIZE, NPU_OP_BRANCH, U55 user-defined): a stream must not contain it
};
const char* writer_error_name(WriterError error);

// Appends the commands of one stream to a word list. Parameter commands are sticky in the hardware (10.2), so set()/set1()/address() skip a command whose
// value is the one this writer last wrote; forget() drops that knowledge (after a path where the hardware state is not known). The first error is
// remembered and every later call does nothing: check error() once at the end.
class EthosUStreamWriter {
 public:
  EthosUStreamWriter(List<uint32_t>& words, Product product);
  EthosUStreamWriter(const EthosUStreamWriter&) = delete;
  EthosUStreamWriter& operator=(const EthosUStreamWriter&) = delete;

  // An operation (codes 0x000-0x013): always written.
  void op(uint16_t code, uint16_t param = 0);
  // A CMD0 parameter command (0x100-0x1ff).
  void set(uint16_t code, uint16_t param);
  // A CMD1 command with its 16-bit parameter and 32-bit payload (scales, scalars, lengths without an address extension).
  void set1(uint16_t code, uint16_t param, uint32_t payload);
  // A CMD1 address, stride or length: bits 31:0 in the payload, bits 39:32 in parameter bits 7:0 (10.2).
  void address(uint16_t code, uint64_t value);
  // NPU_OP_STOP: the last command of every stream.
  void stop(uint16_t mask = kStopMaskDefault) { op(cmd::kNpuOpStop, mask); }
  void forget();

  WriterError error() const { return error_; }
  Product product() const { return product_; }
  uint64_t words() const { return words_.count() - start_; }

 private:
  bool admit(uint16_t code, uint16_t param, uint32_t payload, bool cmd1);
  void put(uint32_t word);
  static int32_t slot(uint16_t code);

  List<uint32_t>& words_;
  Product product_;
  uint64_t start_;
  WriterError error_ = WriterError::None;
  uint64_t cache_[512] = {};
  uint64_t cached_[8] = {};
};

// --------------------------------------------------------------------------------------------------------------------------------- validator

enum class StreamError : uint8_t {
  None,
  BadLength,         // empty, not a multiple of 4 bytes, or above 16 MiB (9.2)
  ReservedHeader,    // header bits 13:10 not 0, or a control value other than CMD0/CMD1 (10.2)
  UnknownCommand,    // a code the device does not have
  ReservedBits,      // a parameter or payload bit the device's command does not define
  Truncated,         // a CMD1 whose payload lies past the end
  MissingStop,       // the last command is not NPU_OP_STOP
  EarlyStop,         // an NPU_OP_STOP before the last command
  Refused,           // NPU_OP_RESIZE, NPU_OP_BRANCH, U55 user-defined commands or custom_dma_cs
  Unset,             // an operation depends on a parameter this stream has not set
  BadField,          // a field value the document does not define (format 2/3, 64-bit precision, stride 4, pooling or elementwise mode, ...)
  Unsupported,       // defined but not boundable here: U85 matmul, indexed DMA, internal DMA source, transpose, reverse, storage "none" on a used map
  NegativeExtent,    // the IFM the kernel, stride and padding imply has no element
  Misaligned,        // an alignment rule of 9.2
  OutOfRange,        // an access past the device's address width (40 bits; 32 on the U55), or an internal destination past the internal memory
  BadLayout,         // U55/U65: IFM2_IB_START <= IFM_IB_END <= AB_START <= the SHRAM banks does not hold (11.3)
  NhwcTiles,         // U55/U65: an NHWC map that uses a tile other than 0 (9.3)
};
const char* stream_error_name(StreamError error);

// What the device the stream is for allows. From the Identity of the device (stream_target()).
struct StreamTarget {
  Product product = Product::U65;
  uint32_t shram_bytes = 0;       // U55/U65: SHRAM of one core; U85: 0
  uint8_t weight_decoders = 1;    // U85: CONFIG.num_wd; U55/U65: 1
  uint8_t cores = 1;              // U65-512: 2
};
StreamTarget stream_target(const Identity& identity);

struct StreamCheck {
  StreamError error = StreamError::None;
  uint32_t word = 0;                        // index of the word the error is at (or the operation it was found at)
  uint16_t code = 0;                        // its command code
  uint32_t commands = 0, operations = 0;    // commands; compute operations and DMA starts
  uint64_t region_end[kStreamRegions] = {};   // highest byte an access touches, plus 1, per region
  uint8_t used = 0;                         // bit n: region n is accessed
  uint8_t written = 0;                      // bit n: region n is written (an OFM, a DMA destination)
  uint16_t stop_mask = 0;
};

// Walks a stream. The state lives in the object (4 KiB, too much for a kernel stack): keep one per device and call check() under the device's lock.
class EthosUStreamValidator {
 public:
  explicit EthosUStreamValidator(const StreamTarget& target) : target_(target) {}
  EthosUStreamValidator(const EthosUStreamValidator&) = delete;
  EthosUStreamValidator& operator=(const EthosUStreamValidator&) = delete;

  // True when the stream passes; `out` holds the bounds either way (as far as the walk got) and the error.
  [[nodiscard]] bool check(ConstByteView stream, StreamCheck* out);
  const StreamTarget& target() const { return target_; }

  struct State {
    uint64_t value[512];     // param << 32 | payload for CMD1, param for CMD0, by slot()
    uint64_t set[8];         // bit per slot
  };

 private:
  StreamTarget target_;
  State state_ = {};
};

// ------------------------------------------------------------------------------------------------------------------------------ submit check

enum class SubmitError : uint8_t {
  None,
  SramTooLarge,       // the job asks for more SRAM than the device has (EINVAL in Linux)
  SramAndBuffer,      // a buffer bound to region 2 while the job uses SRAM (EINVAL)
  MissingBuffer,      // a region the stream accesses has no buffer (region 2: and does not fit the SRAM the job asked for) (EINVAL)
  UnusedBuffer,       // a buffer bound to a region the stream does not access (EINVAL)
  BufferTooSmall,     // a buffer smaller than the bytes the stream reaches in it (EOVERFLOW)
  StreamAsRegion,     // the command stream itself bound to a region (EINVAL)
  WriteOnReadPort,    // U55: a written region on a read-only port M1 configuration (11.9, REGIONCFG of 7.4)
};
const char* submit_error_name(SubmitError error);

// The buffers a job binds (17, drm_ethosu_job): one per region or none, the SRAM it uses, and whether a binding is the stream's own buffer.
struct RegionBinding {
  uint64_t bytes[kStreamRegions] = {};
  uint8_t bound = 0;              // bit n: region n has a buffer
  uint8_t stream_buffer = 0;      // bit n: region n's buffer is the command stream
  uint64_t sram_bytes = 0;        // what the job uses of the SRAM (region 2), 0: none
};

// `device_sram` is the SoC SRAM the device owns (0 without one); `region_config` the REGIONCFG the core programs (two bits per region; 2 and 3 are port
// M1 on U55/U65). Reports the region the error is about.
[[nodiscard]] SubmitError check_submit(const StreamCheck& stream, const RegionBinding& job, uint64_t device_sram, Product product, uint32_t region_config,
                                       uint32_t* region = nullptr);

}  // namespace hardware::ethos_u
