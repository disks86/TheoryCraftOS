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

// The init script ("devinit") interpreter of the NVIDIA video BIOS (docs/Hardware/Nvidia/VideoBios.InitOpcodes.md, the generated opcode
// table of VideoBios.DevinitSpec.md, and VideoBios.md section 7): the execute flags with the condition flag saved across SUB and
// SUB_DIRECT, the register address modifiers and the GT215 partition filter, the VGA port and I2C bus rules, the condition, macro, XLAT
// and TMDS tables, every opcode of the specification, the parse-only walk, the boot-script sequence and the IED script 0 run after a POST.
//
// Where the opcode needs something outside BAR0 (an I2C bus, a DisplayPort AUX channel, the framebuffer for COMPUTE_MEM, a PLL whose
// programming another document owns, the PMU) it goes through INvVbiosScriptHost; a service the host does not have stops the script with
// Unsupported, as do the opcodes the document says a driver cannot carry out (FUNCTION, BREAK, the display-method opcodes, the
// virtual-strap opcodes, NV_REG_ARRAY_REITERATE, TSOSC, the NV1 opcodes). Nothing is ever skipped silently: the two opcodes section 3
// tells a driver to skip (0x92, 0xaa) are counted in the result.
//
// One interpreter runs one script at a time; it is not synchronized (the caller owns the GPU while scripts run).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosBoot.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDcb.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDcbTables.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDisplayTables.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosGpio.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosInitOpcodes.generated.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPanel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPll.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosTokens.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosVga.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware {
namespace nv_vbios {

enum class NvVbiosHostStatus : uint8_t {
  Ok,
  Failed,        // the transfer happened and failed (NACK, AUX error, mutex taken): a condition opcode sets "skip"
  Unavailable,   // the host cannot do this at all: the script stops with Unsupported
};

// The services an opcode may need beyond BAR0. Every method has a default that reports Unavailable, so a host implements only what its
// board has.
class INvVbiosScriptHost {
 public:
  // One I2C transaction on CCB entry `bus` (0 - 0x7f, already resolved) with 7-bit `address`: write `out`, then, when `in` is not empty,
  // a repeated start and a read of in.size() bytes (a plain read when `out` is empty).
  virtual NvVbiosHostStatus i2c_transfer(uint8_t bus, uint8_t address, ConstByteView out, ByteView in) {
    (void)bus, (void)address, (void)out, (void)in;
    return NvVbiosHostStatus::Unavailable;
  }
  // One DPCD byte through the output's AUX channel.
  virtual NvVbiosHostStatus aux_read(const NvVbiosDcbOutput& output, uint32_t address, uint8_t* value) {
    (void)output, (void)address, (void)value;
    return NvVbiosHostStatus::Unavailable;
  }
  virtual NvVbiosHostStatus aux_write(const NvVbiosDcbOutput& output, uint32_t address, uint8_t value) {
    (void)output, (void)address, (void)value;
    return NvVbiosHostStatus::Unavailable;
  }
  // The framebuffer aperture for COMPUTE_MEM (nullptr: none).
  virtual INvVbiosFramebuffer* framebuffer() { return nullptr; }
  // A PLL that NvVbiosPll leaves to the family unit (program_pll gave Unsupported): `by_type` names a limits type, else `key` is the
  // register.
  virtual NvVbiosHostStatus program_pll(bool by_type, uint32_t key, uint32_t khz) {
    (void)by_type, (void)key, (void)khz;
    return NvVbiosHostStatus::Unavailable;
  }
  // PMU hardware mutex `id` (0x9b, 0x9c) and PMU routine (0x9d) through Falcon.md's PMU interface.
  virtual NvVbiosHostStatus pmu_obtain_mutex(uint32_t id) {
    (void)id;
    return NvVbiosHostStatus::Unavailable;
  }
  virtual NvVbiosHostStatus pmu_release_mutex(uint32_t id) {
    (void)id;
    return NvVbiosHostStatus::Unavailable;
  }
  virtual NvVbiosHostStatus pmu_exec_routine(uint8_t routine, uint32_t argument) {
    (void)routine, (void)argument;
    return NvVbiosHostStatus::Unavailable;
  }
  // The privilege level of the following register transactions (0xad: 0, 0xae: 3).
  virtual NvVbiosHostStatus set_priv_level(uint8_t level) {
    (void)level;
    return NvVbiosHostStatus::Unavailable;
  }
 protected:
  INvVbiosScriptHost() = default;
  INvVbiosScriptHost(const INvVbiosScriptHost&) = default;
  INvVbiosScriptHost& operator=(const INvVbiosScriptHost&) = default;
  ~INvVbiosScriptHost() = default;
};

// An I2C host over the GPU's own bit-banged buses (CCB types 0, 4 and 5). AUX and the I2C engines are DisplayEvo's.
class NvVbiosBitBangScriptHost : public INvVbiosScriptHost {
 public:
  NvVbiosBitBangScriptHost(const NvVbiosRom& rom, const NvVbiosCcbTable& ccb, const NvVbiosBmp* bmp, driver::IRegisterSpace& bar0,
                           driver::ITimeSource& time, NvVbiosGpioGeneration generation)
      : rom_(rom), ccb_(ccb), bmp_(bmp), bar0_(bar0), time_(time), generation_(generation) {}
  NvVbiosHostStatus i2c_transfer(uint8_t bus, uint8_t address, ConstByteView out, ByteView in) override;

