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

// What the compiler produces and the VM runs: a stack machine. Each function is a FunctionCode - a list of instructions with their constants, its
// nested functions, and what the VM needs to set up a call (how many variable slots, which hold the parameters).
#pragma once
#include "ObjectContainer/List.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/String.hpp"
#include "Script/Value.hpp"

namespace script {

enum class Opc : uint8_t {
  // constants
  PushUndef, PushHole, PushNull, PushTrue, PushFalse, PushNum, PushStr, PushInt, PushThis, NewTarget,
  // the stack
  Pop, Dup, Dup2, DupX1, DupX2, Swap,
  // variables: GetVar/SetVar b = how many functions out, a = slot (SetVar leaves the value on the stack); globals by name constant a
  GetVar, SetVar, GetGlobal, SetGlobal, TypeofGlobal, DeclareGlobal,
  // properties: [obj] -> ..., by name constant a or by a key on the stack
  GetProp, SetProp, GetElem, SetElem, DeleteProp, DeleteElem, GetMethod, GetMethodElem,
  // calls: [fn, this, args...] a = argument count; the Spread forms take [fn, this, argsArray]; New takes [fn, placeholder, args...]
  Call, CallSpread, New, NewSpread,
  // operators
  Add, Sub, Mul, Div, Mod, Pow, BitAnd, BitOr, BitXor, Shl, Shr, UShr, Eq, Ne, StrictEq, StrictNe, Lt, Gt, Le, Ge, In, InstanceOf,
  Not, Neg, Plus, BitNot, Typeof, Void, Inc, Dec, ToNumber, ToStr,
  // jumps (a = target); the Keep forms leave the value when they jump and drop it when they do not
  Jump, JumpIfFalse, JumpIfTrue, JumpIfFalseKeep, JumpIfTrueKeep, JumpIfNotNullishKeep,
  // functions and objects
  Closure, Return, Throw, NewObject, DefineProp, SetLiteralProto, DefineElem, DefineAccessor, DefineAccessorElem, NewArray, ArrayPush, ArraySpread, ObjectSpread,
  // loops over keys / values: Start turns [value] into [iterator]; IterNext (a = where to go at the end) takes [iterator] and gives [value]
  ForInStart, ForOfStart, IterNext,
  // exceptions: TryBegin (a = the handler) starts catching; TryEnd stops; the handler is entered with the exception on the stack
  TryBegin, TryEnd,
  // at the start of a catch clause: if the exception on the stack is the completion of a generator's return(), jump to a (the finally block, then the throw goes on)
  CheckReturn,
  // async functions: [value] -> (the function is suspended until the value is settled; then the result, or a throw, takes the place of the value)
  Await,
  // generators: [value] -> (the generator is suspended; the value goes to whoever called next(); the argument of the next next() takes its place)
  Yield,
  // [iterator] -> (): calls the return() of an iterator that is left early (b = 1: an exception is on its way, so one thrown by return() is dropped)
  IterClose,
  // a = slot, b = how many Envs out: the let / const / class variable there is in its temporal dead zone (until it is initialized)
  TdzMark,
  // block scopes whose variables closures capture: PushEnv (a = variables) makes a new Env inside the current one, PopEnv leaves it, CopyEnv replaces the
  // current one with a copy (a `for (let ...)` loop gives each iteration its own variables)
  PushEnv, PopEnv, CopyEnv,
  // [] -> [value]: what the iterator that just finished returned (the value of `yield*`)
  IterReturn,
  // before the Call of `eval(...)` (b = argument count): if the function about to be called is the real eval, the call is a direct eval of the scope in
  // eval_scopes[a]: the source is compiled to run in the variables of the function that calls it
  EvalScope,
};

// What the 16 spare bits of GetVar / SetVar say: 0 plain; kConstAssign (SetVar of a const: a TypeError); n >= kChecked: the variable is let / const / class and
// may be in its temporal dead zone (n - kChecked is the constant holding its name, for the message).
constexpr uint16_t kConstAssign = 1, kChecked = 2;

struct Instr {
  Opc op;
  uint8_t b;
  uint16_t unused;
  int32_t a;
};

// The variables a direct eval can see: the functions that enclose the call (innermost first) with their bindings, as the compiler had them at the call.
struct EvalBinding {
  uint32_t name_at, name_len, import_at, import_len;   // into EvalScope::text
  uint32_t slot, level;
  bool lexical, is_const;
};
struct EvalFrame {
  uint32_t first, count;   // the bindings
  uint32_t env_count;      // how many block Envs were open
  bool strict, arrow, global;
};
struct EvalScope {
  explicit EvalScope(allocators::IAllocator& a) : frames(a), bindings(a), text(a) {}
  List<EvalFrame> frames;
  List<EvalBinding> bindings;
  String text;
};

// The source place (line and column) of each instruction, kept as the places where it changes: most instructions are at the place of the one before.
class LineTable {
 public:
  explicit LineTable(allocators::IAllocator& a) : runs_(a) {}
  // The instructions from number `at` on (after all that were added) are at this line and column. False if memory ran out.
  [[nodiscard]] bool add(uint32_t at, uint32_t line, uint32_t column = 0) {
    if (runs_.count() > 0 && runs_[runs_.count() - 1].line == line && runs_[runs_.count() - 1].column == column) return true;
    return runs_.push_back(Run{at, line, column});
  }
  // The line of an instruction; 0 when there is none.
  uint32_t line_of(uint64_t at) const {
    const Run* r = run_of(at);
    return r ? r->line : 0;
  }
  // The line and column of an instruction (0 and 0 when there are none).
  void place_of(uint64_t at, uint32_t* line, uint32_t* column) const {
    const Run* r = run_of(at);
    *line = r ? r->line : 0;
    *column = r ? r->column : 0;
  }
  void shrink_to_fit() { runs_.shrink_to_fit(); }

