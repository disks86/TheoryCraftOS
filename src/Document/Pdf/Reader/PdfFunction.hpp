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

// The functions of PDF (ISO 32000-1, 7.10): tables of samples (type 0), exponential interpolation (2), functions put together piece by piece (3) and PostScript
// calculator functions (4). Colour spaces, shadings and soft masks are defined with them.
#pragma once
#include "Document/Pdf/Reader/PdfFile.hpp"
#include "Utility/UniquePointer.hpp"

namespace document::pdf {

class Function {
 public:
  static constexpr uint32_t kMaxInputs = 8, kMaxOutputs = 32;

  explicit Function(allocators::IAllocator& allocator) : allocator_(allocator), domain_(allocator), range_(allocator), samples_(allocator), values_(allocator), parts_(allocator), code_(allocator) {}

  // Null if the object is no function (damaged, or too deeply nested), or memory ran out. An array of functions with one output each makes one with several.
  static SharedPointer<Function> parse(File& file, const Object& object, uint32_t depth = 0);

  uint32_t inputs() const { return inputs_; }
  uint32_t outputs() const { return outputs_; }
  // `in` has inputs() values, `out` room for outputs(); values outside the domain and the range are brought inside.
  void evaluate(const double* in, double* out) const;

 private:
  enum class Kind : uint8_t { Identity, Sampled, Exponential, Stitching, Calculator, Several };
  struct Interval {
    double low = 0, high = 1;
  };
  struct Instruction {
    enum class Op : uint8_t {
      Push, If,   // If: goes to `target` when the condition is false
      Jump,
      Abs, Add, And, Atan, Bitshift, Ceiling, Copy, Cos, Cvi, Cvr, Div, Dup, Eq, Exch, Exp, False, Floor, Ge, Gt, Idiv, Index, Le, Ln, Log, Lt, Mod, Mul, Ne, Neg,
      Not, Or, Pop, Roll, Round, Sin, Sqrt, Sub, True, Truncate, Xor
    } op = Op::Push;
    bool whole = false;   // the number pushed is an integer
    double value = 0;
    uint32_t target = 0;
  };
  static constexpr uint32_t kMaxDepth = 8, kMaxCode = 1u << 16, kStack = 100;

  bool parse_sampled(File& file, const Object& object);
  bool parse_exponential(File& file, const Dictionary* d);
  bool parse_stitching(File& file, const Dictionary* d, uint32_t depth);
  bool parse_calculator(File& file, const Object& object);
  bool parse_block(Parser& parser, uint32_t depth);
  void run_sampled(const double* in, double* out) const;
  void run_calculator(const double* in, double* out) const;

  allocators::IAllocator& allocator_;
  Kind kind_ = Kind::Identity;
  uint32_t inputs_ = 1, outputs_ = 1;
  List<Interval> domain_, range_;
  // Sampled: the samples as 0 to 1, the first input running fastest; values_ holds /Encode then /Decode. Exponential: C0 then C1. Stitching: /Bounds then /Encode.
  List<float> samples_;
  uint32_t sizes_[kMaxInputs] = {};
  List<double> values_;
  double exponent_ = 1;
  List<SharedPointer<Function>> parts_;
  List<Instruction> code_;
};

}  // namespace document::pdf