 private:
  const NvVbiosRom& rom_;
  const NvVbiosCcbTable& ccb_;
  const NvVbiosBmp* bmp_;
  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  NvVbiosGpioGeneration generation_;
};

// Opcodes whose layout the sources disagree on (InitOpcodes 0x34, 0x59): Mainline = nouveau and envytools (0x34 with a u32 register,
// 12 + 2n bytes; 0x59 the 7-byte PLL_INDIRECT), Specification = the devinit specification (0x34 with a u16 register, 10 + 2n; 0x59
// IO_RESTRICT_PROG_WM, 15 + 4n). Which one real images use needs a hardware test.
enum class NvVbiosOpReading : uint8_t { Mainline, Specification };

// Everything the interpreter reads. Only rom, bar0, time and vga are required; a script that needs a missing part stops with Unsupported.
struct NvVbiosScriptEnvironment {
  const NvVbiosRom* rom = nullptr;
  driver::IRegisterSpace* bar0 = nullptr;
  driver::ITimeSource* time = nullptr;
  NvVbiosVga* vga = nullptr;
  uint16_t chipset = 0;            // PMC_BOOT_0 chipset
  uint8_t bios_major = 0;          // VBIOS major version (CONFIGURE_* and the ramcfg cache rule)
  const NvVbiosInitTable* init = nullptr;
  const NvVbiosBmp* bmp = nullptr;                 // BMP-only images: the two scripts, the memory tables of CONFIGURE_*
  const NvVbiosCcbTable* ccb = nullptr;            // I2C defaults and the bus-index check of 0x5a
  const NvVbiosConnectorTable* connectors = nullptr;
  const NvVbiosDpTable* dp_table = nullptr;
  const NvVbiosGpioTable* gpio_table = nullptr;
  NvVbiosGpio* gpio = nullptr;
  const NvVbiosPllContext* pll = nullptr;
  uint32_t pll_limits_pointer = 0;                 // BIT 'C' (0: the BMP's)
  const NvVbiosMemoryToken* memory = nullptr;      // BIT 'M': ramcfg and the XMEMSEL row size
  INvVbiosScriptHost* host = nullptr;
  NvVbiosOpReading reading_0x34 = NvVbiosOpReading::Mainline;
  NvVbiosOpReading reading_0x59 = NvVbiosOpReading::Mainline;
  // Nouveau's display reset around a VGA-enable write to port 0x3c3 on NV50 and later (InitOpcodes 0x69; not in the specification).
  bool nv50_vga_enable_sequence = true;
  // GENERIC_CONDITION 6 (the script must finish the TMDS VCO calibration itself: true when no other agent does it, as when a driver
  // runs the scripts) and 7 (the panel will not lose power: self refresh or captured supervisor scripts).
  bool finish_vco_calibration = true;
  bool panel_keeps_power = false;
};

enum class NvVbiosScriptStatus : uint8_t {
  Ok,
  UnknownOpcode,   // a byte the specification does not define: the script cannot be parsed further
  Truncated,       // an opcode or a table it reads runs past the image
  Unsupported,     // an opcode the driver cannot carry out, or a service the host or environment lacks
  BadOperand,      // an operand outside its table, a missing table, a data-buffer access out of bounds
  TooDeep,         // SUB / SUB_DIRECT / REPEAT nesting beyond kMaxNesting
  TooLong,         // more than kMaxSteps opcodes (a loop that never ends)
  PllFailed,       // pll_set found no limits or no coefficients
  MemoryFailed,    // COMPUTE_MEM's sizing failed
};
const char* script_status_name(NvVbiosScriptStatus status);

// Warnings the run noticed and went on from (the reference logs them).
inline constexpr uint32_t kScriptWarnNoHead = 1u << 0;          // the head modifier or a head-only register without a head (0 used)
inline constexpr uint32_t kScriptWarnNoOr = 1u << 1;            // the OR modifier or IO_OR without an OR (0 used)
inline constexpr uint32_t kScriptWarnNoLink = 1u << 2;          // the link modifier without a link
inline constexpr uint32_t kScriptWarnSuspiciousAddress = 1u << 3;   // bits outside 0x00fffffc after the modifiers
inline constexpr uint32_t kScriptWarnSelectorRange = 1u << 4;   // a RESTRICT selector at or past the value count (no write)
inline constexpr uint32_t kScriptWarnNoOutput = 1u << 5;        // an output-only bus (0xfe, 0xff) or TMDS selector without an output

struct NvVbiosScriptResult {
  NvVbiosScriptStatus status = NvVbiosScriptStatus::Ok;
  uint32_t offset = 0;             // where it stopped (the failing opcode), or 0
  uint8_t opcode = 0;
  uint32_t opcodes = 0;            // opcodes executed or walked
  uint32_t warnings = 0;
  uint32_t skipped_reserved = 0;   // 0x92 SPREAD and 0xaa VDT, skipped as section 3 says
  uint32_t zm_reg_indirect = 0, poll_i2c = 0;   // how often each reading of 0x5a was taken
  bool ok() const { return status == NvVbiosScriptStatus::Ok; }
};

// What a script runs for.
struct NvVbiosScriptTarget {
  const NvVbiosDcbOutput* output = nullptr;
  int head = -1;                   // -1: none (the boot scripts)
  int or_index = -1;               // -1: none
  uint8_t link = 0;                // SOR link mask (1 = A, 2 = B, 3 = both), 0 = none
};

class NvVbiosScriptInterpreter : public INvVbiosScriptRunner, public INvVbiosScriptCall {
 public:
  static constexpr uint32_t kMaxNesting = 16;
  static constexpr uint32_t kMaxSteps = 1u << 20;
  static constexpr uint32_t kBufferBytes = 256;