 private:
  struct Run {
    uint32_t first, line, column;
  };
  const Run* run_of(uint64_t at) const {
    uint64_t low = 0, high = runs_.count();   // (the runs below `low` begin at or before `at`, those from `high` on after it)
    while (low < high) {
      const uint64_t middle = low + (high - low) / 2;
      const bool before = runs_[middle].first <= at;
      low = before ? middle + 1 : low;
      high = before ? high : middle;
    }
    return low > 0 ? &runs_[low - 1] : nullptr;
  }
  List<Run> runs_;
};

struct FunctionCode {
  explicit FunctionCode(allocators::IAllocator& a) : allocator(a), code(a), lines(a), constants(a), children(a), eval_scopes(a) {}
  ~FunctionCode() {
    for (uint64_t i = 0; i < eval_scopes.count(); ++i) {
      eval_scopes[i]->~EvalScope();
      allocator.deallocate(eval_scopes[i]);
    }
  }
  FunctionCode(const FunctionCode&) = delete;
  FunctionCode& operator=(const FunctionCode&) = delete;
  // The function is compiled: its lists do not grow any more.
  void shrink_to_fit() {
    code.shrink_to_fit();
    lines.shrink_to_fit();
    constants.shrink_to_fit();
    children.shrink_to_fit();
    eval_scopes.shrink_to_fit();
  }
  allocators::IAllocator& allocator;
  List<Instr> code;
  LineTable lines;
  List<Value> constants;                // numbers and (interned) strings
  uint32_t constants_seen = 0;          // (the collector: constants before this were marked by an earlier collection and are old)
  List<FunctionCode*> children;         // the functions made inside this one
  List<EvalScope*> eval_scopes;         // the calls of eval(...) in it (see Opc::EvalScope)
  uint32_t slot_count = 0;              // variables (parameters first)
  uint32_t param_count = 0;
  uint32_t expected_args = 0;           // the function's length: the parameters before the first default value or rest parameter
  int32_t arguments_slot = -1;          // where `arguments` goes, if the function uses it
  int32_t self_slot = -1;               // where a named function expression finds itself
  bool is_arrow = false, has_rest = false, is_async = false, is_generator = false;
  bool mapped_arguments = false;        // sloppy mode with plain parameters: arguments[i] and the i-th parameter are one variable
  bool strict = false;                  // strict mode code: `this` is not made the global object, failed writes and deletes throw, assigning to an undeclared name is an error
  bool library = false;                 // the host's own scripts (the preludes): Object.defineProperty leaves a property configurable unless told otherwise
  JsString* name = nullptr;
  SharedPointer<String> source;         // the script this function was written in (shared by all its functions; null: the host's own code, or a function the parser made up)
  uint32_t source_start = 0, source_length = 0;   // where the function is in it: what Function.prototype.toString gives
  uint32_t script_id = 0;               // the script it was written in (Vm::add_script; 0: the host's own code, or not known)
  uint32_t jit_id = 0;                  // what the JIT calls this function (0: not looked at yet)
  uint8_t jit_state = 0;                // 0 not looked at, 1 can be compiled, 2 cannot (see VmJit.hpp)
};

}  // namespace script
