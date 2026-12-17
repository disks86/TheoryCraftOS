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

#include "Document/Pdf/Reader/PdfFunction.hpp"

#include "Graphics/Metafile/Geometry.hpp"
#include "Math/FloatMath.hpp"

namespace document::pdf {

namespace {

using graphics::metafile::dceil;
using graphics::metafile::dclamp;
using graphics::metafile::dfloor;

constexpr uint64_t kMaxSamples = 1u << 24;

double interpolate(double x, double x0, double x1, double y0, double y1) { return x1 == x0 ? y0 : y0 + (x - x0) * (y1 - y0) / (x1 - x0); }

double power(double base, double exponent) {
  if (exponent == 1) return base;
  if (exponent == 0) return 1;
  if (base > 0) return fmath::pow(base, exponent);
  if (base == 0) return 0;
  const double whole = dfloor(exponent);   // (a negative base has a power only for a whole exponent)
  if (whole != exponent) return 0;
  const double p = fmath::pow(-base, exponent);
  return static_cast<int64_t>(dclamp(whole, -1e15, 1e15)) % 2 != 0 ? -p : p;
}

}  // namespace

SharedPointer<Function> Function::parse(File& file, const Object& object, uint32_t depth) {
  allocators::IAllocator& allocator = file.allocator();
  const Object o = file.resolve(object);
  if (depth > kMaxDepth) return nullptr;
  SharedPointer<Function> f = SharedPointer<Function>::make(allocator, allocator);
  if (!f) [[unlikely]] return nullptr;
  if (o.is_name("Identity")) return f;
  if (const Array* several = o.as_array()) {
    if (several->count() == 0 || several->count() > kMaxOutputs) return nullptr;
    f->kind_ = Kind::Several;
    f->outputs_ = static_cast<uint32_t>(several->count());
    for (uint64_t i = 0; i < several->count(); ++i) {
      SharedPointer<Function> part = parse(file, (*several)[i], depth + 1);
      if (!part || part->outputs_ != 1 || (i != 0 && part->inputs_ != f->inputs_)) return nullptr;
      f->inputs_ = part->inputs_;
      if (!f->parts_.push_back(part)) [[unlikely]] return nullptr;
    }
    return f;
  }
  const Dictionary* d = o.as_dictionary();
  if (!d) return nullptr;
  const auto intervals = [&](StringView key, uint32_t limit, List<Interval>* out) {
    const Object a = file.get(d, key);
    const uint64_t count = a.is_array() ? a.as_array()->count() / 2 : 0;
    if (count > limit) return false;
    for (uint64_t i = 0; i < count; ++i)
      if (!out->push_back({file.get(a.as_array(), 2 * i).as_number(), file.get(a.as_array(), 2 * i + 1).as_number()})) [[unlikely]] return false;
    return true;
  };
  if (!intervals("Domain", kMaxInputs, &f->domain_) || !intervals("Range", kMaxOutputs, &f->range_) || f->domain_.count() == 0) return nullptr;
  f->inputs_ = static_cast<uint32_t>(f->domain_.count());
  f->outputs_ = static_cast<uint32_t>(f->range_.count());
  bool ok = false;
  switch (file.get(d, "FunctionType").as_int(-1)) {
    case 0: ok = f->parse_sampled(file, o); break;
    case 2: ok = f->parse_exponential(file, d); break;
    case 3: ok = f->parse_stitching(file, d, depth); break;
    case 4: ok = f->parse_calculator(file, o); break;
    default: break;
  }
  if (!ok) return nullptr;
  return f;
}

bool Function::parse_sampled(File& file, const Object& object) {
  kind_ = Kind::Sampled;
  const Dictionary* d = object.as_dictionary();
  if (outputs_ == 0 || !object.is_stream()) return false;
  const Object size = file.get(d, "Size");
  uint64_t total = outputs_;
  for (uint32_t i = 0; i < inputs_; ++i) {
    const int64_t n = size.is_array() ? file.get(size.as_array(), i).as_int() : size.as_int();
    if (n < 1 || static_cast<uint64_t>(n) > kMaxSamples / total) return false;
    sizes_[i] = static_cast<uint32_t>(n);
    total *= static_cast<uint64_t>(n);
  }
  const int64_t bits = file.get(d, "BitsPerSample").as_int();
  if (bits != 1 && bits != 2 && bits != 4 && bits != 8 && bits != 12 && bits != 16 && bits != 24 && bits != 32) return false;
  ByteBuffer raw(allocator_);
  if (!file.decode(object, &raw) || !samples_.resize(total)) [[unlikely]] return false;
  const ConstByteView data = raw.view();
  const double most = static_cast<double>((uint64_t{1} << bits) - 1);
  uint64_t held = 0, at = 0;
  int64_t have = 0;
  for (float& s : samples_.view()) {
    while (have < bits) {
      held = held << 8 | (at < data.size() ? data[at] : 0);
      ++at;
      have += 8;
    }
    have -= bits;
    s = static_cast<float>(static_cast<double>(held >> have & ((uint64_t{1} << bits) - 1)) / most);
  }
  const Object encode = file.get(d, "Encode"), decode = file.get(d, "Decode");
  for (uint32_t i = 0; i < inputs_; ++i)
    if (!values_.push_back(file.get(encode.as_array(), 2 * i).as_number(0)) || !values_.push_back(file.get(encode.as_array(), 2 * i + 1).as_number(sizes_[i] - 1.0))) [[unlikely]] return false;
  for (uint32_t i = 0; i < outputs_; ++i)
    if (!values_.push_back(file.get(decode.as_array(), 2 * i).as_number(range_[i].low)) || !values_.push_back(file.get(decode.as_array(), 2 * i + 1).as_number(range_[i].high))) [[unlikely]] return false;
  return true;
}

bool Function::parse_exponential(File& file, const Dictionary* d) {
  kind_ = Kind::Exponential;
  const Object c0 = file.get(d, "C0"), c1 = file.get(d, "C1");
  const uint64_t n = c0.is_array() ? c0.as_array()->count() : c1.is_array() ? c1.as_array()->count() : 1;
  if (inputs_ != 1 || n == 0 || n > kMaxOutputs) return false;
  outputs_ = static_cast<uint32_t>(n);
  for (uint32_t i = 0; i < n; ++i)
    if (!values_.push_back(file.get(c0.as_array(), i).as_number(0))) [[unlikely]] return false;
  for (uint32_t i = 0; i < n; ++i)
    if (!values_.push_back(file.get(c1.as_array(), i).as_number(1))) [[unlikely]] return false;
  exponent_ = file.get(d, "N").as_number(1);
  return true;
}

bool Function::parse_stitching(File& file, const Dictionary* d, uint32_t depth) {
  kind_ = Kind::Stitching;
  const Object functions = file.get(d, "Functions"), bounds = file.get(d, "Bounds"), encode = file.get(d, "Encode");
  const uint64_t count = functions.is_array() ? functions.as_array()->count() : 0;
  if (inputs_ != 1 || count == 0 || count > 4096) return false;
  for (uint64_t i = 0; i < count; ++i) {
    SharedPointer<Function> part = parse(file, (*functions.as_array())[i], depth + 1);
    if (!part || part->inputs_ != 1 || part->outputs_ == 0 || (i != 0 && part->outputs_ != parts_[0]->outputs_)) return false;
    if (!parts_.push_back(part)) [[unlikely]] return false;
  }
  outputs_ = parts_[0]->outputs_;
  for (uint64_t i = 0; i + 1 < count; ++i)
    if (!values_.push_back(file.get(bounds.as_array(), i).as_number())) [[unlikely]] return false;
  for (uint64_t i = 0; i < count; ++i)
    if (!values_.push_back(file.get(encode.as_array(), 2 * i).as_number(0)) || !values_.push_back(file.get(encode.as_array(), 2 * i + 1).as_number(1))) [[unlikely]] return false;
  return true;
}

bool Function::parse_calculator(File& file, const Object& object) {
  kind_ = Kind::Calculator;
  if (outputs_ == 0 || !object.is_stream()) return false;
  ByteBuffer text(allocator_);
  if (!file.decode(object, &text)) [[unlikely]] return false;
  Parser parser(allocator_, text.view());
  Object open;
  return parser.next(&open, false) && open.is_keyword("{") && parse_block(parser, 0);
}

bool Function::parse_block(Parser& parser, uint32_t depth) {
  using Op = Instruction::Op;
  struct Name {
    StringView name;
    Op op;
  };
  static constexpr Name kNames[] = {
      {"abs", Op::Abs}, {"add", Op::Add}, {"and", Op::And}, {"atan", Op::Atan}, {"bitshift", Op::Bitshift}, {"ceiling", Op::Ceiling}, {"copy", Op::Copy}, {"cos", Op::Cos},
      {"cvi", Op::Cvi}, {"cvr", Op::Cvr}, {"div", Op::Div}, {"dup", Op::Dup}, {"eq", Op::Eq}, {"exch", Op::Exch}, {"exp", Op::Exp}, {"floor", Op::Floor}, {"ge", Op::Ge},
      {"gt", Op::Gt}, {"idiv", Op::Idiv}, {"index", Op::Index}, {"le", Op::Le}, {"ln", Op::Ln}, {"log", Op::Log}, {"lt", Op::Lt}, {"mod", Op::Mod}, {"mul", Op::Mul},
      {"ne", Op::Ne}, {"neg", Op::Neg}, {"not", Op::Not}, {"or", Op::Or}, {"pop", Op::Pop}, {"roll", Op::Roll}, {"round", Op::Round}, {"sin", Op::Sin}, {"sqrt", Op::Sqrt},
      {"sub", Op::Sub}, {"truncate", Op::Truncate}, {"xor", Op::Xor}};
  if (depth > 32) return false;
  // Where the last two blocks { ... } start: each begins with a jump that `if` and `ifelse` fill in.
  uint64_t blocks[2] = {UINT64_MAX, UINT64_MAX};
  Object o;
  while (code_.count() < kMaxCode && parser.next(&o, false)) {
    Instruction i;
    if (o.is_number() || o.kind() == Object::Kind::Boolean) {
      i.value = o.is_number() ? o.as_number() : o.as_bool();
      i.whole = !o.is_number() || o.is_integer();
      if (!o.is_number()) i.op = o.as_bool() ? Op::True : Op::False;
    } else if (o.is_keyword("{")) {
      blocks[0] = blocks[1];
      blocks[1] = code_.count();
      i.op = Op::Jump;
      if (!code_.push_back(i) || !parse_block(parser, depth + 1)) return false;
      continue;
    } else if (o.is_keyword("}")) {
      return true;
    } else if (o.is_keyword("if")) {
      if (blocks[1] == UINT64_MAX) return false;
      code_[blocks[1]].op = Op::If;
      code_[blocks[1]].target = static_cast<uint32_t>(code_.count());
      continue;
    } else if (o.is_keyword("ifelse")) {
      // <condition> [If: to the second block] first [Jump: to the end] second
      if (blocks[0] == UINT64_MAX) return false;
      code_[blocks[0]].op = Op::If;
      code_[blocks[0]].target = static_cast<uint32_t>(blocks[1] + 1);
      code_[blocks[1]].op = Op::Jump;
      code_[blocks[1]].target = static_cast<uint32_t>(code_.count());
      continue;
    } else {
      bool known = false;
      for (const Name& n : kNames)
        if (o.is_keyword(n.name)) {
          i.op = n.op;
          known = true;
          break;
        }
      if (!known) return false;
    }
    if (!code_.push_back(i)) [[unlikely]] return false;
  }
  return false;   // (no closing brace)
}

void Function::evaluate(const double* in, double* out) const {
  double x[kMaxInputs] = {};
  for (uint32_t i = 0; i < inputs_; ++i) {
    x[i] = in[i];
    if (i < domain_.count()) x[i] = dclamp(x[i], domain_[i].low, domain_[i].high);
  }
  switch (kind_) {
    case Kind::Identity: out[0] = x[0]; return;
    case Kind::Several:
      for (uint32_t i = 0; i < outputs_; ++i) parts_[i]->evaluate(in, out + i);
      return;
    case Kind::Sampled: run_sampled(x, out); break;
    case Kind::Exponential: {
      const double p = power(x[0], exponent_);
      for (uint32_t i = 0; i < outputs_; ++i) out[i] = values_[i] + p * (values_[outputs_ + i] - values_[i]);
      break;
    }
    case Kind::Stitching: {
      const uint64_t count = parts_.count();
      uint64_t k = 0;
      while (k + 1 < count && x[0] >= values_[k]) ++k;
      const double low = k == 0 ? domain_[0].low : values_[k - 1], high = k + 1 == count ? domain_[0].high : values_[k];
      const double e0 = values_[count - 1 + 2 * k], e1 = values_[count + 2 * k];
      const double t = interpolate(x[0], low, high, e0, e1);
      parts_[k]->evaluate(&t, out);
      break;
    }
    case Kind::Calculator: run_calculator(x, out); break;
  }
  for (uint32_t i = 0; i < outputs_ && i < range_.count(); ++i) out[i] = dclamp(out[i], range_[i].low, range_[i].high);
}

// Linear between the samples around the point, in every dimension.
void Function::run_sampled(const double* in, double* out) const {
  uint64_t base[kMaxInputs], step[kMaxInputs];
  double part[kMaxInputs];
  uint64_t stride = outputs_;
  for (uint32_t i = 0; i < inputs_; ++i) {
    const double last = sizes_[i] - 1.0;
    const double e = dclamp(interpolate(in[i], domain_[i].low, domain_[i].high, values_[2 * i], values_[2 * i + 1]), 0, last);
    uint64_t k = static_cast<uint64_t>(e);
    if (k + 1 >= sizes_[i] && k > 0) --k;
    part[i] = e - static_cast<double>(k);
    base[i] = k * stride;
    step[i] = sizes_[i] > 1 ? stride : 0;
    stride *= sizes_[i];
  }
  for (uint32_t o = 0; o < outputs_; ++o) {
    double sum = 0;
    for (uint32_t corner = 0; corner < 1u << inputs_; ++corner) {
      double weight = 1;
      uint64_t at = o;
      for (uint32_t i = 0; i < inputs_; ++i) {
        const bool up = corner >> i & 1;
        weight *= up ? part[i] : 1 - part[i];
        at += base[i] + (up ? step[i] : 0);
      }
      if (weight != 0) sum += weight * static_cast<double>(samples_[at]);
    }
    const uint64_t decode = 2 * (inputs_ + uint64_t{o});
    out[o] = values_[decode] + sum * (values_[decode + 1] - values_[decode]);
  }
}

void Function::run_calculator(const double* in, double* out) const {
  using Op = Instruction::Op;
  struct Value {
    double v = 0;
    bool boolean = false;
  };
  Value stack[kStack];
  uint32_t n = 0;
  bool good = true;
  for (uint32_t i = 0; i < outputs_; ++i) out[i] = 0;
  const auto push = [&](double v, bool boolean = false) {
    if (n >= kStack) good = false;
    else stack[n++] = {v == v ? dclamp(v, -1e300, 1e300) : 0, boolean};
  };
  const auto pop = [&]() -> Value {
    if (n == 0) {
      good = false;
      return {};
    }
    return stack[--n];
  };
  const auto whole = [](double v) { return static_cast<int64_t>(dclamp(v, -2147483648.0, 2147483647.0)); };
  for (uint32_t i = 0; i < inputs_; ++i) push(in[i]);
  for (uint64_t pc = 0; pc < code_.count() && good; ++pc) {
    const Instruction& c = code_[pc];
    switch (c.op) {
      case Op::Push: push(c.value); break;
      case Op::True: push(1, true); break;
      case Op::False: push(0, true); break;
      case Op::If:
        if (pop().v == 0) pc = uint64_t{c.target} - 1;   // (blocks lie ahead: the program only goes forward)
        break;
      case Op::Jump:
        if (c.target <= pc) good = false;   // (a block that no `if` follows)
        else pc = uint64_t{c.target} - 1;
        break;
      case Op::Dup: {
        const Value a = pop();
        push(a.v, a.boolean);
        push(a.v, a.boolean);
        break;
      }
      case Op::Pop: pop(); break;
      case Op::Exch: {
        const Value b = pop(), a = pop();
        push(b.v, b.boolean);
        push(a.v, a.boolean);
        break;
      }
      case Op::Copy: {
        const int64_t k = whole(pop().v);
        if (k < 0 || k > n || n + k > kStack) good = false;
        else
          for (int64_t j = 0; j < k; ++j, ++n) stack[n] = stack[n - static_cast<uint32_t>(k)];
        break;
      }
      case Op::Index: {
        const int64_t k = whole(pop().v);
        if (k < 0 || k >= n) good = false;
        else {
          const Value a = stack[n - 1 - static_cast<uint32_t>(k)];
          push(a.v, a.boolean);
        }
        break;
      }
      case Op::Roll: {
        const int64_t j = whole(pop().v), k = whole(pop().v);
        if (k < 0 || k > n) {
          good = false;
          break;
        }
        if (k < 2) break;
        const uint32_t size = static_cast<uint32_t>(k), by = static_cast<uint32_t>(((j % k) + k) % k);
        Value turned[kStack];
        for (uint32_t t = 0; t < size; ++t) turned[(t + by) % size] = stack[n - size + t];
        for (uint32_t t = 0; t < size; ++t) stack[n - size + t] = turned[t];
        break;
      }
      case Op::Abs: { const double a = pop().v; push(a < 0 ? -a : a); break; }
      case Op::Neg: push(-pop().v); break;
      case Op::Ceiling: push(dceil(pop().v)); break;
      case Op::Floor: push(dfloor(pop().v)); break;
      case Op::Round: push(dfloor(pop().v + 0.5)); break;
      case Op::Cvi:
      case Op::Truncate: { const double a = pop().v; push(a < 0 ? dceil(a) : dfloor(a)); break; }
      case Op::Cvr: break;
      case Op::Sqrt: { const double a = pop().v; push(a > 0 ? fmath::sqrt(a) : 0); break; }
      case Op::Sin: push(fmath::sin(graphics::metafile::radians(graphics::metafile::dmod(pop().v, 360)))); break;
      case Op::Cos: push(fmath::cos(graphics::metafile::radians(graphics::metafile::dmod(pop().v, 360)))); break;
      case Op::Ln: { const double a = pop().v; push(a > 0 ? fmath::ln(a) : 0); break; }
      case Op::Log: { const double a = pop().v; push(a > 0 ? fmath::ln(a) / 2.302585092994045684 : 0); break; }
      case Op::Not: {
        const Value a = pop();
        push(a.boolean ? a.v == 0 : static_cast<double>(~whole(a.v)), a.boolean);
        break;
      }
      default: {   // everything that takes two
        const Value vb = pop(), va = pop();
        const double a = va.v, b = vb.v;
        const bool boolean = va.boolean && vb.boolean;
        switch (c.op) {
          case Op::Add: push(a + b); break;
          case Op::Sub: push(a - b); break;
          case Op::Mul: push(a * b); break;
          case Op::Div: push(b == 0 ? 0 : a / b); break;
          case Op::Idiv: push(whole(b) == 0 ? 0 : static_cast<double>(whole(a) / whole(b))); break;
          case Op::Mod: push(whole(b) == 0 ? 0 : static_cast<double>(whole(a) % whole(b))); break;
          case Op::Exp: push(power(a, b)); break;
          case Op::Atan: {
            const double angle = graphics::metafile::datan2(a, b) * 180 / graphics::metafile::kPi;
            push(angle < 0 ? angle + 360 : angle);
            break;
          }
          case Op::Bitshift: {
            const int64_t by = whole(b);
            const uint32_t v = static_cast<uint32_t>(whole(a));
            push(static_cast<int32_t>(by >= 32 || by <= -32 ? 0 : by >= 0 ? v << by : v >> -by));
            break;
          }
          case Op::And: push(static_cast<double>(whole(a) & whole(b)), boolean); break;
          case Op::Or: push(static_cast<double>(whole(a) | whole(b)), boolean); break;
          case Op::Xor: push(static_cast<double>(whole(a) ^ whole(b)), boolean); break;
          case Op::Eq: push(a == b, true); break;
          case Op::Ne: push(a != b, true); break;
          case Op::Lt: push(a < b, true); break;
          case Op::Le: push(a <= b, true); break;
          case Op::Gt: push(a > b, true); break;
          case Op::Ge: push(a >= b, true); break;
          default: good = false; break;
        }
      }
    }
  }
  if (!good) return;
  for (uint32_t i = 0; i < outputs_ && i < n; ++i) out[outputs_ - 1 - i] = stack[n - 1 - i].v;
}

}  // namespace document::pdf