  explicit NvVbiosScriptInterpreter(const NvVbiosScriptEnvironment& environment) : env_(environment) {}

  // Runs the script at `address` (execute = 1).
  NvVbiosScriptResult run(uint32_t address, const NvVbiosScriptTarget& target = {});
  // The parse-only walk (execute = 0): every access suppressed, ends at the script's DONE.
  NvVbiosScriptResult parse(uint32_t address, const NvVbiosScriptTarget& target = {});
  // Script-table entry `index` (BMP-only images below 5.10: the two BMP scripts). BadOperand without it.
  NvVbiosScriptResult run_table_script(uint8_t index, const NvVbiosScriptTarget& target = {});

  // Section 4: script 0, 1, ... until a 0 pointer, then the private boot script at init table +0x0e when the table is at least 16 bytes;
  // the first failure ends the sequence. `parse_only` walks them instead.
  NvVbiosScriptResult run_boot_scripts(bool parse_only = false);

  // The script address of script-table entry `index`; false when there is none.
  [[nodiscard]] bool script_address(uint8_t index, uint16_t* address) const;
  // The length of the opcode at `address` (InitOpcodes section 2 with the readings above). False for an unknown opcode or one whose
  // length cannot be known (Truncated / BadOperand in *status).
  [[nodiscard]] bool opcode_length(uint32_t address, uint32_t* length, NvVbiosScriptStatus* status) const;

  // INvVbiosScriptRunner (the panel operation sequences) and INvVbiosScriptCall (the GK104 rammap scripts).
  [[nodiscard]] bool run_sub(uint8_t index, const NvVbiosDcbOutput& output, int head) override;
  [[nodiscard]] bool run_script(uint16_t script, const NvVbiosDcbOutput& output, int head) override;
  [[nodiscard]] bool run_script_at(uint32_t address) override;

  // The last run's result (for the interfaces above, which return only a bool).
  const NvVbiosScriptResult& last_result() const { return result_; }

 private:
  enum class End : uint8_t { Continue, Done, EndRepeat, Error };
  enum class Bus : uint8_t { Ok, None, Bad };

  NvVbiosScriptResult start(uint32_t address, const NvVbiosScriptTarget& target, uint8_t execute);
  End exec(uint32_t address);
  End step(uint32_t* offset);
  End fail(NvVbiosScriptStatus status, uint32_t offset);
  void warn(uint32_t bit) { result_.warnings |= bit; }

  // Execute flags (section 1).
  bool access() const { return execute_ == 0x01 || (execute_ & 0x05) == 0x05; }
  bool running() const { return (execute_ & 0x01) != 0; }
  void set_false() { execute_ |= 0x02; }
  void force_on() { execute_ |= 0x04; }
  void force_off() { execute_ &= static_cast<uint8_t>(~0x04u); }

  // ROM operand reads (opcode_length checked the opcode's bytes; 0 if a read still fails).
  uint8_t op8(uint32_t at) const;
  uint16_t op16(uint32_t at) const;
  uint32_t op32(uint32_t at) const;

  // Registers through the address modifiers and the partition filter (no access: reads give 0, writes are dropped).
  uint32_t address(uint32_t reg);
  bool partition_absent(uint32_t reg);
  uint32_t rd32(uint32_t reg);
  void wr32(uint32_t reg, uint32_t value);
  void mask32(uint32_t reg, uint32_t mask, uint32_t value) { wr32(reg, (rd32(reg) & mask) | value); }

  // VGA (section 1, "VGA port and indexed register access"). False for a port the generation does not map.
  int vga_head() const { return head_ < 0 ? 0 : head_; }
  uint16_t port(uint16_t p);
  [[nodiscard]] bool vga_rd(uint16_t p, uint8_t index, uint8_t* value);
  [[nodiscard]] bool vga_wr(uint16_t p, uint8_t index, uint8_t value);
  [[nodiscard]] bool port_rd(uint16_t p, uint8_t* value);
  [[nodiscard]] bool port_wr(uint16_t p, uint8_t value);

  // I2C: resolve a bus index operand; transfers through the host (Failed without traffic while the access test fails).
  Bus i2c_bus(uint8_t index, uint8_t* bus);
  NvVbiosHostStatus i2c(uint8_t bus, uint8_t addr8, ConstByteView out, ByteView in);
  NvVbiosHostStatus aux_rd(uint32_t address, uint8_t* value);
  NvVbiosHostStatus aux_wr(uint32_t address, uint8_t value);

  // Tables of the init table. False (with the status set) for a missing table or an entry outside the image.
  [[nodiscard]] bool condition(uint8_t index, bool* met, uint32_t at);
  [[nodiscard]] bool io_condition(uint8_t index, bool* met, uint32_t at);
  [[nodiscard]] bool io_flag_condition(uint8_t index, bool* met, uint32_t at);
  [[nodiscard]] bool xlat(uint8_t index, uint8_t value, uint8_t* out, uint32_t at);
  [[nodiscard]] bool tmds_register(uint8_t selector, uint32_t* reg);

  // Helpers of several opcodes. Each returns false after fail().
  [[nodiscard]] bool pll_set(bool by_type, uint32_t key, uint32_t khz, uint32_t at);
  [[nodiscard]] bool ramcfg(uint8_t* index, uint32_t at);
  [[nodiscard]] bool host_result(NvVbiosHostStatus status, uint32_t at, bool* ok);
  [[nodiscard]] bool stream_take(uint32_t mask, uint32_t width, uint32_t* value, uint32_t at);
  [[nodiscard]] bool stream_put8(uint8_t value, uint32_t at);
  [[nodiscard]] bool buffer_index(uint8_t offset, uint32_t bytes, uint32_t* index, uint32_t at);
  uint32_t buf32(uint32_t index) const;
  void set_buf32(uint32_t index, uint32_t value);
  [[nodiscard]] bool gpio_reset(uint32_t list, uint8_t count, bool include, uint32_t at);
  [[nodiscard]] bool gpio_reset_all(uint32_t at);
  [[nodiscard]] bool nested(uint32_t address, uint32_t at, bool keep_flag);
  void vga_enable_sequence();
  [[nodiscard]] bool wait_until(uint64_t timeout_us, uint64_t interval_us, bool* met, uint32_t at,
                                bool (NvVbiosScriptInterpreter::*test)(uint32_t, bool*, uint32_t), uint32_t argument);
  [[nodiscard]] bool test_condition(uint32_t index, bool* met, uint32_t at) { return condition(static_cast<uint8_t>(index), met, at); }
  [[nodiscard]] bool test_io_condition(uint32_t index, bool* met, uint32_t at);
  [[nodiscard]] bool test_poll_i2c(uint32_t at, bool* met, uint32_t unused);
  [[nodiscard]] bool test_poll_dpcd(uint32_t at, bool* met, uint32_t unused);
  End configure_memory(uint32_t at, uint8_t op);

  // The opcode groups.
  End op_core(uint8_t op, uint32_t at, uint32_t* offset);
  End op_buffer(uint8_t op, uint32_t at);
  End op_specification(uint8_t op, uint32_t at, uint32_t* offset);

  NvVbiosScriptEnvironment env_;
  NvVbiosScriptResult result_;
  uint8_t execute_ = 0;
  int head_ = -1, or_ = -1;
  uint8_t link_ = 0;
  const NvVbiosDcbOutput* output_ = nullptr;
  uint32_t nesting_ = 0, repeat_depth_ = 0;
  uint32_t repend_ = 0;
  bool partitions_read_ = false;
  uint32_t partitions_ = 0;
  bool ramcfg_cached_ = false;
  uint8_t ramcfg_ = 0;
  uint32_t stream_bit_ = 0;        // bit position of the data-buffer stream
  uint8_t buffer_[kBufferBytes] = {};
};

// Section 7 step 4 (I3): after a POST on NV50 and later, script 0 of the IED output entry of every DCB output, with that output, its OR
// (lowest bit of the OR mask) and its link mask, and no head. Outputs without an OR, without an IED entry (the specification's POST match),
// whose entry asks the driver to skip it, or without a script 0 are passed over (counted). The first failing script ends the run.
struct NvVbiosIedPostResult {
  NvVbiosScriptResult script;      // the failing script, or the last one run
  NvVbiosTableStatus table = NvVbiosTableStatus::Ok;   // a table error ends the run too
  uint32_t ran = 0, no_or = 0, no_entry = 0, driver_skip = 0, no_script = 0;
  bool ok() const { return script.ok() && table == NvVbiosTableStatus::Ok; }
};
NvVbiosIedPostResult run_ied_post_scripts(NvVbiosScriptInterpreter& interpreter, const NvVbiosRom& rom, const NvVbiosDcb& dcb,
                                          const NvVbiosIedTable& ied);

}  // namespace nv_vbios
}  // namespace hardware
