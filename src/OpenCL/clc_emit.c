/*
 * TheoryCraftOS - OpenCL C to SPIR-V compiler, part 2: SPIR-V emitter (src/OpenCL/clc_emit.c).
 *
 * One Vulkan compute module per __kernel. The ABI is described in clc.h and opencl_core.c:
 *   - storage buffer binding b: struct { int data[] } with ArrayStride 4
 *   - push constants: scalar/local arguments followed by the 16 system words
 *   - Workgroup memory: one i32[8192] pool holding __local variables and the
 *     per-invocation private region (priv_base + local_invocation_index * priv_stride)
 * All memory is addressed by bytes in the compiler and accessed as aligned i32 words.
 */
#include "clc_internal.h"
#include <stdarg.h>

/* ---- SPIR-V opcodes ------------------------------------------------------------------------------------------------------ */
enum {
  OpNop = 0, OpUndef = 1, OpName = 5, OpExtInstImport = 11, OpExtInst = 12, OpMemoryModel = 14, OpEntryPoint = 15, OpExecutionMode = 16,
  OpCapability = 17, OpTypeVoid = 19, OpTypeBool = 20, OpTypeInt = 21, OpTypeFloat = 22, OpTypeVector = 23,
  OpTypeArray = 28, OpTypeRuntimeArray = 29, OpTypeStruct = 30, OpTypePointer = 32, OpTypeFunction = 33,
  OpConstantTrue = 41, OpConstantFalse = 42, OpConstant = 43, OpConstantComposite = 44,
  OpFunction = 54, OpFunctionParameter = 55, OpFunctionEnd = 56,
  OpVariable = 59, OpLoad = 61, OpStore = 62, OpAccessChain = 65,
  OpDecorate = 71, OpMemberDecorate = 72, OpCompositeConstruct = 80, OpCompositeExtract = 81,
  OpConvertFToU = 109, OpConvertFToS = 110, OpConvertSToF = 111, OpConvertUToF = 112, OpUConvert = 113,
  OpSConvert = 114, OpFConvert = 115, OpBitcast = 124, OpSNegate = 126, OpFNegate = 127,
  OpIAdd = 128, OpFAdd = 129, OpISub = 130, OpFSub = 131, OpIMul = 132, OpFMul = 133, OpUDiv = 134,
  OpSDiv = 135, OpFDiv = 136, OpUMod = 137, OpSRem = 138, OpSMod = 139, OpFRem = 140, OpFMod = 141,
  OpLogicalEqual = 164, OpLogicalNotEqual = 165, OpLogicalOr = 166, OpLogicalAnd = 167, OpLogicalNot = 168,
  OpSelect = 169, OpIEqual = 170, OpINotEqual = 171, OpUGreaterThan = 172, OpSGreaterThan = 173,
  OpUGreaterThanEqual = 174, OpSGreaterThanEqual = 175, OpULessThan = 176, OpSLessThan = 177,
  OpULessThanEqual = 178, OpSLessThanEqual = 179, OpFOrdEqual = 180, OpFOrdNotEqual = 182,
  OpFOrdLessThan = 184, OpFOrdGreaterThan = 186, OpFOrdLessThanEqual = 188, OpFOrdGreaterThanEqual = 190,
  OpShiftRightLogical = 194, OpShiftRightArithmetic = 195, OpShiftLeftLogical = 196,
  OpBitwiseOr = 197, OpBitwiseXor = 198, OpBitwiseAnd = 199, OpNot = 200,
  OpControlBarrier = 224, OpMemoryBarrier = 225, OpAtomicLoad = 227, OpAtomicStore = 228,
  OpAtomicExchange = 229, OpAtomicCompareExchange = 230, OpAtomicIIncrement = 232, OpAtomicIDecrement = 233,
  OpAtomicIAdd = 234, OpAtomicISub = 235, OpAtomicSMin = 236, OpAtomicUMin = 237, OpAtomicSMax = 238,
  OpAtomicUMax = 239, OpAtomicAnd = 240, OpAtomicOr = 241, OpAtomicXor = 242,
  OpPhi = 245, OpLoopMerge = 246, OpSelectionMerge = 247, OpLabel = 248, OpBranch = 249,
  OpBranchConditional = 250, OpReturn = 253, OpReturnValue = 254
};
enum {
  DecoBlock = 2, DecoArrayStride = 6, DecoBuiltIn = 11, DecoNonWritable = 24, DecoBinding = 33,
  DecoDescriptorSet = 34, DecoOffset = 35
};
enum { BuiltInWorkgroupId = 26, BuiltInLocalInvocationId = 27, BuiltInGlobalInvocationId = 28, BuiltInLocalInvocationIndex = 29 };
enum { SCInput = 1, SCWorkgroup = 4, SCPushConstant = 9, SCStorageBuffer = 12 };
enum { SPACE_BUF = 0, SPACE_POOL = 1 };
enum { K_I = 0, K_F = 1, K_B = 2 };

#define MAX_BUFS 8
#define MAX_VEC 4
#define POOL_WORDS 8192u

typedef struct EType {
  int kind; /* K_I, K_F, K_B */
  int ncomp;
  int is_unsigned;
  int bytes; /* scalar storage width: 1, 2, 4 */
} EType;

typedef struct Val {
  EType t;
  uint32_t id;
} Val;

typedef struct Ptr {
  int space;
  int binding;
  uint32_t addr;
  Type *pointee;
} Ptr;

typedef struct VarInfo {
  char *name;
  Type *type;
  int is_ptr;
  int ptr_space;
  int ptr_binding;
  int binding_known;
  int space; /* SP_PRIVATE or SP_LOCAL for the slot */
  uint32_t offset;
  int is_image;
  int image_binding;
  int image_dim;
  int image_array;
  uint32_t image_meta; /* push word index of width, height, depth, flags/array, order/mips, type */
  int is_sampler;
  uint32_t sampler_meta; /* push word index, or 0xffffffff when the sampler is in the private slot at offset */
} VarInfo;

typedef struct EScope {
  struct EScope *parent;
  VarInfo vars[64];
  int nvars;
} EScope;

typedef struct LoopCtx {
  uint32_t brk, cont;
  struct LoopCtx *prev;
} LoopCtx;

typedef struct RetCtx {
  uint32_t cont;
  uint32_t flag_off;
  uint32_t result_off;
  Type *ret_type;
  int has_result;
  struct RetCtx *prev;
} RetCtx;

typedef struct Buf {
  uint32_t *data;
  size_t len, cap;
} Buf;

typedef struct KE {
  ClcProgram *prog;
  ProgramAst *ast;
  Arena *ast_arena;
  Function *fn;
  int failed;
  int line;
  uint32_t next_id;
  Buf decls, globals, deco, code;
  uint32_t id_void, id_bool, id_i32, id_f32;
  uint32_t vec_type[3][5];
  uint32_t id_true, id_false;
  struct { uint32_t type, id; uint32_t bits; } cvals[512];
  int nconsts;
  uint32_t id_ext;
  uint32_t id_array_rt, id_buf_struct, id_buf_ptr;
  uint32_t id_pool_inner, id_pool_array, id_pool_ptr, pool_var;
  uint32_t id_push_struct, id_push_ptr, id_push_i32_ptr, push_var, push_nwords;
  uint32_t id_ssbo_i32_ptr, id_wg_i32_ptr;
  uint32_t id_input_vec3_ptr, id_input_i32_ptr;
  uint32_t buf_vars[MAX_BUFS];
  int buf_readonly[MAX_BUFS];
  uint32_t builtin_global, builtin_local, builtin_group, builtin_lin;
  uint32_t interface_ids[32];
  int ninterface;
  uint32_t entry_id, entry_functype;
  uint32_t local_size_word_off;
  ClcKernel meta;
  uint32_t private_bytes;
  uint32_t static_local_bytes;
  uint32_t priv_base_addr;
  uint32_t cur_label;
  int cur_open;
  EScope *scope;
  LoopCtx *loops;
  RetCtx *ret;
  int inline_depth;
  const char *call_names[32];
  int ncall_names;
  uint32_t ins_count;
  uint32_t meta_count;
  ClcKernel *kernels;
  uint32_t *words;
  uint32_t word_total;
} KE;

/* ---- small buffers ------------------------------------------------------------------------------------------------------- */
static int buf_reserve(KE *k, Buf *b, size_t extra) {
  if (b->len + extra <= b->cap) return 1;
  size_t cap = b->cap ? b->cap * 2 : 256;
  while (cap < b->len + extra) cap *= 2;
  uint32_t *n = (uint32_t *)k->prog->alloc.alloc(k->prog->alloc.user, cap * sizeof(uint32_t));
  if (!n) return 0;
  for (size_t i = 0; i < b->len; ++i) n[i] = b->data[i];
  if (b->data) k->prog->alloc.free(k->prog->alloc.user, b->data);
  b->data = n;
  b->cap = cap;
  return 1;
}
static void bpush(KE *k, Buf *b, uint32_t w) {
  if (!buf_reserve(k, b, 1)) return;
  b->data[b->len++] = w;
}
static void bfree(KE *k, Buf *b) {
  if (b->data) k->prog->alloc.free(k->prog->alloc.user, b->data);
  b->data = 0;
  b->len = b->cap = 0;
}

static size_t strlen_e(const char *s) {
  size_t n = 0;
  while (s && s[n]) ++n;
  return n;
}
static int str_eq(const char *a, const char *b) {
  if (!a || !b) return 0;
  size_t i = 0;
  while (a[i] && a[i] == b[i]) ++i;
  return a[i] == 0 && b[i] == 0;
}
static int str_starts(const char *s, const char *p) {
  if (!s || !p) return 0;
  while (*p) { if (*s++ != *p++) return 0; }
  return 1;
}
static void eerr(KE *k, const char *msg) {
  if (k->failed) return;
  k->failed = 1;
  clc_logf(k->prog, "error: kernel %s line %d: %s\n", k->fn ? k->fn->name : "?", k->line, msg);
}
static uint32_t new_id(KE *k) { return k->next_id++; }

static void dop(KE *k, Buf *b, uint32_t op, int n, ...) {
  if (!buf_reserve(k, b, (size_t)n + 2)) return;
  uint32_t start = (uint32_t)b->len;
  bpush(k, b, 0);
  va_list ap;
  va_start(ap, n);
  for (int i = 0; i < n; ++i) bpush(k, b, va_arg(ap, uint32_t));
  va_end(ap);
  b->data[start] = (((uint32_t)(b->len - start)) << 16) | op;
  if (b == &k->code) {
    ++k->ins_count;
    if (k->ins_count > 400000) eerr(k, "kernel too large");
  }
}
static void eop(KE *k, uint32_t op, int n, ...) {
  if (!buf_reserve(k, &k->code, (size_t)n + 2)) return;
  uint32_t start = (uint32_t)k->code.len;
  bpush(k, &k->code, 0);
  va_list ap;
  va_start(ap, n);
  for (int i = 0; i < n; ++i) bpush(k, &k->code, va_arg(ap, uint32_t));
  va_end(ap);
  k->code.data[start] = (((uint32_t)(k->code.len - start)) << 16) | op;
  ++k->ins_count;
  if (k->ins_count > 400000) eerr(k, "kernel too large");
}

/* ---- types and constants ------------------------------------------------------------------------------------------------- */
static uint32_t t_int(KE *k) {
  if (!k->id_i32) {
    uint32_t id = new_id(k);
    dop(k, &k->decls, OpTypeInt, 3, id, 32, 1);
    k->id_i32 = id;
  }
  return k->id_i32;
}
static uint32_t t_float(KE *k) {
  if (!k->id_f32) {
    uint32_t id = new_id(k);
    dop(k, &k->decls, OpTypeFloat, 2, id, 32);
    k->id_f32 = id;
  }
  return k->id_f32;
}
static uint32_t t_bool(KE *k) {
  if (!k->id_bool) {
    uint32_t id = new_id(k);
    dop(k, &k->decls, OpTypeBool, 1, id);
    k->id_bool = id;
  }
  return k->id_bool;
}
static uint32_t t_void(KE *k) {
  if (!k->id_void) {
    uint32_t id = new_id(k);
    dop(k, &k->decls, OpTypeVoid, 1, id);
    k->id_void = id;
  }
  return k->id_void;
}
static uint32_t t_vector(KE *k, int kind, int n) {
  if (n < 2 || n > 4) return 0;
  uint32_t *slot = &k->vec_type[kind][n];
  if (!*slot) {
    uint32_t elem = kind == K_F ? t_float(k) : kind == K_B ? t_bool(k) : t_int(k);
    uint32_t id = new_id(k);
    dop(k, &k->decls, OpTypeVector, 3, id, elem, (uint32_t)n);
    *slot = id;
  }
  return *slot;
}
static uint32_t spv_type(KE *k, EType t) {
  if (t.ncomp > 1) return t_vector(k, t.kind, t.ncomp);
  return t.kind == K_F ? t_float(k) : t.kind == K_B ? t_bool(k) : t_int(k);
}
static uint32_t t_pointer(KE *k, uint32_t storage, uint32_t pointee) {
  uint32_t id = new_id(k);
  dop(k, &k->decls, OpTypePointer, 3, id, storage, pointee);
  return id;
}
static EType et_scalar(int kind, int is_unsigned) {
  EType t;
  t.kind = kind;
  t.ncomp = 1;
  t.is_unsigned = is_unsigned;
  t.bytes = kind == K_B ? 1 : 4;
  return t;
}

static uint32_t const_i(KE *k, int32_t v) {
  for (int i = 0; i < k->nconsts; ++i)
    if (k->cvals[i].type == 0 && k->cvals[i].bits == (uint32_t)v) return k->cvals[i].id;
  uint32_t id = new_id(k);
  dop(k, &k->decls, OpConstant, 3, t_int(k), id, (uint32_t)v);
  if (k->nconsts < 512) {
    k->cvals[k->nconsts].type = 0;
    k->cvals[k->nconsts].bits = (uint32_t)v;
    k->cvals[k->nconsts].id = id;
    k->nconsts++;
  }
  return id;
}
static uint32_t const_f(KE *k, float f) {
  uint32_t bits;
  for (size_t i = 0; i < sizeof bits; ++i) ((unsigned char *)&bits)[i] = ((const unsigned char *)&f)[i];
  for (int i = 0; i < k->nconsts; ++i)
    if (k->cvals[i].type == 1 && k->cvals[i].bits == bits) return k->cvals[i].id;
  uint32_t id = new_id(k);
  dop(k, &k->decls, OpConstant, 3, t_float(k), id, bits);
  if (k->nconsts < 512) {
    k->cvals[k->nconsts].type = 1;
    k->cvals[k->nconsts].bits = bits;
    k->cvals[k->nconsts].id = id;
    k->nconsts++;
  }
  return id;
}
static uint32_t const_bool(KE *k, int v) {
  if (!k->id_true) {
    k->id_true = new_id(k);
    dop(k, &k->decls, OpConstantTrue, 2, t_bool(k), k->id_true);
  }
  if (!k->id_false) {
    k->id_false = new_id(k);
    dop(k, &k->decls, OpConstantFalse, 2, t_bool(k), k->id_false);
  }
  return v ? k->id_true : k->id_false;
}

/* A conversion of a base type to the emitter value type. */
static int base_etype(KE *k, Type *t, EType *out) {
  if (!t || t->kind != TK_BASE) {
    eerr(k, "expected a scalar or vector type");
    return 0;
  }
  int base = t->base;
  if (base == B_DOUBLE || base == B_HALF || base == B_LONG || base == B_ULONG) {
    eerr(k, "64-bit and half types are not supported by the Vulkan compute backend");
    return 0;
  }
  if (base == B_VOID) {
    eerr(k, "void value used in an expression");
    return 0;
  }
  int vec = t->vec < 1 ? 1 : t->vec;
  if (vec > 4) {
    eerr(k, "8/16-component vectors are not supported by the Vulkan compute backend");
    return 0;
  }
  out->ncomp = vec;
  out->bytes = 4;
  if (base == B_BOOL) {
    out->kind = K_B;
    out->is_unsigned = 0;
    out->bytes = 1;
  } else if (base == B_FLOAT) {
    out->kind = K_F;
    out->is_unsigned = 0;
  } else {
    out->kind = K_I;
    out->is_unsigned = (base == B_UCHAR || base == B_USHORT || base == B_UINT);
    if (base == B_CHAR || base == B_UCHAR || base == B_BOOL) out->bytes = 1;
    else if (base == B_SHORT || base == B_USHORT) out->bytes = 2;
  }
  return 1;
}

/* ---- blocks -------------------------------------------------------------------------------------------------------------- */
static void start_block(KE *k) {
  uint32_t id = new_id(k);
  dop(k, &k->code, OpLabel, 1, id);
  k->cur_label = id;
  k->cur_open = 1;
}
static void branch(KE *k, uint32_t target) {
  if (!k->cur_open) return;
  eop(k, OpBranch, 1, target);
  k->cur_open = 0;
}
/* Open a fresh block when the previous one was terminated by a branch; dead code is skipped at statement level. */

/* ---- values -------------------------------------------------------------------------------------------------------------- */
static Val mkval(EType t, uint32_t id) {
  Val v;
  v.t = t;
  v.id = id;
  return v;
}
static Val undef_val(KE *k) {
  (void)k;
  return mkval(et_scalar(K_I, 0), 0);
}
static int val_ok(KE *k, Val v) { return !k->failed && v.id != 0; }

static Val e_unary(KE *k, uint32_t op, EType rt, Val a) {
  uint32_t id = new_id(k);
  eop(k, op, 3, spv_type(k, rt), id, a.id);
  return mkval(rt, id);
}
static Val e_ext(KE *k, uint32_t ext_inst, EType rt, int nargs, const Val *args) {
  uint32_t id = new_id(k);
  uint32_t s = (uint32_t)k->code.len;
  bpush(k, &k->code, 0);
  bpush(k, &k->code, spv_type(k, rt));
  bpush(k, &k->code, id);
  bpush(k, &k->code, k->id_ext);
  bpush(k, &k->code, ext_inst);
  for (int i = 0; i < nargs; ++i) bpush(k, &k->code, args[i].id);
  k->code.data[s] = (((uint32_t)(k->code.len - s)) << 16) | OpExtInst;
  ++k->ins_count;
  if (k->ins_count > 400000) eerr(k, "kernel too large");
  return mkval(rt, id);
}
static Val extract_comp(KE *k, Val v, int idx) {
  if (v.t.ncomp <= 1) return v;
  EType t = v.t;
  t.ncomp = 1;
  uint32_t id = new_id(k);
  eop(k, OpCompositeExtract, 4, spv_type(k, t), id, v.id, (uint32_t)idx);
  return mkval(t, id);
}
static Val construct_vec(KE *k, EType t, const Val *parts, int n) {
  if (n == 1 && t.ncomp == 1) return parts[0];
  uint32_t id = new_id(k);
  uint32_t s = (uint32_t)k->code.len;
  bpush(k, &k->code, 0);
  bpush(k, &k->code, spv_type(k, t));
  bpush(k, &k->code, id);
  for (int i = 0; i < n; ++i) bpush(k, &k->code, parts[i].id);
  k->code.data[s] = (((uint32_t)(k->code.len - s)) << 16) | OpCompositeConstruct;
  ++k->ins_count;
  return mkval(t, id);
}
static Val broadcast(KE *k, Val s, int n) {
  if (n <= 1) return s;
  if (s.t.ncomp == n) return s;
  if (s.t.ncomp != 1) {
    eerr(k, "vector width mismatch");
    return undef_val(k);
  }
  Val parts[4];
  for (int i = 0; i < n; ++i) parts[i] = s;
  EType t = s.t;
  t.ncomp = n;
  return construct_vec(k, t, parts, n);
}
static int is_vec_compat(KE *k, EType a, EType b, int *n) {
  if (a.ncomp == b.ncomp) { *n = a.ncomp; return 1; }
  if (a.ncomp == 1 || b.ncomp == 1) { *n = a.ncomp > b.ncomp ? a.ncomp : b.ncomp; return 1; }
  eerr(k, "vector width mismatch");
  return 0;
}

/* ---- conversions --------------------------------------------------------------------------------------------------------- */
static Val convert_scalar(KE *k, Val v, EType target) {
  Val r = v;
  r.t = target;
  EType vt = v.t;
  EType tt = target;
  if (vt.ncomp > 1) {
    /* componentwise conversion for vectors */
    if (vt.ncomp != tt.ncomp) { eerr(k, "vector width mismatch in conversion"); return undef_val(k); }
  }
  if (vt.kind == tt.kind) {
    if (vt.kind == K_I) {
      int bytes = tt.bytes > 0 ? tt.bytes : 4;
      if (bytes < 4) {
        uint32_t sh = (uint32_t)(32 - bytes * 8);
        uint32_t a = new_id(k);
        eop(k, OpShiftLeftLogical, 4, t_int(k), a, v.id, const_i(k, (int32_t)sh));
        uint32_t b = new_id(k);
        eop(k, tt.is_unsigned ? OpShiftRightLogical : OpShiftRightArithmetic, 4, t_int(k), b, a, const_i(k, (int32_t)sh));
        return mkval(tt, b);
      }
    }
    return r;
  }
  uint32_t op = 0;
  int width = vt.ncomp > 1 ? vt.ncomp : 1;
  if (vt.ncomp != tt.ncomp) { width = 1; }
  if (vt.kind == K_F && tt.kind == K_I) op = tt.is_unsigned ? OpConvertFToU : OpConvertFToS;
  else if (vt.kind == K_I && tt.kind == K_F) op = vt.is_unsigned ? OpConvertUToF : OpConvertSToF;
  else if (vt.kind == K_B && tt.kind == K_I) {
    Val one = mkval(et_scalar(K_I, target.is_unsigned), const_i(k, 1));
    Val zero = mkval(et_scalar(K_I, target.is_unsigned), const_i(k, 0));
    uint32_t id = new_id(k);
    eop(k, OpSelect, 5, spv_type(k, tt), id, v.id, one.id, zero.id);
    return mkval(tt, id);
  } else if (vt.kind == K_I && tt.kind == K_B) {
    int n = width;
    if (n > 1) {
      EType bt = et_scalar(K_B, 0);
      bt.ncomp = n;
      Val zero = mkval(vt, const_i(k, 0));
      Val zv = n > 1 ? broadcast(k, zero, n) : zero;
      uint32_t cmp = vt.is_unsigned ? OpINotEqual : OpINotEqual;
      uint32_t id = new_id(k);
      eop(k, cmp, 4, spv_type(k, bt), id, v.id, zv.id);
      return mkval(bt, id);
    }
    uint32_t id = new_id(k);
    eop(k, OpINotEqual, 4, spv_type(k, tt), id, v.id, const_i(k, 0));
    return mkval(tt, id);
  } else if (vt.kind == K_F && tt.kind == K_B) {
    int n = width;
    if (n > 1) {
      EType bt = et_scalar(K_B, 0);
      bt.ncomp = n;
      Val zero = mkval(vt, const_f(k, 0.0f));
      Val zv = broadcast(k, zero, n);
      uint32_t id = new_id(k);
      eop(k, OpFOrdNotEqual, 4, spv_type(k, bt), id, v.id, zv.id);
      return mkval(bt, id);
    }
    uint32_t id = new_id(k);
    eop(k, OpFOrdNotEqual, 4, spv_type(k, tt), id, v.id, const_f(k, 0.0f));
    return mkval(tt, id);
  } else if (vt.kind == K_B && tt.kind == K_F) {
    Val one = mkval(et_scalar(K_F, 0), const_f(k, 1.0f));
    Val zero = mkval(et_scalar(K_F, 0), const_f(k, 0.0f));
    if (tt.ncomp > 1) {
      one = broadcast(k, one, tt.ncomp);
      zero = broadcast(k, zero, tt.ncomp);
    }
    uint32_t id = new_id(k);
    eop(k, OpSelect, 5, spv_type(k, tt), id, v.id, one.id, zero.id);
    return mkval(tt, id);
  } else {
    eerr(k, "unsupported value conversion");
    return undef_val(k);
  }
  uint32_t id = new_id(k);
  uint32_t stype = spv_type(k, vt), dtype = spv_type(k, tt);
  (void)width;
  eop(k, op, 3, dtype, id, v.id);
  (void)stype;
  if (tt.kind == K_I && tt.bytes > 0 && tt.bytes < 4) {
    uint32_t sh = (uint32_t)(32 - tt.bytes * 8);
    uint32_t a = new_id(k);
    eop(k, OpShiftLeftLogical, 4, t_int(k), a, id, const_i(k, (int32_t)sh));
    uint32_t b = new_id(k);
    eop(k, tt.is_unsigned ? OpShiftRightLogical : OpShiftRightArithmetic, 4, t_int(k), b, a, const_i(k, (int32_t)sh));
    id = b;
  }
  return mkval(tt, id);
}
static Val convert_val(KE *k, Val v, EType target) {
  if (v.t.kind == K_B && v.t.ncomp > 1 && target.ncomp > 1) {
    /* bool vector to int/float vector: expand per component via select */
    if (target.kind == K_I || target.kind == K_F) {
      Val one = mkval(target, target.kind == K_F ? const_f(k, 1.0f) : const_i(k, 1));
      one.t.ncomp = 1;
      Val zero = mkval(target, target.kind == K_F ? const_f(k, 0.0f) : const_i(k, 0));
      zero.t.ncomp = 1;
      EType vt = target;
      vt.ncomp = target.ncomp;
      Val ov = broadcast(k, one, target.ncomp);
      Val zv = broadcast(k, zero, target.ncomp);
      uint32_t id = new_id(k);
      eop(k, OpSelect, 5, spv_type(k, vt), id, v.id, ov.id, zv.id);
      return mkval(vt, id);
    }
  }
  if (v.t.ncomp == target.ncomp) {
    Val r = convert_scalar(k, v, target);
    r.t = target;
    return r;
  }
  if (target.ncomp > 1 && v.t.ncomp == 1) {
    EType st = target;
    st.ncomp = 1;
    Val c = convert_scalar(k, v, st);
    c.t = st;
    return broadcast(k, c, target.ncomp);
  }
  if (v.t.ncomp > 1 && target.ncomp == 1) {
    eerr(k, "cannot convert a vector to a scalar implicitly");
    return undef_val(k);
  }
  eerr(k, "value conversion shape mismatch");
  return undef_val(k);
}

/* ---- variables and memory ------------------------------------------------------------------------------------------------ */
static uint32_t align_up(uint32_t v, uint32_t a) {
  if (a < 1) a = 1;
  return (v + a - 1) & ~(a - 1);
}
static uint32_t alloc_private(KE *k, uint32_t size, uint32_t align) {
  if (size == 0) size = 4;
  k->private_bytes = align_up(k->private_bytes, align);
  uint32_t off = k->private_bytes;
  k->private_bytes += size;
  return off;
}
static uint32_t alloc_static_local(KE *k, uint32_t size, uint32_t align) {
  if (size == 0) size = 4;
  k->static_local_bytes = align_up(k->static_local_bytes, align);
  uint32_t off = k->static_local_bytes;
  k->static_local_bytes += size;
  return off;
}
static uint32_t priv_addr(KE *k, uint32_t off) {
  if (off == 0) return k->priv_base_addr;
  uint32_t id = new_id(k);
  eop(k, OpIAdd, 4, t_int(k), id, k->priv_base_addr, const_i(k, (int32_t)off));
  return id;
}
static uint32_t pool_addr(KE *k, uint32_t off) { return const_i(k, (int32_t)off); }

/* Load a push constant word (u32 bits). */
static uint32_t push_word(KE *k, uint32_t index) {
  if (index >= k->push_nwords) {
    eerr(k, "internal error: push constant index out of range");
    return const_i(k, 0);
  }
  if (!k->id_push_i32_ptr) k->id_push_i32_ptr = t_pointer(k, SCPushConstant, t_int(k));
  uint32_t ptr = new_id(k);
  eop(k, OpAccessChain, 4, k->id_push_i32_ptr, ptr, k->push_var, const_i(k, (int32_t)index));
  uint32_t val = new_id(k);
  eop(k, OpLoad, 3, t_int(k), val, ptr);
  return val;
}

static uint32_t word_ptr(KE *k, Ptr p) {
  if (p.space == SPACE_BUF) {
    if (p.binding < 0 || p.binding >= MAX_BUFS || !k->buf_vars[p.binding]) {
      eerr(k, "pointer has no storage buffer");
      return 0;
    }
    if (!k->id_ssbo_i32_ptr) k->id_ssbo_i32_ptr = t_pointer(k, SCStorageBuffer, t_int(k));
    uint32_t widx = new_id(k);
    eop(k, OpShiftRightLogical, 4, t_int(k), widx, p.addr, const_i(k, 2));
    uint32_t ptr = new_id(k);
    eop(k, OpAccessChain, 5, k->id_ssbo_i32_ptr, ptr, k->buf_vars[p.binding], const_i(k, 0), widx);
    return ptr;
  }
  if (!k->id_wg_i32_ptr) k->id_wg_i32_ptr = t_pointer(k, SCWorkgroup, t_int(k));
  uint32_t widx = new_id(k);
  eop(k, OpShiftRightLogical, 4, t_int(k), widx, p.addr, const_i(k, 2));
  /* The pool is [2][4096] words: two 16 KiB halves keep every array length within 4096, the limit of
the Vulkan driver's SPIR-V translator, while still giving 32 KiB of workgroup memory. */
  uint32_t hi = new_id(k);
  eop(k, OpShiftRightLogical, 4, t_int(k), hi, widx, const_i(k, 12));
  uint32_t lo = new_id(k);
  eop(k, OpBitwiseAnd, 4, t_int(k), lo, widx, const_i(k, 4095));
  uint32_t ptr = new_id(k);
  eop(k, OpAccessChain, 5, k->id_wg_i32_ptr, ptr, k->pool_var, hi, lo);
  return ptr;
}
static uint32_t load_word_at(KE *k, Ptr p) {
  uint32_t ptr = word_ptr(k, p);
  uint32_t val = new_id(k);
  eop(k, OpLoad, 3, t_int(k), val, ptr);
  return val;
}
static void store_word_at(KE *k, Ptr p, uint32_t word) {
  if (p.space == SPACE_BUF && p.binding >= 0 && p.binding < MAX_BUFS && k->buf_readonly[p.binding]) {
    eerr(k, "store to a const/read-only buffer");
    return;
  }
  uint32_t ptr = word_ptr(k, p);
  eop(k, OpStore, 2, ptr, word);
}
static Ptr ptr_add_const(KE *k, Ptr p, int32_t off) {
  if (off) {
    uint32_t id = new_id(k);
    eop(k, OpIAdd, 4, t_int(k), id, p.addr, const_i(k, off));
    p.addr = id;
  }
  return p;
}
static Ptr ptr_add_index(KE *k, Ptr p, Val idx, uint32_t elem_size) {
  Val i = convert_val(k, idx, et_scalar(K_I, 1));
  uint32_t scale = elem_size;
  uint32_t scaled;
  if (scale == 0) scaled = const_i(k, 0);
  else if ((scale & (scale - 1)) == 0) {
    uint32_t sh = 0;
    while ((1u << sh) < scale) ++sh;
    scaled = new_id(k);
    eop(k, OpShiftLeftLogical, 4, t_int(k), scaled, i.id, const_i(k, (int32_t)sh));
  } else {
    scaled = new_id(k);
    eop(k, OpIMul, 4, t_int(k), scaled, i.id, const_i(k, (int32_t)scale));
  }
  uint32_t id = new_id(k);
  eop(k, OpIAdd, 4, t_int(k), id, p.addr, scaled);
  p.addr = id;
  return p;
}

/* Load a scalar base value at ptr.addr with byte size size. base = B_* scalar (vec == 1). */
static Val load_scalar_base(KE *k, Ptr p, int base) {
  int is_unsigned = 0;
  int size = clc_base_size(base, &is_unsigned);
  if (base == B_FLOAT) {
    uint32_t w = load_word_at(k, p);
    uint32_t id = new_id(k);
    eop(k, OpBitcast, 3, t_float(k), id, w);
    return mkval(et_scalar(K_F, 0), id);
  }
  if (base == B_INT || base == B_UINT) {
    uint32_t w = load_word_at(k, p);
    return mkval(et_scalar(K_I, base == B_UINT), w);
  }
  if (base == B_BOOL) {
    uint32_t w = load_word_at(k, p);
    uint32_t boff = new_id(k);
    eop(k, OpBitwiseAnd, 4, t_int(k), boff, p.addr, const_i(k, 3));
    uint32_t sh = new_id(k);
    eop(k, OpShiftLeftLogical, 4, t_int(k), sh, boff, const_i(k, 3));
    uint32_t bits = new_id(k);
    eop(k, OpShiftRightLogical, 4, t_int(k), bits, w, sh);
    uint32_t m = new_id(k);
    eop(k, OpBitwiseAnd, 4, t_int(k), m, bits, const_i(k, 0xFF));
    uint32_t id = new_id(k);
    eop(k, OpINotEqual, 4, t_bool(k), id, m, const_i(k, 0));
    return mkval(et_scalar(K_B, 0), id);
  }
  if (size == 1 || size == 2) {
    uint32_t w = load_word_at(k, p);
    uint32_t boff = new_id(k);
    eop(k, OpBitwiseAnd, 4, t_int(k), boff, p.addr, const_i(k, 3));
    uint32_t sh = new_id(k);
    eop(k, OpShiftLeftLogical, 4, t_int(k), sh, boff, const_i(k, 3));
    uint32_t bits = new_id(k);
    eop(k, OpShiftRightLogical, 4, t_int(k), bits, w, sh);
    uint32_t mask = size == 1 ? 0xFFu : 0xFFFFu;
    uint32_t m = new_id(k);
    eop(k, OpBitwiseAnd, 4, t_int(k), m, bits, const_i(k, (int32_t)mask));
    if (is_unsigned) {
      return mkval(et_scalar(K_I, 1), m);
    }
    uint32_t sx = size == 1 ? (uint32_t)(32 - 8) : (uint32_t)(32 - 16);
    uint32_t l = new_id(k);
    eop(k, OpShiftLeftLogical, 4, t_int(k), l, m, const_i(k, (int32_t)sx));
    uint32_t r = new_id(k);
    eop(k, OpShiftRightArithmetic, 4, t_int(k), r, l, const_i(k, (int32_t)sx));
    return mkval(et_scalar(K_I, 0), r);
  }
  eerr(k, "unsupported scalar memory type");
  return undef_val(k);
}

/* Store a scalar base value at ptr.addr. v must be converted to the matching scalar EType. */
static void store_scalar_base(KE *k, Ptr p, int base, Val v) {
  int is_unsigned = 0;
  int size = clc_base_size(base, &is_unsigned);
  (void)is_unsigned;
  if (base == B_FLOAT) {
    uint32_t bits = new_id(k);
    eop(k, OpBitcast, 3, t_int(k), bits, v.id);
    store_word_at(k, p, bits);
    return;
  }
  if (base == B_INT || base == B_UINT) {
    store_word_at(k, p, v.id);
    return;
  }
  if (base == B_BOOL) {
    Val one = mkval(et_scalar(K_I, 0), const_i(k, 1));
    Val zero = mkval(et_scalar(K_I, 0), const_i(k, 0));
    uint32_t i32v = new_id(k);
    eop(k, OpSelect, 5, t_int(k), i32v, v.id, one.id, zero.id);
    v = mkval(et_scalar(K_I, 0), i32v);
    size = 1;
  }
  if (size == 4) {
    store_word_at(k, p, v.id);
    return;
  }
  if (size != 1 && size != 2) {
    eerr(k, "unsupported scalar memory store");
    return;
  }
  /* read-modify-write the containing word */
  uint32_t old = load_word_at(k, p);
  uint32_t boff = new_id(k);
  eop(k, OpBitwiseAnd, 4, t_int(k), boff, p.addr, const_i(k, 3));
  uint32_t sh = new_id(k);
  eop(k, OpShiftLeftLogical, 4, t_int(k), sh, boff, const_i(k, 3));
  uint32_t mask_raw = size == 1 ? 0xFFu : 0xFFFFu;
  uint32_t vmask = new_id(k);
  eop(k, OpBitwiseAnd, 4, t_int(k), vmask, v.id, const_i(k, (int32_t)mask_raw));
  uint32_t vsh = new_id(k);
  eop(k, OpShiftLeftLogical, 4, t_int(k), vsh, vmask, sh);
  uint32_t mask_sh = new_id(k);
  eop(k, OpShiftLeftLogical, 4, t_int(k), mask_sh, const_i(k, (int32_t)mask_raw), sh);
  uint32_t inv = new_id(k);
  eop(k, OpNot, 3, t_int(k), inv, mask_sh);
  uint32_t keep = new_id(k);
  eop(k, OpBitwiseAnd, 4, t_int(k), keep, old, inv);
  uint32_t nw = new_id(k);
  eop(k, OpBitwiseOr, 4, t_int(k), nw, keep, vsh);
  store_word_at(k, p, nw);
}

static Val load_typed_ptr(KE *k, Ptr p);
static Val load_typed_ptr(KE *k, Ptr p) {
  Type *t = p.pointee;
  if (t && t->kind == TK_BASE) {
    if (t->vec <= 1) {
      Val v = load_scalar_base(k, p, t->base);
      EType et;
      if (!base_etype(k, t, &et)) return undef_val(k);
      return convert_val(k, v, et);
    }
    int csize = t->size / (t->vec == 3 ? 4 : t->vec);
    EType et;
    if (!base_etype(k, t, &et)) return undef_val(k);
    Val parts[4];
    for (int c = 0; c < t->vec; ++c) {
      Ptr cp = ptr_add_const(k, p, (int32_t)(c * csize));
      Val cv = load_scalar_base(k, cp, t->base);
      EType st = et;
      st.ncomp = 1;
      parts[c] = convert_val(k, cv, st);
    }
    return construct_vec(k, et, parts, t->vec);
  }
  eerr(k, "unsupported type in memory load");
  return undef_val(k);
}

static void store_typed_ptr(KE *k, Ptr p, Val v) {
  Type *t = p.pointee;
  if (!t || t->kind != TK_BASE) {
    eerr(k, "unsupported type in memory store");
    return;
  }
  EType et;
  if (!base_etype(k, t, &et)) return;
  Val cv = convert_val(k, v, et);
  if (t->vec <= 1) {
    store_scalar_base(k, p, t->base, cv);
    return;
  }
  int csize = t->size / (t->vec == 3 ? 4 : t->vec);
  for (int c = 0; c < t->vec; ++c) {
    Val comp = extract_comp(k, cv, c);
    EType st = et;
    st.ncomp = 1;
    comp.t = st;
    Ptr cp = ptr_add_const(k, p, (int32_t)(c * csize));
    store_scalar_base(k, cp, t->base, comp);
  }
}

/* ---- scopes -------------------------------------------------------------------------------------------------------------- */
static void scope_push(KE *k) {
  EScope *s = (EScope *)clc_arena_alloc(k->ast_arena, sizeof(EScope));
  if (!s) return;
  for (size_t i = 0; i < sizeof *s; ++i) ((unsigned char *)s)[i] = 0;
  s->parent = k->scope;
  k->scope = s;
}
static void scope_pop(KE *k) { if (k->scope) k->scope = k->scope->parent; }
static VarInfo *find_var(KE *k, const char *name) {
  for (EScope *s = k->scope; s; s = s->parent)
    for (int i = s->nvars - 1; i >= 0; --i)
      if (s->vars[i].name && str_eq(s->vars[i].name, name)) return &s->vars[i];
  return 0;
}
static VarInfo *add_var(KE *k, const char *name, Type *type) {
  if (!k->scope || k->scope->nvars >= 64) {
    eerr(k, "too many variables in scope");
    return 0;
  }
  VarInfo *v = &k->scope->vars[k->scope->nvars++];
  for (size_t i = 0; i < sizeof *v; ++i) ((unsigned char *)v)[i] = 0;
  v->name = (char *)name;
  v->type = type;
  return v;
}

/* ---- temporary slots in the private region ------------------------------------------------------------------------------- */
static void store_slot(KE *k, uint32_t off, Val v) {
  Ptr p;
  p.space = SPACE_POOL;
  p.binding = 0;
  p.addr = priv_addr(k, off);
  p.pointee = 0;
  int n = v.t.ncomp > 1 ? v.t.ncomp : 1;
  for (int c = 0; c < n; ++c) {
    Val cv = v.t.ncomp > 1 ? extract_comp(k, v, c) : v;
    uint32_t w;
    if (cv.t.kind == K_F) {
      w = new_id(k);
      eop(k, OpBitcast, 3, t_int(k), w, cv.id);
    } else if (cv.t.kind == K_B) {
      uint32_t one = const_i(k, 1), zero = const_i(k, 0);
      w = new_id(k);
      eop(k, OpSelect, 5, t_int(k), w, cv.id, one, zero);
    } else w = cv.id;
    Ptr cp = ptr_add_const(k, p, (int32_t)(c * 4));
    store_word_at(k, cp, w);
  }
}
static Val load_slot(KE *k, uint32_t off, EType t) {
  Ptr p;
  p.space = SPACE_POOL;
  p.binding = 0;
  p.addr = priv_addr(k, off);
  p.pointee = 0;
  int n = t.ncomp > 1 ? t.ncomp : 1;
  Val parts[4];
  for (int c = 0; c < n; ++c) {
    Ptr cp = ptr_add_const(k, p, (int32_t)(c * 4));
    uint32_t w = load_word_at(k, cp);
    EType st = t;
    st.ncomp = 1;
    if (st.kind == K_F) {
      uint32_t id = new_id(k);
      eop(k, OpBitcast, 3, t_float(k), id, w);
      parts[c] = mkval(st, id);
    } else if (st.kind == K_B) {
      uint32_t id = new_id(k);
      eop(k, OpINotEqual, 4, t_bool(k), id, w, const_i(k, 0));
      parts[c] = mkval(st, id);
    } else parts[c] = mkval(st, w);
  }
  if (n == 1) return parts[0];
  return construct_vec(k, t, parts, n);
}

/* ---- expression types ---------------------------------------------------------------------------------------------------- */
static Type *ast_expr_type(KE *k, Expr *e);

static int ptr_type_of(KE *k, Expr *e) {
  switch (e->kind) {
    case EX_IDENT: {
      VarInfo *v = find_var(k, e->u.ident.name);
      return v && v->type && v->type->kind == TK_PTR;
    }
    case EX_UNARY:
      if (e->u.unary.op == OP_ADDR) return 1;
      if (e->u.unary.op == OP_PREINC || e->u.unary.op == OP_PREDEC) return ptr_type_of(k, e->u.unary.a);
      return 0;
    case EX_POST: return ptr_type_of(k, e->u.unary.a);
    case EX_CAST: return e->u.cast.type && e->u.cast.type->kind == TK_PTR;
    case EX_BINARY:
      if (e->u.binary.op == OP_ADD || e->u.binary.op == OP_SUB)
        return ptr_type_of(k, e->u.binary.a) || ptr_type_of(k, e->u.binary.b);
      return 0;
    case EX_COND: return ptr_type_of(k, e->u.cond.then_e) || ptr_type_of(k, e->u.cond.else_e);
    case EX_ASSIGN: return ptr_type_of(k, e->u.assign.a);
    case EX_INDEX: {
      Type *bt = ast_expr_type(k, e->u.index.base);
      if (!bt) return 0;
      if (bt->kind == TK_PTR) return 1;
      if (bt->kind == TK_ARRAY) return 1;
      return 0;
    }
    default: return 0;
  }
}

static Type *ast_expr_type(KE *k, Expr *e) {
  if (!e) return 0;
  switch (e->kind) {
    case EX_NUM: return e->u.num.is_float ? k->ast->float_t : (e->u.num.is_unsigned ? k->ast->uint_t : k->ast->int_t);
    case EX_IDENT: {
      VarInfo *v = find_var(k, e->u.ident.name);
      return v ? v->type : 0;
    }
    case EX_INDEX: {
      Type *bt = ast_expr_type(k, e->u.index.base);
      if (!bt) return 0;
      if (bt->kind == TK_PTR || bt->kind == TK_ARRAY) return bt->elem;
      return 0;
    }
    case EX_MEMBER: {
      Type *bt = ast_expr_type(k, e->u.member.base);
      if (!bt) return 0;
      if (e->u.member.arrow && bt->kind == TK_PTR) bt = bt->elem;
      if (bt->kind == TK_STRUCT) {
        for (int i = 0; i < bt->field_count; ++i)
          if (str_eq(bt->fields[i].name, e->u.member.name)) return bt->fields[i].type;
      }
      return 0;
    }
    case EX_UNARY:
      if (e->u.unary.op == OP_DEREF) {
        Type *at = ast_expr_type(k, e->u.unary.a);
        return at && (at->kind == TK_PTR || at->kind == TK_ARRAY) ? at->elem : 0;
      }
      return ast_expr_type(k, e->u.unary.a);
    case EX_POST: return ast_expr_type(k, e->u.unary.a);
    case EX_ASSIGN: return ast_expr_type(k, e->u.assign.a);
    case EX_CAST: return e->u.cast.type;
    case EX_COND: {
      Type *t = ast_expr_type(k, e->u.cond.then_e);
      return t ? t : ast_expr_type(k, e->u.cond.else_e);
    }
    case EX_BINARY: {
      int op = e->u.binary.op;
      if (op == OP_COMMA) return ast_expr_type(k, e->u.binary.b);
      if (op == OP_EQ || op == OP_NE || op == OP_LT || op == OP_GT || op == OP_LE || op == OP_GE || op == OP_LAND || op == OP_LOR) return k->ast->int_t;
      if (ptr_type_of(k, e)) return ast_expr_type(k, e->u.binary.a);
      Type *a = ast_expr_type(k, e->u.binary.a);
      Type *b = ast_expr_type(k, e->u.binary.b);
      if (a && a->kind == TK_BASE && b && b->kind == TK_BASE) {
        if (a->base == B_FLOAT || b->base == B_FLOAT) {
          int v = a->vec > b->vec ? a->vec : b->vec;
          if (v > 1) {
            /* create a temporary lazy type in the AST arena */
            Type *t = clc_type_base(k->ast_arena, B_FLOAT, v);
            return t;
          }
          return k->ast->float_t;
        }
        int v = a->vec > b->vec ? a->vec : b->vec;
        int uns = (a->base == B_UINT || a->base == B_UCHAR || a->base == B_USHORT || b->base == B_UINT || b->base == B_UCHAR || b->base == B_USHORT);
        if (v > 1 || uns) {
          if (v > 1) return clc_type_base(k->ast_arena, uns ? B_UINT : B_INT, v);
          return uns ? k->ast->uint_t : k->ast->int_t;
        }
      }
      return a ? a : k->ast->int_t;
    }
    case EX_SIZEOF_TYPE: case EX_SIZEOF_EXPR: return k->ast->uint_t;
    case EX_CALL: {
      const char *n = e->u.call.name;
      if (!n) return k->ast->int_t;
      if (str_eq(n, "read_imagef")) return clc_type_base(k->ast_arena, B_FLOAT, 4);
      if (str_eq(n, "read_imagei")) return clc_type_base(k->ast_arena, B_INT, 4);
      if (str_eq(n, "read_imageui")) return clc_type_base(k->ast_arena, B_UINT, 4);
      if (str_eq(n, "get_image_dim")) {
        Type *at = e->u.call.nargs > 0 ? ast_expr_type(k, e->u.call.args[0]) : 0;
        if (at && at->kind == TK_IMAGE && at->image_dim == 3) return clc_type_base(k->ast_arena, B_INT, 4);
        return clc_type_base(k->ast_arena, B_INT, 2);
      }
      if (str_starts(n, "get_") || str_starts(n, "atomic_")) return k->ast->uint_t;
      if (str_starts(n, "convert_")) {
        int v = 1;
        int b = clc_base_of_name(n + 8, strlen_e(n + 8), &v);
        if (b >= 0) return clc_type_base(k->ast_arena, b, v);
      }
      if (str_starts(n, "as_")) {
        int v = 1;
        int b = clc_base_of_name(n + 3, strlen_e(n + 3), &v);
        if (b >= 0) return clc_type_base(k->ast_arena, b, v);
      }
      if (str_starts(n, "dot") || str_starts(n, "length") || str_starts(n, "distance") || str_starts(n, "sqrt") || str_starts(n, "sin") ||
          str_starts(n, "cos") || str_starts(n, "tan") || str_starts(n, "exp") || str_starts(n, "log") || str_starts(n, "pow") ||
          str_starts(n, "floor") || str_starts(n, "ceil") || str_starts(n, "trunc") || str_starts(n, "round") || str_starts(n, "fract") ||
          str_starts(n, "mix") || str_starts(n, "clamp") || str_starts(n, "min") || str_starts(n, "max") || str_starts(n, "fma") ||
          str_starts(n, "step") || str_starts(n, "smoothstep") || str_starts(n, "normalize") || str_starts(n, "cross") ||
          str_starts(n, "fabs") || str_starts(n, "abs") || str_starts(n, "sign") || str_starts(n, "radians") || str_starts(n, "degrees") ||
          str_starts(n, "rsqrt") || str_starts(n, "select") || str_starts(n, "vload") || str_starts(n, "fmod") || str_starts(n, "mad")) {
        if (e->u.call.nargs > 0) {
          Type *at = ast_expr_type(k, e->u.call.args[0]);
          if (at) return at;
        }
        return k->ast->float_t;
      }
      for (Function *f = k->ast->functions; f; f = f->next)
        if (f->name && str_eq(f->name, n)) return f->ret;
      return k->ast->int_t;
    }
    default: return k->ast->int_t;
  }
}

/* ---- binary operations --------------------------------------------------------------------------------------------------- */
static Val bool_to_cond(KE *k, Val v) {
  if (v.t.kind == K_B && v.t.ncomp == 1) return v;
  if (v.t.ncomp != 1) {
    eerr(k, "a vector cannot be used as a condition");
    return mkval(et_scalar(K_B, 0), const_bool(k, 0));
  }
  return convert_val(k, v, et_scalar(K_B, 0));
}
static uint32_t pick_arith_type(KE *k, Val *a, Val *b, int *is_float, int *is_unsigned) {
  int n = 1;
  if (!is_vec_compat(k, a->t, b->t, &n)) return 0;
  *is_float = (a->t.kind == K_F || b->t.kind == K_F);
  *is_unsigned = (*is_float) ? 0 : (a->t.is_unsigned || b->t.is_unsigned);
  return n;
}

/* Compare/arith; returns Val, possibly bool. */
static Val apply_binop(KE *k, int op, Val a, Val b) {
  if (op == OP_COMMA) return b;
  if (op == OP_EQ || op == OP_NE || op == OP_LT || op == OP_GT || op == OP_LE || op == OP_GE) {
    int n = 1;
    if (!is_vec_compat(k, a.t, b.t, &n)) return undef_val(k);
    int is_float = (a.t.kind == K_F || b.t.kind == K_F);
    int uns = a.t.is_unsigned || b.t.is_unsigned;
    if (a.t.kind == K_B || b.t.kind == K_B) { is_float = 0; uns = 0; }
    EType ot;
    ot.ncomp = n;
    if (is_float) ot = et_scalar(K_F, 0);
    else ot = et_scalar(K_I, uns);
    a = convert_val(k, a, ot);
    b = convert_val(k, b, ot);
    EType rt = et_scalar(K_B, 0);
    rt.ncomp = n;
    uint32_t sop;
    if (is_float) {
      switch (op) {
        case OP_EQ: sop = OpFOrdEqual; break;
        case OP_NE: sop = OpFOrdNotEqual; break;
        case OP_LT: sop = OpFOrdLessThan; break;
        case OP_GT: sop = OpFOrdGreaterThan; break;
        case OP_LE: sop = OpFOrdLessThanEqual; break;
        default: sop = OpFOrdGreaterThanEqual; break;
      }
    } else {
      switch (op) {
        case OP_EQ: sop = OpIEqual; break;
        case OP_NE: sop = OpINotEqual; break;
        case OP_LT: sop = uns ? OpULessThan : OpSLessThan; break;
        case OP_GT: sop = uns ? OpUGreaterThan : OpSGreaterThan; break;
        case OP_LE: sop = uns ? OpULessThanEqual : OpSLessThanEqual; break;
        default: sop = uns ? OpUGreaterThanEqual : OpSGreaterThanEqual; break;
      }
    }
    uint32_t id = new_id(k);
    eop(k, sop, 4, spv_type(k, rt), id, a.id, b.id);
    return mkval(rt, id);
  }
  int is_float, uns;
  if (!pick_arith_type(k, &a, &b, &is_float, &uns)) return undef_val(k);
  if (a.t.kind == K_B) {
    EType ot = et_scalar(K_I, 0);
    ot.ncomp = a.t.ncomp;
    a = convert_val(k, a, ot);
    b = convert_val(k, b, ot);
    a.t.kind = is_float ? K_F : K_I;
    b.t.kind = is_float ? K_F : K_I;
    a.t.ncomp = ot.ncomp;
    b.t.ncomp = ot.ncomp;
  }
  EType rt = et_scalar(is_float ? K_F : K_I, uns);
  rt.ncomp = a.t.ncomp;
  a = convert_val(k, a, rt);
  b = convert_val(k, b, rt);
  uint32_t sop = 0;
  int shifts = 0;
  switch (op) {
    case OP_ADD: sop = is_float ? OpFAdd : OpIAdd; break;
    case OP_SUB: sop = is_float ? OpFSub : OpISub; break;
    case OP_MUL: sop = is_float ? OpFMul : OpIMul; break;
    case OP_DIV: sop = is_float ? OpFDiv : (uns ? OpUDiv : OpSDiv); break;
    case OP_MOD: if (is_float) { eerr(k, "% is not defined for floating point"); return undef_val(k); } sop = uns ? OpUMod : OpSRem; break;
    case OP_SHL: if (is_float) { eerr(k, "<< on floating point"); return undef_val(k); } sop = OpShiftLeftLogical; shifts = 1; break;
    case OP_SHR: if (is_float) { eerr(k, ">> on floating point"); return undef_val(k); } sop = uns ? OpShiftRightLogical : OpShiftRightArithmetic; shifts = 1; break;
    case OP_BAND: if (is_float) { eerr(k, "& on floating point"); return undef_val(k); } sop = OpBitwiseAnd; break;
    case OP_BOR: if (is_float) { eerr(k, "| on floating point"); return undef_val(k); } sop = OpBitwiseOr; break;
    case OP_BXOR: if (is_float) { eerr(k, "^ on floating point"); return undef_val(k); } sop = OpBitwiseXor; break;
    case OP_LAND: sop = OpLogicalAnd; break;
    case OP_LOR: sop = OpLogicalOr; break;
    default: eerr(k, "unsupported operator"); return undef_val(k);
  }
  if (shifts) {
    /* shift count is the right operand; OpenCL allows scalar/vector shift count */
    EType st = et_scalar(K_I, 0);
    st.ncomp = a.t.ncomp;
    b = convert_val(k, b, st);
  }
  uint32_t id = new_id(k);
  eop(k, sop, 4, spv_type(k, rt), id, a.id, b.id);
  return mkval(rt, id);
}

/* ---- lvalues and pointers ------------------------------------------------------------------------------------------------ */
static Val emit_expr(KE *k, Expr *e);
static Ptr emit_ptr(KE *k, Expr *e);
static int emit_lvalue(KE *k, Expr *e, Ptr *out);
static int emit_stmt(KE *k, Stmt *s);

static Ptr mkptr(int space, int binding, uint32_t addr, Type *pointee) {
  Ptr p;
  p.space = space;
  p.binding = binding;
  p.addr = addr;
  p.pointee = pointee;
  return p;
}

static int emit_lvalue(KE *k, Expr *e, Ptr *out) {
  if (!e) { eerr(k, "missing lvalue"); return 0; }
  k->line = e->line;
  switch (e->kind) {
    case EX_IDENT: {
      VarInfo *v = find_var(k, e->u.ident.name);
      if (!v) { eerr(k, "use of an undeclared variable"); return 0; }
      if (v->is_ptr) { eerr(k, "a pointer is not an assignable object here"); return 0; }
      uint32_t addr = v->space == SP_PRIVATE ? priv_addr(k, v->offset) : pool_addr(k, v->offset);
      *out = mkptr(SPACE_POOL, 0, addr, v->type);
      return 1;
    }
    case EX_UNARY:
      if (e->u.unary.op == OP_DEREF) {
        Ptr p = emit_ptr(k, e->u.unary.a);
        if (k->failed) return 0;
        *out = p;
        return 1;
      }
      break;
    case EX_INDEX: {
      Ptr base = emit_ptr(k, e->u.index.base);
      if (k->failed) return 0;
      Val idx = emit_expr(k, e->u.index.index);
      if (!val_ok(k, idx)) return 0;
      if (base.pointee && base.pointee->kind == TK_ARRAY)
        base.pointee = base.pointee->elem;
      if (!base.pointee) { eerr(k, "indexing a pointer without a pointee type"); return 0; }
      *out = ptr_add_index(k, base, idx, clc_type_size(base.pointee));
      return 1;
    }
    case EX_MEMBER: {
      Ptr base;
      if (e->u.member.arrow) {
        base = emit_ptr(k, e->u.member.base);
        if (k->failed) return 0;
      } else {
        if (!emit_lvalue(k, e->u.member.base, &base)) return 0;
      }
      Type *st = base.pointee;
      if (!st || st->kind != TK_STRUCT) { eerr(k, "member access on a non-struct value"); return 0; }
      for (int i = 0; i < st->field_count; ++i) {
        if (str_eq(st->fields[i].name, e->u.member.name)) {
          *out = ptr_add_const(k, base, (int32_t)st->fields[i].offset);
          out->pointee = st->fields[i].type;
          return 1;
        }
      }
      eerr(k, "unknown struct member");
      return 0;
    }
    default: break;
  }
  eerr(k, "expression is not an lvalue");
  return 0;
}

static Ptr adjust_ptr_arith(KE *k, Ptr base, Val idx, int subtract) {
  if (!base.pointee) { eerr(k, "pointer arithmetic on an incomplete type"); return base; }
  uint32_t elem_size = clc_type_size(base.pointee);
  Val iv = convert_val(k, idx, et_scalar(K_I, 1));
  uint32_t scaled;
  if (elem_size == 0) scaled = const_i(k, 0);
  else if ((elem_size & (elem_size - 1)) == 0) {
    uint32_t sh = 0;
    while ((1u << sh) < elem_size) ++sh;
    scaled = new_id(k);
    eop(k, OpShiftLeftLogical, 4, t_int(k), scaled, iv.id, const_i(k, (int32_t)sh));
  } else {
    scaled = new_id(k);
    eop(k, OpIMul, 4, t_int(k), scaled, iv.id, const_i(k, (int32_t)elem_size));
  }
  uint32_t id = new_id(k);
  eop(k, subtract ? OpISub : OpIAdd, 4, t_int(k), id, base.addr, scaled);
  base.addr = id;
  return base;
}

static Ptr emit_ptr(KE *k, Expr *e) {
  if (!e) { eerr(k, "missing pointer expression"); return mkptr(SPACE_POOL, 0, const_i(k, 0), 0); }
  k->line = e->line;
  switch (e->kind) {
    case EX_IDENT: {
      VarInfo *v = find_var(k, e->u.ident.name);
      if (!v) { eerr(k, "use of an undeclared variable"); return mkptr(SPACE_POOL, 0, const_i(k, 0), 0); }
      if (v->is_ptr) {
        Ptr slot = mkptr(SPACE_POOL, 0, v->space == SP_PRIVATE ? priv_addr(k, v->offset) : pool_addr(k, v->offset), k->ast->int_t);
        uint32_t addr = load_word_at(k, slot);
        if (v->ptr_space == SPACE_BUF && !v->binding_known) {
          eerr(k, "pointer variable used before it is assigned");
          return mkptr(SPACE_POOL, 0, const_i(k, 0), 0);
        }
        return mkptr(v->ptr_space, v->ptr_binding, addr, v->type->elem);
      }
      if (v->type && v->type->kind == TK_ARRAY) {
        uint32_t addr = v->space == SP_PRIVATE ? priv_addr(k, v->offset) : pool_addr(k, v->offset);
        return mkptr(SPACE_POOL, 0, addr, v->type->elem);
      }
      eerr(k, "variable is not a pointer or array");
      return mkptr(SPACE_POOL, 0, const_i(k, 0), 0);
    }
    case EX_UNARY:
      if (e->u.unary.op == OP_ADDR) {
        Ptr p;
        if (!emit_lvalue(k, e->u.unary.a, &p)) return mkptr(SPACE_POOL, 0, const_i(k, 0), 0);
        return p;
      }
      if (e->u.unary.op == OP_PREINC || e->u.unary.op == OP_PREDEC) {
        Ptr p = emit_ptr(k, e->u.unary.a);
        Ptr lp;
        if (!emit_lvalue(k, e->u.unary.a, &lp)) return p;
        int delta = e->u.unary.op == OP_PREINC ? 1 : -1;
        if (!p.pointee) { eerr(k, "increment of an incomplete pointer"); return p; }
        Ptr np = adjust_ptr_arith(k, p, mkval(et_scalar(K_I, 0), const_i(k, delta)), 0);
        if (lp.pointee && lp.pointee->kind == TK_PTR) {
          VarInfo *v = e->u.unary.a->kind == EX_IDENT ? find_var(k, e->u.unary.a->u.ident.name) : 0;
          if (v && v->is_ptr) { v->ptr_space = np.space; v->ptr_binding = np.binding; v->binding_known = np.space == SPACE_POOL ? 1 : v->binding_known; }
        }
        store_word_at(k, lp, np.addr);
        return np;
      }
      break;
    case EX_POST: {
      Ptr p = emit_ptr(k, e->u.unary.a);
      Ptr lp;
      if (!emit_lvalue(k, e->u.unary.a, &lp)) return p;
      int delta = e->u.unary.op == OP_PREINC ? 1 : -1;
      Ptr np = adjust_ptr_arith(k, p, mkval(et_scalar(K_I, 0), const_i(k, delta)), 0);
      store_word_at(k, lp, np.addr);
      return p;
    }
    case EX_CAST:
      if (e->u.cast.type && e->u.cast.type->kind == TK_PTR) return emit_ptr(k, e->u.cast.e);
      break;
    case EX_BINARY: {
      int op = e->u.binary.op;
      if (op == OP_ADD || op == OP_SUB) {
        if (ptr_type_of(k, e->u.binary.a)) {
          Ptr base = emit_ptr(k, e->u.binary.a);
          Val idx = emit_expr(k, e->u.binary.b);
          if (!val_ok(k, idx)) return base;
          return adjust_ptr_arith(k, base, idx, op == OP_SUB);
        }
        if (op == OP_ADD && ptr_type_of(k, e->u.binary.b)) {
          Ptr base = emit_ptr(k, e->u.binary.b);
          Val idx = emit_expr(k, e->u.binary.a);
          if (!val_ok(k, idx)) return base;
          return adjust_ptr_arith(k, base, idx, 0);
        }
      }
      if (op == OP_COMMA) return emit_ptr(k, e->u.binary.b);
      break;
    }
    case EX_COND: {
      Val cond = bool_to_cond(k, emit_expr(k, e->u.cond.cond));
      uint32_t then_l = new_id(k), else_l = new_id(k), merge_l = new_id(k);
      eop(k, OpSelectionMerge, 2, merge_l, 0);
      eop(k, OpBranchConditional, 3, cond.id, then_l, else_l);
      k->cur_open = 0;
      start_block(k); /* then */
      Ptr pt = emit_ptr(k, e->u.cond.then_e);
      if (k->cur_open) branch(k, merge_l);
      start_block(k); /* else */
      Ptr pe = emit_ptr(k, e->u.cond.else_e);
      if (k->cur_open) branch(k, merge_l);
      start_block(k); /* merge */
      if (pt.space != pe.space || pt.binding != pe.binding) {
        eerr(k, "pointer conditional with pointers to different buffers");
        return pt;
      }
      uint32_t sel = new_id(k);
      eop(k, OpSelect, 5, t_int(k), sel, cond.id, pt.addr, pe.addr);
      pt.addr = sel;
      return pt;
    }
    case EX_ASSIGN: {
      /* pointer assignment: p = q, p += i */
      if (e->u.assign.a->kind == EX_IDENT) {
        VarInfo *v = find_var(k, e->u.assign.a->u.ident.name);
        if (v && v->is_ptr) {
          Ptr np;
          if (e->u.assign.op == 0) np = emit_ptr(k, e->u.assign.b);
          else {
            Ptr cur = emit_ptr(k, e->u.assign.a);
            Val idx = emit_expr(k, e->u.assign.b);
            if (e->u.assign.op == OP_ADD) np = adjust_ptr_arith(k, cur, idx, 0);
            else if (e->u.assign.op == OP_SUB) np = adjust_ptr_arith(k, cur, idx, 1);
            else { eerr(k, "unsupported compound assignment to a pointer"); return cur; }
          }
          Ptr slot = mkptr(SPACE_POOL, 0, v->space == SP_PRIVATE ? priv_addr(k, v->offset) : pool_addr(k, v->offset), k->ast->int_t);
          store_word_at(k, slot, np.addr);
          if (np.space == SPACE_BUF) {
            if (v->binding_known && v->ptr_binding != np.binding) { eerr(k, "pointer variable assigned pointers to different buffers"); return np; }
            v->ptr_space = np.space;
            v->ptr_binding = np.binding;
            v->binding_known = 1;
          } else {
            v->ptr_space = SPACE_POOL;
            v->binding_known = 1;
          }
          return np;
        }
      }
      break;
    }
    case EX_INDEX: {
      Ptr p;
      if (!emit_lvalue(k, e, &p)) return mkptr(SPACE_POOL, 0, const_i(k, 0), 0);
      if (p.pointee && p.pointee->kind == TK_ARRAY) p.pointee = p.pointee->elem;
      return p;
    }
    case EX_MEMBER: {
      Ptr p;
      if (!emit_lvalue(k, e, &p)) return mkptr(SPACE_POOL, 0, const_i(k, 0), 0);
      if (p.pointee && p.pointee->kind == TK_ARRAY) p.pointee = p.pointee->elem;
      return p;
    }
    default: break;
  }
  eerr(k, "expression is not a pointer");
  return mkptr(SPACE_POOL, 0, const_i(k, 0), 0);
}

/* ---- struct copies and initializers -------------------------------------------------------------------------------------- */
static void copy_value_ptr(KE *k, Ptr dst, Ptr src, Type *t) {
  if (!t) { eerr(k, "copy of a value without a type"); return; }
  if (t->kind == TK_STRUCT) {
    for (int i = 0; i < t->field_count; ++i) {
      Ptr d = ptr_add_const(k, dst, (int32_t)t->fields[i].offset);
      Ptr s = ptr_add_const(k, src, (int32_t)t->fields[i].offset);
      d.pointee = s.pointee = t->fields[i].type;
      copy_value_ptr(k, d, s, t->fields[i].type);
    }
    return;
  }
  if (t->kind == TK_ARRAY) {
    uint32_t es = clc_type_size(t->elem);
    for (uint32_t i = 0; i < t->array_len; ++i) {
      Ptr d = ptr_add_const(k, dst, (int32_t)(i * es));
      Ptr s = ptr_add_const(k, src, (int32_t)(i * es));
      d.pointee = s.pointee = t->elem;
      copy_value_ptr(k, d, s, t->elem);
    }
    return;
  }
  if (t->kind == TK_PTR) {
    uint32_t w = load_word_at(k, src);
    store_word_at(k, dst, w);
    return;
  }
  Val v = load_typed_ptr(k, src);
  store_typed_ptr(k, dst, v);
}

static void zero_at_ptr(KE *k, Ptr p, Type *t) {
  if (!t) return;
  if (t->kind == TK_STRUCT) {
    for (int i = 0; i < t->field_count; ++i) {
      Ptr d = ptr_add_const(k, p, (int32_t)t->fields[i].offset);
      d.pointee = t->fields[i].type;
      zero_at_ptr(k, d, t->fields[i].type);
    }
    return;
  }
  if (t->kind == TK_ARRAY) {
    uint32_t es = clc_type_size(t->elem);
    for (uint32_t i = 0; i < t->array_len; ++i) {
      Ptr d = ptr_add_const(k, p, (int32_t)(i * es));
      d.pointee = t->elem;
      zero_at_ptr(k, d, t->elem);
    }
    return;
  }
  if (t->kind == TK_BASE) {
    EType et;
    if (!base_etype(k, t, &et)) return;
    Val z;
    if (et.kind == K_F) z = mkval(et, et.ncomp > 1 ? broadcast(k, mkval(et_scalar(K_F, 0), const_f(k, 0.0f)), et.ncomp).id : const_f(k, 0.0f));
    else if (et.kind == K_B) {
      z = mkval(et, et.ncomp > 1 ? broadcast(k, mkval(et_scalar(K_B, 0), const_bool(k, 0)), et.ncomp).id : const_bool(k, 0));
    } else {
      z = mkval(et, et.ncomp > 1 ? broadcast(k, mkval(et_scalar(K_I, 0), const_i(k, 0)), et.ncomp).id : const_i(k, 0));
    }
    store_typed_ptr(k, p, z);
  }
}

static void store_init_list(KE *k, Ptr dst, Type *t, Expr *init);
static Val emit_call(KE *k, Expr *e);

/* Assign a scalar/vector/struct/array initializer expression or list to dst. */
static void store_initializer(KE *k, Ptr dst, Type *t, Expr *init) {
  if (!init) return;
  if (init->kind == EX_INIT_LIST) {
    store_init_list(k, dst, t, init);
    return;
  }
  if (t->kind == TK_STRUCT || t->kind == TK_ARRAY) {
    Ptr src;
    if (!emit_lvalue(k, init, &src)) {
      eerr(k, "a struct or array must be initialized from a list or another object");
      return;
    }
    copy_value_ptr(k, dst, src, t);
    return;
  }
  if (t->kind == TK_PTR) {
    Ptr p = emit_ptr(k, init);
    store_word_at(k, dst, p.addr);
    return;
  }
  if (t->kind != TK_BASE) { eerr(k, "unsupported initializer type"); return; }
  EType et;
  if (!base_etype(k, t, &et)) return;
  Val v;
  if (init->kind == EX_CAST && init->u.cast.type && init->u.cast.type->kind == TK_BASE) {
    v = emit_expr(k, init);
  } else if (et.ncomp > 1 && init->kind == EX_CALL && init->u.call.name && str_starts(init->u.call.name, "vload")) {
    v = emit_expr(k, init);
  } else {
    v = emit_expr(k, init);
  }
  if (!val_ok(k, v)) return;
  store_typed_ptr(k, dst, convert_val(k, v, et));
}

static void store_init_list(KE *k, Ptr dst, Type *t, Expr *init) {
  int count = init->u.init.count;
  Expr **items = init->u.init.items;
  if (!t) return;
  if (t->kind == TK_ARRAY) {
    uint32_t es = clc_type_size(t->elem);
    for (uint32_t i = 0; i < t->array_len; ++i) {
      Ptr d = ptr_add_const(k, dst, (int32_t)(i * es));
      d.pointee = t->elem;
      if ((int)i < count && items[i]) store_initializer(k, d, t->elem, items[i]);
      else zero_at_ptr(k, d, t->elem);
    }
    return;
  }
  if (t->kind == TK_STRUCT) {
    for (int i = 0; i < t->field_count; ++i) {
      Ptr d = ptr_add_const(k, dst, (int32_t)t->fields[i].offset);
      d.pointee = t->fields[i].type;
      if (i < count && items[i]) store_initializer(k, d, t->fields[i].type, items[i]);
      else zero_at_ptr(k, d, t->fields[i].type);
    }
    return;
  }
  if (t->kind == TK_BASE) {
    EType et;
    if (!base_etype(k, t, &et)) return;
    if (et.ncomp <= 1) {
      if (count > 0 && items[0]) store_initializer(k, dst, t, items[0]);
      else zero_at_ptr(k, dst, t);
      return;
    }
    /* build the vector from the list items (scalars or vectors) */
    Val parts[4];
    int have = 0;
    for (int i = 0; i < count; ++i) {
      Expr *it = items[i];
      if (!it) continue;
      if (it->kind == EX_INIT_LIST) continue;
      Val v = emit_expr(k, it);
      if (!val_ok(k, v)) return;
      if (v.t.ncomp > 1) {
        for (int c = 0; c < v.t.ncomp && have < 4; ++c) parts[have++] = extract_comp(k, v, c);
      } else if (have < 4) parts[have++] = v;
    }
    if (have == 0) {
      zero_at_ptr(k, dst, t);
      return;
    }
    Val result;
    if (have == 1) {
      result = broadcast(k, convert_val(k, parts[0], et_scalar(et.kind, et.is_unsigned)), et.ncomp);
    } else if (have == et.ncomp) {
      EType st = et;
      st.ncomp = 1;
      for (int c = 0; c < et.ncomp; ++c) parts[c] = convert_val(k, parts[c], st);
      result = construct_vec(k, et, parts, et.ncomp);
    } else {
      eerr(k, "vector initializer has the wrong number of components");
      return;
    }
    store_typed_ptr(k, dst, result);
    return;
  }
  eerr(k, "unsupported initializer list type");
}

/* ---- expressions --------------------------------------------------------------------------------------------------------- */
static void open_label(KE *k, uint32_t id) {
  dop(k, &k->code, OpLabel, 1, id);
  k->cur_label = id;
  k->cur_open = 1;
}

static Val swizzle_val(KE *k, Val v, const char *name) {
  size_t n = strlen_e(name);
  if (n < 1 || n > 4) {
    eerr(k, "bad vector swizzle");
    return undef_val(k);
  }
  int idx[4];
  const char *sets[3] = {"xyzw", "rgba", "stpq"};
  for (size_t i = 0; i < n; ++i) {
    int found = -1;
    for (int s = 0; s < 3 && found < 0; ++s)
      for (int c = 0; c < 4; ++c)
        if (sets[s][c] == name[i]) { found = c; break; }
    if (found < 0 || found >= v.t.ncomp) {
      eerr(k, "bad vector swizzle component");
      return undef_val(k);
    }
    idx[i] = found;
  }
  if (n == 1) return extract_comp(k, v, idx[0]);
  EType rt = v.t;
  rt.ncomp = (int)n;
  Val parts[4];
  for (size_t i = 0; i < n; ++i) parts[i] = extract_comp(k, v, idx[i]);
  return construct_vec(k, rt, parts, (int)n);
}

static int is_swizzle_name(const char *name) {
  const char *sets = "xyzwrgbastpq";
  size_t n = strlen_e(name);
  if (n < 1 || n > 4) return 0;
  for (size_t i = 0; i < n; ++i) {
    int ok = 0;
    for (const char *p = sets; *p; ++p) if (*p == name[i]) ok = 1;
    if (!ok) return 0;
  }
  return 1;
}

static int expr_is_vector(KE *k, Expr *e) {
  Type *t = ast_expr_type(k, e);
  return t && t->kind == TK_BASE && t->vec > 1;
}

static Val emit_incdec(KE *k, Expr *e, int post) {
  Expr *operand = e->u.unary.a;
  if (ptr_type_of(k, operand)) {
    (void)emit_ptr(k, e);
    return mkval(et_scalar(K_I, 0), const_i(k, 0));
  }
  Ptr lp;
  if (!emit_lvalue(k, operand, &lp)) return undef_val(k);
  if (!lp.pointee || lp.pointee->kind != TK_BASE) { eerr(k, "increment of a non-scalar"); return undef_val(k); }
  EType et;
  if (!base_etype(k, lp.pointee, &et)) return undef_val(k);
  Val old = load_typed_ptr(k, lp);
  int is_inc = (e->u.unary.op == OP_PREINC); /* EX_POST stores OP_PREINC for ++ and OP_PREDEC for -- */
  EType st = et;
  st.ncomp = 1;
  Val delta;
  if (et.kind == K_F) delta = mkval(st, const_f(k, is_inc ? 1.0f : -1.0f));
  else delta = mkval(st, const_i(k, is_inc ? 1 : -1));
  if (et.ncomp > 1) delta = broadcast(k, delta, et.ncomp);
  delta.t = et;
  Val nv = apply_binop(k, OP_ADD, old, delta);
  nv = convert_val(k, nv, et);
  store_typed_ptr(k, lp, nv);
  return post ? old : nv;
}

static Val emit_expr(KE *k, Expr *e) {
  if (!e || k->failed) return undef_val(k);
  k->line = e->line;
  switch (e->kind) {
    case EX_NUM: {
      if (e->u.num.is_float) {
        float f = (float)e->u.num.f;
        return mkval(et_scalar(K_F, 0), const_f(k, f));
      }
      int64_t iv = e->u.num.i;
      int uns = e->u.num.is_unsigned || (iv > 0x7fffffffLL && iv <= 0xffffffffLL);
      return mkval(et_scalar(K_I, uns), const_i(k, (int32_t)(uint32_t)iv));
    }
    case EX_IDENT: {
      VarInfo *v = find_var(k, e->u.ident.name);
      if (!v) { eerr(k, "use of an undeclared variable"); return undef_val(k); }
      if (v->is_ptr) { eerr(k, "pointer used where a value is required"); return undef_val(k); }
      if (v->type && v->type->kind == TK_ARRAY) { eerr(k, "array used where a value is required"); return undef_val(k); }
      uint32_t addr = v->space == SP_PRIVATE ? priv_addr(k, v->offset) : pool_addr(k, v->offset);
      Ptr p = mkptr(SPACE_POOL, 0, addr, v->type);
      return load_typed_ptr(k, p);
    }
    case EX_INDEX: {
      Ptr p;
      if (!emit_lvalue(k, e, &p)) return undef_val(k);
      if (p.pointee && p.pointee->kind == TK_ARRAY) { eerr(k, "array value used where a scalar is required"); return undef_val(k); }
      return load_typed_ptr(k, p);
    }
    case EX_MEMBER: {
      if (!e->u.member.arrow && is_swizzle_name(e->u.member.name) && expr_is_vector(k, e->u.member.base)) {
        Val base = emit_expr(k, e->u.member.base);
        if (!val_ok(k, base)) return undef_val(k);
        return swizzle_val(k, base, e->u.member.name);
      }
      Ptr p;
      if (!emit_lvalue(k, e, &p)) return undef_val(k);
      if (p.pointee && (p.pointee->kind == TK_STRUCT || p.pointee->kind == TK_ARRAY)) {
        eerr(k, "struct or array used where a value is required");
        return undef_val(k);
      }
      if (p.pointee && p.pointee->kind == TK_PTR) {
        eerr(k, "pointer member used where a value is required");
        return undef_val(k);
      }
      return load_typed_ptr(k, p);
    }
    case EX_UNARY: {
      int op = e->u.unary.op;
      if (op == OP_ADDR) { eerr(k, "address used where a value is required"); return undef_val(k); }
      if (op == OP_PREINC || op == OP_PREDEC) return emit_incdec(k, e, 0);
      if (op == OP_DEREF) {
        Ptr p;
        if (!emit_lvalue(k, e, &p)) return undef_val(k);
        return load_typed_ptr(k, p);
      }
      Val a = emit_expr(k, e->u.unary.a);
      if (!val_ok(k, a)) return undef_val(k);
      if (op == OP_POS) return a;
      if (op == OP_NEG) {
        if (a.t.kind == K_F) return e_unary(k, OpFNegate, a.t, a);
        if (a.t.kind == K_B) a = convert_val(k, a, et_scalar(K_I, 0));
        return e_unary(k, OpSNegate, a.t, a);
      }
      if (op == OP_BITNOT) {
        if (a.t.kind != K_I) { eerr(k, "~ on a non-integer"); return undef_val(k); }
        return e_unary(k, OpNot, a.t, a);
      }
      if (op == OP_NOT) {
        if (a.t.ncomp > 1 && a.t.kind != K_B) {
          return apply_binop(k, OP_EQ, a, mkval(et_scalar(K_I, 0), const_i(k, 0)));
        }
        Val c = bool_to_cond(k, a);
        return e_unary(k, OpLogicalNot, et_scalar(K_B, 0), c);
      }
      eerr(k, "unsupported unary operator");
      return undef_val(k);
    }
    case EX_POST:
      return emit_incdec(k, e, 1);
    case EX_BINARY: {
      int op = e->u.binary.op;
      if (op == OP_COMMA) {
        (void)emit_expr(k, e->u.binary.a);
        return emit_expr(k, e->u.binary.b);
      }
      if (op == OP_LAND || op == OP_LOR) {
        uint32_t off = alloc_private(k, 4, 4);
        Val lhs = bool_to_cond(k, emit_expr(k, e->u.binary.a));
        uint32_t lhs_l = new_id(k), merge_l = new_id(k), short_l = new_id(k);
        eop(k, OpSelectionMerge, 2, merge_l, 0);
        if (op == OP_LAND) eop(k, OpBranchConditional, 3, lhs.id, lhs_l, short_l);
        else eop(k, OpBranchConditional, 3, lhs.id, short_l, lhs_l);
        k->cur_open = 0;
        open_label(k, lhs_l);
        Val rhs = bool_to_cond(k, emit_expr(k, e->u.binary.b));
        Val rv = convert_val(k, rhs, et_scalar(K_I, 0));
        store_slot(k, off, rv);
        branch(k, merge_l);
        open_label(k, short_l);
        store_slot(k, off, mkval(et_scalar(K_I, 0), const_i(k, op == OP_LAND ? 0 : 1)));
        branch(k, merge_l);
        open_label(k, merge_l);
        Val loaded = load_slot(k, off, et_scalar(K_I, 0));
        return convert_val(k, loaded, et_scalar(K_B, 0));
      }
      Val a = emit_expr(k, e->u.binary.a);
      if (!val_ok(k, a)) return undef_val(k);
      Val b = emit_expr(k, e->u.binary.b);
      if (!val_ok(k, b)) return undef_val(k);
      return apply_binop(k, op, a, b);
    }
    case EX_ASSIGN: {
      if (e->u.assign.a->kind == EX_IDENT) {
        VarInfo *v = find_var(k, e->u.assign.a->u.ident.name);
        if (v && v->is_ptr) {
          (void)emit_ptr(k, e);
          return mkval(et_scalar(K_I, 0), const_i(k, 0));
        }
      }
      Ptr lp;
      if (!emit_lvalue(k, e->u.assign.a, &lp)) return undef_val(k);
      if (lp.pointee && lp.pointee->kind == TK_STRUCT) {
        if (e->u.assign.op != 0) { eerr(k, "compound assignment to a struct"); return undef_val(k); }
        Ptr sp;
        if (!emit_lvalue(k, e->u.assign.b, &sp)) return undef_val(k);
        copy_value_ptr(k, lp, sp, lp.pointee);
        return mkval(et_scalar(K_I, 0), const_i(k, 0));
      }
      if (!lp.pointee || lp.pointee->kind != TK_BASE) { eerr(k, "assignment to an unsupported lvalue"); return undef_val(k); }
      EType et;
      if (!base_etype(k, lp.pointee, &et)) return undef_val(k);
      if (e->u.assign.b->kind == EX_INIT_LIST && e->u.assign.op == 0) {
        store_init_list(k, lp, lp.pointee, e->u.assign.b);
        return load_typed_ptr(k, lp);
      }
      Val rv = emit_expr(k, e->u.assign.b);
      if (!val_ok(k, rv)) return undef_val(k);
      if (e->u.assign.op != 0) {
        Val old = load_typed_ptr(k, lp);
        rv = apply_binop(k, e->u.assign.op, old, rv);
      }
      rv = convert_val(k, rv, et);
      store_typed_ptr(k, lp, rv);
      return rv;
    }
    case EX_COND: {
      Type *tt = ast_expr_type(k, e->u.cond.then_e);
      Type *et = ast_expr_type(k, e->u.cond.else_e);
      EType target;
      if (tt && et && tt->kind == TK_BASE && et->kind == TK_BASE) {
        int isf = tt->base == B_FLOAT || et->base == B_FLOAT;
        int n = tt->vec > et->vec ? tt->vec : et->vec;
        target = et_scalar(isf ? K_F : K_I, 0);
        target.ncomp = n;
      } else {
        target = et_scalar(K_I, 0);
      }
      uint32_t off = alloc_private(k, (uint32_t)target.ncomp * 4, 4);
      Val cond = bool_to_cond(k, emit_expr(k, e->u.cond.cond));
      uint32_t then_l = new_id(k), else_l = new_id(k), merge_l = new_id(k);
      eop(k, OpSelectionMerge, 2, merge_l, 0);
      eop(k, OpBranchConditional, 3, cond.id, then_l, else_l);
      k->cur_open = 0;
      open_label(k, then_l);
      Val tv = convert_val(k, emit_expr(k, e->u.cond.then_e), target);
      store_slot(k, off, tv);
      branch(k, merge_l);
      open_label(k, else_l);
      Val ev = convert_val(k, emit_expr(k, e->u.cond.else_e), target);
      store_slot(k, off, ev);
      branch(k, merge_l);
      open_label(k, merge_l);
      return load_slot(k, off, target);
    }
    case EX_CAST: {
      Type *tt = e->u.cast.type;
      if (!tt || tt->kind != TK_BASE) { eerr(k, "unsupported cast type"); return undef_val(k); }
      EType target;
      if (!base_etype(k, tt, &target)) return undef_val(k);
      if (e->u.cast.e->kind == EX_INIT_LIST) {
        Expr *list = e->u.cast.e;
        int count = list->u.init.count;
        Expr **items = list->u.init.items;
        if (target.ncomp == 1) {
          if (count < 1) { eerr(k, "empty scalar constructor"); return undef_val(k); }
          return convert_val(k, emit_expr(k, items[0]), target);
        }
        Val parts[4];
        int have = 0;
        for (int i = 0; i < count; ++i) {
          Val v = emit_expr(k, items[i]);
          if (!val_ok(k, v)) return undef_val(k);
          if (v.t.ncomp > 1) {
            for (int c = 0; c < v.t.ncomp && have < 4; ++c) parts[have++] = extract_comp(k, v, c);
          } else if (have < 4) parts[have++] = v;
        }
        if (have == 0) { eerr(k, "empty vector constructor"); return undef_val(k); }
        EType st = target;
        st.ncomp = 1;
        if (have == 1) return broadcast(k, convert_val(k, parts[0], st), target.ncomp);
        if (have != target.ncomp) { eerr(k, "vector constructor has the wrong number of components"); return undef_val(k); }
        for (int c = 0; c < target.ncomp; ++c) parts[c] = convert_val(k, parts[c], st);
        return construct_vec(k, target, parts, target.ncomp);
      }
      Val v = emit_expr(k, e->u.cast.e);
      if (!val_ok(k, v)) return undef_val(k);
      return convert_val(k, v, target);
    }
    case EX_SIZEOF_TYPE: {
      uint32_t sz = clc_type_size(e->u.sizeof_e.type);
      return mkval(et_scalar(K_I, 1), const_i(k, (int32_t)sz));
    }
    case EX_SIZEOF_EXPR: {
      Type *jt = ast_expr_type(k, e->u.sizeof_e.e);
      uint32_t sz = clc_type_size(jt);
      return mkval(et_scalar(K_I, 1), const_i(k, (int32_t)sz));
    }
    case EX_CALL:
      return emit_call(k, e);
    case EX_INIT_LIST:
      eerr(k, "initializer list used outside a declaration");
      return undef_val(k);
    default:
      eerr(k, "unsupported expression");
      return undef_val(k);
  }
}

/* ---- built-in function names --------------------------------------------------------------------------------------------- */
static int norm_name(const char *in, char *out, size_t cap) {
  if (!in) return 0;
  if (str_starts(in, "native_")) in += 7;
  else if (str_starts(in, "fast_")) in += 5;
  else if (str_starts(in, "half_")) in += 5;
  size_t i = 0;
  while (in[i] && i + 1 < cap) { out[i] = in[i]; ++i; }
  out[i] = 0;
  return 1;
}

static Val builtin_load_vec3(KE *k, uint32_t var) {
  uint32_t id = new_id(k);
  eop(k, OpLoad, 3, t_vector(k, K_I, 3), id, var);
  return mkval((EType){K_I, 3, 1, 4}, id);
}
static Val select3(KE *k, Val v, Val dim) {
  Val c0 = extract_comp(k, v, 0), c1 = extract_comp(k, v, 1), c2 = extract_comp(k, v, 2);
  Val d = convert_val(k, dim, et_scalar(K_I, 1));
  Val is1, is2;
  uint32_t id1 = new_id(k), id2 = new_id(k);
  eop(k, OpIEqual, 4, t_bool(k), id1, d.id, const_i(k, 1));
  is1 = mkval(et_scalar(K_B, 0), id1);
  eop(k, OpIEqual, 4, t_bool(k), id2, d.id, const_i(k, 2));
  is2 = mkval(et_scalar(K_B, 0), id2);
  uint32_t s1id = new_id(k);
  eop(k, OpSelect, 5, t_int(k), s1id, is2.id, c2.id, c1.id);
  EType rt = et_scalar(K_I, 1);
  uint32_t s2id = new_id(k);
  eop(k, OpSelect, 5, t_int(k), s2id, is1.id, c1.id, c0.id);
  /* is1 ? c1 : c0, then is2 ? c2 : that */
  uint32_t s3id = new_id(k);
  eop(k, OpSelect, 5, t_int(k), s3id, is2.id, c2.id, s2id);
  (void)s1id;
  return mkval(rt, s3id);
}
static Val sys_word(KE *k, int which) {
  uint32_t base = k->meta.system_offset / 4;
  return mkval(et_scalar(K_I, 1), push_word(k, base + (uint32_t)which));
}
static Val sys_word_sel(KE *k, int base_index, Val dim) {
  uint32_t base = k->meta.system_offset / 4;
  Val c0 = mkval(et_scalar(K_I, 1), push_word(k, base + (uint32_t)base_index));
  Val c1 = mkval(et_scalar(K_I, 1), push_word(k, base + (uint32_t)base_index + 1));
  Val c2 = mkval(et_scalar(K_I, 1), push_word(k, base + (uint32_t)base_index + 2));
  Val v3 = construct_vec(k, (EType){K_I, 3, 1, 4}, (Val[3]){c0, c1, c2}, 3);
  return select3(k, v3, dim);
}

static Val common_ab(KE *k, Val *a, Val *b) {
  int n = 1;
  if (!is_vec_compat(k, a->t, b->t, &n)) return undef_val(k);
  int isf = a->t.kind == K_F || b->t.kind == K_F;
  int uns = a->t.is_unsigned || b->t.is_unsigned;
  if (a->t.kind == K_B && b->t.kind == K_B) { isf = 0; uns = 0; }
  EType t = et_scalar(isf ? K_F : K_I, uns);
  t.ncomp = n;
  *a = convert_val(k, *a, t);
  *b = convert_val(k, *b, t);
  return mkval(t, 0);
}

static Val emit_atomic(KE *k, Expr *e, const char *name) {
  if (e->u.call.nargs < 1) { eerr(k, "atomic builtin with too few arguments"); return undef_val(k); }
  Ptr p = emit_ptr(k, e->u.call.args[0]);
  if (k->failed) return undef_val(k);
  if (!p.pointee || p.pointee->kind != TK_BASE || p.pointee->vec != 1) {
    eerr(k, "atomic operation on a non-32-bit-integer location");
    return undef_val(k);
  }
  int uns = p.pointee->base == B_UINT;
  uint32_t ptr = word_ptr(k, p);
  uint32_t scope = const_i(k, 1); /* Device */
  uint32_t sem = const_i(k, 0);   /* relaxed */
  uint32_t op = 0;
  int nargs_need = 2;
  if (str_eq(name, "atomic_add")) { op = OpAtomicIAdd; nargs_need = 2; }
  else if (str_eq(name, "atomic_sub")) { op = OpAtomicISub; nargs_need = 2; }
  else if (str_eq(name, "atomic_xchg")) { op = OpAtomicExchange; nargs_need = 2; }
  else if (str_eq(name, "atomic_inc")) { op = OpAtomicIIncrement; nargs_need = 1; }
  else if (str_eq(name, "atomic_dec")) { op = OpAtomicIDecrement; nargs_need = 1; }
  else if (str_eq(name, "atomic_min")) { op = uns ? OpAtomicUMin : OpAtomicSMin; nargs_need = 2; }
  else if (str_eq(name, "atomic_max")) { op = uns ? OpAtomicUMax : OpAtomicSMax; nargs_need = 2; }
  else if (str_eq(name, "atomic_and")) { op = OpAtomicAnd; nargs_need = 2; }
  else if (str_eq(name, "atomic_or")) { op = OpAtomicOr; nargs_need = 2; }
  else if (str_eq(name, "atomic_xor")) { op = OpAtomicXor; nargs_need = 2; }
  else if (str_eq(name, "atomic_cmpxchg") || str_eq(name, "atomic_compare_exchange_strong")) { op = OpAtomicCompareExchange; nargs_need = 3; }
  else { eerr(k, "unsupported atomic builtin"); return undef_val(k); }
  if (e->u.call.nargs < nargs_need) { eerr(k, "atomic builtin with too few arguments"); return undef_val(k); }
  uint32_t res = new_id(k);
  if (op == OpAtomicIIncrement || op == OpAtomicIDecrement) {
    eop(k, op, 5, t_int(k), res, ptr, scope, sem);
  } else if (op == OpAtomicCompareExchange) {
    Val cmp = convert_val(k, emit_expr(k, e->u.call.args[1]), et_scalar(K_I, uns));
    Val val = convert_val(k, emit_expr(k, e->u.call.args[2]), et_scalar(K_I, uns));
    eop(k, op, 8, t_int(k), res, ptr, scope, sem, sem, val.id, cmp.id);
  } else {
    Val v = convert_val(k, emit_expr(k, e->u.call.args[1]), et_scalar(K_I, uns));
    eop(k, op, 6, t_int(k), res, ptr, scope, sem, v.id);
  }
  return mkval(et_scalar(K_I, uns), res);
}

static Val ext1(KE *k, uint32_t id, Val a) { return e_ext(k, id, a.t, 1, &a); }
static Val ext2(KE *k, uint32_t id, Val a, Val b, EType rt) {
  Val args[2];
  args[0] = a;
  args[1] = b;
  return e_ext(k, id, rt, 2, args);
}
static Val ext3(KE *k, uint32_t id, Val a, Val b, Val c, EType rt) {
  Val args[3];
  args[0] = a;
  args[1] = b;
  args[2] = c;
  return e_ext(k, id, rt, 3, args);
}

static Val dot_val(KE *k, Val a, Val b) {
  int n = a.t.ncomp;
  Val prod = apply_binop(k, OP_MUL, a, b);
  if (n <= 1) return prod;
  Val sum = extract_comp(k, prod, 0);
  for (int i = 1; i < n; ++i) {
    Val c = extract_comp(k, prod, i);
    sum = apply_binop(k, OP_ADD, sum, c);
  }
  return sum;
}

static Val emit_convert_builtin(KE *k, Expr *e, const char *name, int is_bitcast) {
  const char *suffix = name + (is_bitcast ? 3 : 8);
  char tname[40];
  size_t i = 0;
  int sat = 0;
  while (suffix[i] && i + 1 < sizeof tname) {
    if (suffix[i] == '_') {
      if (str_starts(suffix + i, "_sat")) sat = 1;
      break;
    }
    tname[i] = suffix[i];
    ++i;
  }
  tname[i] = 0;
  int v = 1;
  int b = clc_base_of_name(tname, strlen_e(tname), &v);
  if (b < 0) { eerr(k, "unknown conversion type"); return undef_val(k); }
  Type *tt = clc_type_base(k->ast_arena, b, v);
  EType target;
  if (!base_etype(k, tt, &target)) return undef_val(k);
  if (e->u.call.nargs < 1) { eerr(k, "conversion builtin without an argument"); return undef_val(k); }
  Val v0 = emit_expr(k, e->u.call.args[0]);
  if (!val_ok(k, v0)) return undef_val(k);
  if (is_bitcast) {
    if (v0.t.ncomp != target.ncomp || target.kind == K_B || v0.t.kind == K_B) {
      eerr(k, "as_ conversion with incompatible types");
      return undef_val(k);
    }
    if (v0.t.kind == target.kind) return convert_val(k, v0, target);
    uint32_t id = new_id(k);
    eop(k, OpBitcast, 3, spv_type(k, target), id, v0.id);
    return mkval(target, id);
  }
  if (sat) {
    if (v0.t.kind == K_F && target.kind == K_I) {
      Val lo, hi;
      EType ft = v0.t;
      if (target.is_unsigned) {
        lo = mkval(ft, ft.ncomp > 1 ? broadcast(k, mkval(et_scalar(K_F, 0), const_f(k, 0.0f)), ft.ncomp).id : const_f(k, 0.0f));
        hi = mkval(ft, ft.ncomp > 1 ? broadcast(k, mkval(et_scalar(K_F, 0), const_f(k, 4294967296.0f)), ft.ncomp).id : const_f(k, 4294967296.0f));
      } else {
        lo = mkval(ft, ft.ncomp > 1 ? broadcast(k, mkval(et_scalar(K_F, 0), const_f(k, -2147483648.0f)), ft.ncomp).id : const_f(k, -2147483648.0f));
        hi = mkval(ft, ft.ncomp > 1 ? broadcast(k, mkval(et_scalar(K_F, 0), const_f(k, 2147483647.0f)), ft.ncomp).id : const_f(k, 2147483647.0f));
      }
      Val a0[2];
      a0[0] = v0; a0[1] = lo;
      v0 = ext2(k, 40, v0, lo, ft);
      v0 = ext2(k, 37, v0, hi, ft);
      (void)a0;
    }
    v0 = convert_val(k, v0, target);
    return v0;
  }
  return convert_val(k, v0, target);
}

/* ---- images and samplers ------------------------------------------------------------------------------------------------ */
typedef struct ImageRef {
  int binding;
  uint32_t meta; /* push word index: width, height, depth, flags|array, order|mips, channel type */
  int dim;
  int array;
} ImageRef;

static int get_image_ref(KE *k, Expr *e, ImageRef *out) {
  if (!e || e->kind != EX_IDENT) { eerr(k, "image argument must be an image variable"); return 0; }
  VarInfo *v = find_var(k, e->u.ident.name);
  if (!v || !v->is_image) { eerr(k, "argument is not an image"); return 0; }
  out->binding = v->image_binding;
  out->meta = v->image_meta;
  out->dim = v->image_dim;
  out->array = v->image_array;
  return 1;
}

static Val get_sampler_value(KE *k, Expr *e) {
  if (e && e->kind == EX_IDENT) {
    VarInfo *v = find_var(k, e->u.ident.name);
    if (v && v->is_sampler) {
      if (v->sampler_meta != 0xffffffffu) return mkval(et_scalar(K_I, 1), push_word(k, v->sampler_meta));
      uint32_t w = load_word_at(k, mkptr(SPACE_POOL, 0, priv_addr(k, v->offset), k->ast->int_t));
      return mkval(et_scalar(K_I, 1), w);
    }
  }
  if (e) {
    Val v = emit_expr(k, e);
    if (val_ok(k, v)) return convert_val(k, v, et_scalar(K_I, 1));
  }
  eerr(k, "argument is not a sampler");
  return mkval(et_scalar(K_I, 1), const_i(k, 0));
}

static Val ik(KE *k, int32_t v) { return mkval(et_scalar(K_I, 0), const_i(k, v)); }
static Val fk(KE *k, float v) { return mkval(et_scalar(K_F, 0), const_f(k, v)); }
static Val i_bool(KE *k, Val cond) {
  if (cond.t.kind == K_B) return cond;
  return convert_val(k, cond, et_scalar(K_B, 0));
}
static Val bool_and(KE *k, Val a, Val b) {
  a = i_bool(k, a);
  b = i_bool(k, b);
  uint32_t id = new_id(k);
  eop(k, OpLogicalAnd, 4, t_bool(k), id, a.id, b.id);
  return mkval(et_scalar(K_B, 0), id);
}
static Val sel_i(KE *k, Val cond, Val a, Val b) {
  cond = i_bool(k, cond);
  a = convert_val(k, a, et_scalar(K_I, 0));
  b = convert_val(k, b, et_scalar(K_I, 0));
  uint32_t id = new_id(k);
  eop(k, OpSelect, 5, t_int(k), id, cond.id, a.id, b.id);
  return mkval(et_scalar(K_I, 0), id);
}
static Val sel_f(KE *k, Val cond, Val a, Val b) {
  cond = i_bool(k, cond);
  a = convert_val(k, a, et_scalar(K_F, 0));
  b = convert_val(k, b, et_scalar(K_F, 0));
  uint32_t id = new_id(k);
  eop(k, OpSelect, 5, t_float(k), id, cond.id, a.id, b.id);
  return mkval(et_scalar(K_F, 0), id);
}
static Val coord_component(KE *k, Val c, int idx);
static Val btrue(KE *k) { return mkval(et_scalar(K_B, 0), const_bool(k, 1)); }
static Val image_push(KE *k, ImageRef *r, uint32_t off) {
  return mkval(et_scalar(K_I, 0), push_word(k, r->meta + off));
}
static Val i_shr_logical(KE *k, Val a, Val b) {
  a = convert_val(k, a, et_scalar(K_I, 0));
  b = convert_val(k, b, et_scalar(K_I, 0));
  uint32_t id = new_id(k);
  eop(k, OpShiftRightLogical, 4, t_int(k), id, a.id, b.id);
  return mkval(et_scalar(K_I, 0), id);
}
static Val image_array_size(KE *k, ImageRef *r) {
  Val w = image_push(k, r, 3);
  return i_shr_logical(k, w, ik(k, 8));
}
static Val image_num_mips_raw(KE *k, ImageRef *r) {
  Val w = image_push(k, r, 4);
  return i_shr_logical(k, w, ik(k, 16));
}
static Val image_nmips(KE *k, ImageRef *r) {
  Val raw = image_num_mips_raw(k, r);
  Val lt = apply_binop(k, OP_LT, raw, ik(k, 1));
  return sel_i(k, lt, ik(k, 1), raw);
}
static Val image_mip_dim(KE *k, ImageRef *r, int axis, Val mip) {
  Val base = image_push(k, r, (uint32_t)axis);
  Val sh = i_shr_logical(k, base, mip);
  Val lt = apply_binop(k, OP_LT, sh, ik(k, 1));
  return sel_i(k, lt, ik(k, 1), sh);
}
static Val clamp_mip_from_lod(KE *k, ImageRef *r, Val lod) {
  Val nm = image_nmips(k, r);
  Val maxl = apply_binop(k, OP_SUB, nm, ik(k, 1));
  Val maxf = convert_val(k, maxl, et_scalar(K_F, 0));
  Val lo = sel_f(k, apply_binop(k, OP_LT, lod, fk(k, 0.0f)), fk(k, 0.0f), lod);
  Val cl = sel_f(k, apply_binop(k, OP_GT, lo, maxf), maxf, lo);
  Val mi = convert_val(k, cl, et_scalar(K_I, 0));
  Val m0 = sel_i(k, apply_binop(k, OP_LT, mi, ik(k, 0)), ik(k, 0), mi);
  return sel_i(k, apply_binop(k, OP_GT, m0, maxl), maxl, m0);
}
static Val gradient_length(KE *k, ImageRef *r, Val g) {
  Val s2 = fk(k, 0.0f);
  for (int d = 0; d < r->dim; ++d) {
    Val gd = convert_val(k, coord_component(k, g, d), et_scalar(K_F, 0));
    Val dimf = convert_val(k, image_push(k, r, (uint32_t)d), et_scalar(K_F, 0));
    Val t = apply_binop(k, OP_MUL, gd, dimf);
    s2 = apply_binop(k, OP_ADD, s2, apply_binop(k, OP_MUL, t, t));
  }
  return ext1(k, 31, s2);
}
static Val gradient_mip(KE *k, ImageRef *r, Val gx, Val gy) {
  Val lx = gradient_length(k, r, gx), ly = gradient_length(k, r, gy);
  Val rho = sel_f(k, apply_binop(k, OP_LT, lx, ly), ly, lx);
  Val pos = apply_binop(k, OP_GT, rho, fk(k, 0.0f));
  Val safe = sel_f(k, pos, rho, fk(k, 1.0f));
  Val lod = ext1(k, 30, safe);
  return clamp_mip_from_lod(k, r, lod);
}

static Val read_texel_words(KE *k, ImageRef *ref, Val mip, Val layer, Val x, Val y, Val z, Val extra_valid) {
  Val mw = image_mip_dim(k, ref, 0, mip), mh = image_mip_dim(k, ref, 1, mip), md = image_mip_dim(k, ref, 2, mip);
  Val zero = ik(k, 0);
  Val inb = bool_and(k, bool_and(k, apply_binop(k, OP_GE, x, zero), apply_binop(k, OP_LT, x, mw)),
                     bool_and(k, bool_and(k, apply_binop(k, OP_GE, y, zero), apply_binop(k, OP_LT, y, mh)),
                              bool_and(k, apply_binop(k, OP_GE, z, zero), apply_binop(k, OP_LT, z, md))));
  if (ref->array) {
    Val sz = image_array_size(k, ref);
    Val lv = bool_and(k, apply_binop(k, OP_GE, layer, zero), apply_binop(k, OP_LT, layer, sz));
    inb = bool_and(k, inb, lv);
  }
  if (extra_valid.id) inb = bool_and(k, inb, extra_valid);
  uint32_t slot = alloc_private(k, 16, 4);
  for (int c = 0; c < 4; ++c) store_word_at(k, mkptr(SPACE_POOL, 0, priv_addr(k, slot + (uint32_t)c * 4), k->ast->int_t), const_i(k, 0));
  uint32_t load_l = new_id(k), done_l = new_id(k);
  eop(k, OpSelectionMerge, 2, done_l, 0);
  eop(k, OpBranchConditional, 3, inb.id, load_l, done_l);
  k->cur_open = 0;
  open_label(k, load_l);
  Val mip_byte = apply_binop(k, OP_MUL, mip, ik(k, 4));
  uint32_t base = load_word_at(k, mkptr(SPACE_BUF, ref->binding, mip_byte.id, k->ast->int_t));
  Val lz = ref->array ? apply_binop(k, OP_ADD, apply_binop(k, OP_MUL, layer, md), z) : z;
  Val yz = apply_binop(k, OP_ADD, apply_binop(k, OP_MUL, lz, mh), y);
  Val pix = apply_binop(k, OP_ADD, apply_binop(k, OP_MUL, yz, mw), x);
  uint32_t pixsh = new_id(k);
  eop(k, OpShiftLeftLogical, 4, t_int(k), pixsh, pix.id, const_i(k, 4));
  uint32_t addr = new_id(k);
  eop(k, OpIAdd, 4, t_int(k), addr, base, pixsh);
  for (int c = 0; c < 4; ++c) {
    uint32_t wa = addr;
    if (c) {
      wa = new_id(k);
      eop(k, OpIAdd, 4, t_int(k), wa, addr, const_i(k, (int32_t)c * 4));
    }
    uint32_t w = load_word_at(k, mkptr(SPACE_BUF, ref->binding, wa, k->ast->int_t));
    store_word_at(k, mkptr(SPACE_POOL, 0, priv_addr(k, slot + (uint32_t)c * 4), k->ast->int_t), w);
  }
  branch(k, done_l);
  open_label(k, done_l);
  return load_slot(k, slot, (EType){K_I, 4, 0, 4});
}

static Val raw_to_float4(KE *k, Val raw) {
  Val parts[4];
  for (int c = 0; c < 4; ++c) {
    Val comp = extract_comp(k, raw, c);
    uint32_t id = new_id(k);
    eop(k, OpBitcast, 3, t_float(k), id, comp.id);
    parts[c] = mkval(et_scalar(K_F, 0), id);
  }
  return construct_vec(k, (EType){K_F, 4, 0, 4}, parts, 4);
}
static Val int4_from_words(KE *k, Val raw, int is_unsigned) {
  Val parts[4];
  EType st = et_scalar(K_I, is_unsigned);
  for (int c = 0; c < 4; ++c) {
    Val comp = extract_comp(k, raw, c);
    comp.t = st;
    parts[c] = comp;
  }
  return construct_vec(k, (EType){K_I, 4, is_unsigned, 4}, parts, 4);
}
static Val raw_from_float4(KE *k, Val v) {
  Val parts[4];
  for (int c = 0; c < 4; ++c) {
    Val comp = convert_val(k, extract_comp(k, v, c), et_scalar(K_F, 0));
    uint32_t id = new_id(k);
    eop(k, OpBitcast, 3, t_int(k), id, comp.id);
    parts[c] = mkval(et_scalar(K_I, 0), id);
  }
  return construct_vec(k, (EType){K_I, 4, 0, 4}, parts, 4);
}
static Val fetch_float4(KE *k, ImageRef *ref, Val mip, Val layer, Val x, Val y, Val z, Val valid) {
  Val raw = read_texel_words(k, ref, mip, layer, x, y, z, valid);
  return raw_to_float4(k, raw);
}
static Val mix_vec(KE *k, Val a, Val b, Val w) {
  Val d = apply_binop(k, OP_SUB, b, a);
  Val m = apply_binop(k, OP_MUL, d, w);
  return apply_binop(k, OP_ADD, a, m);
}

typedef struct AddrResult {
  Val idx;
  Val valid;
} AddrResult;

static AddrResult resolve_axis(KE *k, Val i, Val n, Val addr) {
  AddrResult r;
  Val zero = ik(k, 0), n1 = apply_binop(k, OP_SUB, n, ik(k, 1));
  /* clamp to edge */
  Val ge0 = apply_binop(k, OP_GE, i, zero);
  Val lo = sel_i(k, ge0, i, zero);
  Val ltN = apply_binop(k, OP_LT, lo, n);
  Val clamp = sel_i(k, ltN, lo, n1);
  Val border_valid = bool_and(k, ge0, apply_binop(k, OP_LT, i, n));
  Val border_idx = sel_i(k, border_valid, i, zero);
  /* repeat */
  Val rr = apply_binop(k, OP_MOD, i, n);
  Val rneg = apply_binop(k, OP_LT, rr, zero);
  Val rep = sel_i(k, rneg, apply_binop(k, OP_ADD, rr, n), rr);
  /* mirrored repeat */
  Val period = apply_binop(k, OP_MUL, n, ik(k, 2));
  Val mr = apply_binop(k, OP_MOD, i, period);
  Val mrneg = apply_binop(k, OP_LT, mr, zero);
  Val mrv = sel_i(k, mrneg, apply_binop(k, OP_ADD, mr, period), mr);
  Val ml = apply_binop(k, OP_LT, mrv, n);
  Val mir = sel_i(k, ml, mrv, apply_binop(k, OP_SUB, apply_binop(k, OP_SUB, period, ik(k, 1)), mrv));
  Val is1 = apply_binop(k, OP_EQ, addr, ik(k, 1));
  Val is2 = apply_binop(k, OP_EQ, addr, ik(k, 2));
  Val is0 = apply_binop(k, OP_EQ, addr, ik(k, 0));
  Val is3 = apply_binop(k, OP_EQ, addr, ik(k, 3));
  Val border = apply_binop(k, OP_BOR, is2, is0);
  Val res_idx = ik(k, 0);
  Val res_valid = mkval(et_scalar(K_B, 0), const_bool(k, 0));
  res_idx = sel_i(k, is1, clamp, res_idx);
  res_valid = sel_i(k, is1, ik(k, 1), res_valid);
  res_idx = sel_i(k, border, border_idx, res_idx);
  res_valid = sel_i(k, border, sel_i(k, border_valid, ik(k, 1), ik(k, 0)), res_valid);
  res_idx = sel_i(k, is3, rep, res_idx);
  res_valid = sel_i(k, is3, ik(k, 1), res_valid);
  Val is4 = apply_binop(k, OP_EQ, addr, ik(k, 4));
  res_idx = sel_i(k, is4, mir, res_idx);
  res_valid = sel_i(k, is4, ik(k, 1), res_valid);
  r.idx = res_idx;
  r.valid = convert_val(k, res_valid, et_scalar(K_I, 0));
  r.valid = apply_binop(k, OP_NE, r.valid, zero);
  return r;
}

static Val coord_component(KE *k, Val c, int idx) {
  if (c.t.ncomp <= 1) return idx == 0 ? c : ik(k, 0);
  return extract_comp(k, c, idx);
}

static Val nearest_texel_raw(KE *k, ImageRef *ref, Val mip, Val coord, Val sampler, int has_sampler) {
  Val sizes[3] = {image_mip_dim(k, ref, 0, mip), image_mip_dim(k, ref, 1, mip), image_mip_dim(k, ref, 2, mip)};
  Val zero = ik(k, 0);
  Val has_norm = mkval(et_scalar(K_B, 0), const_bool(k, 0));
  Val addr = ik(k, 0);
  if (has_sampler) {
    Val bits = convert_val(k, sampler, et_scalar(K_I, 1));
    addr = apply_binop(k, OP_BAND, bits, ik(k, 7));
    Val normword = apply_binop(k, OP_BAND, bits, ik(k, 8));
    has_norm = apply_binop(k, OP_NE, normword, zero);
  }
  Val idx[3], valid[3];
  for (int d = 0; d < 3; ++d) {
    if (d >= ref->dim) {
      idx[d] = zero;
      valid[d] = btrue(k);
      continue;
    }
    Val comp = coord_component(k, coord, d);
    Val cf = convert_val(k, comp, et_scalar(K_F, 0));
    Val scaled = apply_binop(k, OP_MUL, cf, convert_val(k, sizes[d], et_scalar(K_F, 0)));
    Val fl = ext1(k, 8, scaled);
    Val nidx = convert_val(k, fl, et_scalar(K_I, 0));
    Val uidx = convert_val(k, comp, et_scalar(K_I, 0));
    Val i = sel_i(k, has_norm, nidx, uidx);
    AddrResult ar = resolve_axis(k, i, sizes[d], addr);
    idx[d] = ar.idx;
    valid[d] = ar.valid;
  }
  Val layer = zero, lvalid = btrue(k);
  if (ref->array) {
    layer = convert_val(k, coord_component(k, coord, ref->dim), et_scalar(K_I, 0));
    Val sz = image_array_size(k, ref);
    lvalid = bool_and(k, apply_binop(k, OP_GE, layer, zero), apply_binop(k, OP_LT, layer, sz));
  }
  Val v = bool_and(k, bool_and(k, valid[0], valid[1]), valid[2]);
  if (ref->array) v = bool_and(k, v, lvalid);
  return read_texel_words(k, ref, mip, layer, idx[0], idx[1], idx[2], v);
}

static Val linear_texel_raw(KE *k, ImageRef *ref, Val mip, Val coord, Val sampler, int has_sampler) {
  Val sizes[3] = {image_mip_dim(k, ref, 0, mip), image_mip_dim(k, ref, 1, mip), image_mip_dim(k, ref, 2, mip)};
  Val zero = ik(k, 0), one = ik(k, 1);
  Val addr = ik(k, 0);
  Val has_norm = mkval(et_scalar(K_B, 0), const_bool(k, 1));
  if (has_sampler) {
    Val bits = convert_val(k, sampler, et_scalar(K_I, 1));
    addr = apply_binop(k, OP_BAND, bits, ik(k, 7));
    Val normword = apply_binop(k, OP_BAND, bits, ik(k, 8));
    has_norm = apply_binop(k, OP_NE, normword, zero);
  }
  Val layer = zero, lvalid = btrue(k);
  if (ref->array) {
    layer = convert_val(k, coord_component(k, coord, ref->dim), et_scalar(K_I, 0));
    Val sz = image_array_size(k, ref);
    lvalid = bool_and(k, apply_binop(k, OP_GE, layer, zero), apply_binop(k, OP_LT, layer, sz));
  }
  Val i0[3], i1[3], wt[3];
  AddrResult r0[3], r1[3];
  for (int d = 0; d < 3; ++d) {
    if (d >= ref->dim) {
      i0[d] = i1[d] = zero;
      wt[d] = fk(k, 0.0f);
      r0[d].idx = r1[d].idx = zero;
      r0[d].valid = r1[d].valid = btrue(k);
      continue;
    }
    Val comp = coord_component(k, coord, d);
    Val cf = convert_val(k, comp, et_scalar(K_F, 0));
    Val sf = convert_val(k, sizes[d], et_scalar(K_F, 0));
    Val normu = apply_binop(k, OP_SUB, apply_binop(k, OP_MUL, cf, sf), fk(k, 0.5f));
    Val rawu = apply_binop(k, OP_SUB, cf, fk(k, 0.5f));
    Val u = sel_f(k, has_norm, normu, rawu);
    Val fl = ext1(k, 8, u);
    Val f0 = convert_val(k, fl, et_scalar(K_I, 0));
    Val f1 = apply_binop(k, OP_ADD, f0, one);
    wt[d] = apply_binop(k, OP_SUB, u, fl);
    r0[d] = resolve_axis(k, f0, sizes[d], addr);
    r1[d] = resolve_axis(k, f1, sizes[d], addr);
    i0[d] = r0[d].idx;
    i1[d] = r1[d].idx;
  }
  Val z0v = r0[2].valid, z1v = r1[2].valid;
  Val c00 = fetch_float4(k, ref, mip, layer, i0[0], i0[1], i0[2], bool_and(k, bool_and(k, bool_and(k, r0[0].valid, r0[1].valid), z0v), lvalid));
  Val c10 = fetch_float4(k, ref, mip, layer, i1[0], i0[1], i0[2], bool_and(k, bool_and(k, bool_and(k, r1[0].valid, r0[1].valid), z0v), lvalid));
  Val c01 = fetch_float4(k, ref, mip, layer, i0[0], i1[1], i0[2], bool_and(k, bool_and(k, bool_and(k, r0[0].valid, r1[1].valid), z0v), lvalid));
  Val c11 = fetch_float4(k, ref, mip, layer, i1[0], i1[1], i0[2], bool_and(k, bool_and(k, bool_and(k, r1[0].valid, r1[1].valid), z0v), lvalid));
  Val top = mix_vec(k, c00, c10, wt[0]);
  Val bot = mix_vec(k, c01, c11, wt[0]);
  Val res = mix_vec(k, top, bot, wt[1]);
  if (ref->dim == 3) {
    Val d00 = fetch_float4(k, ref, mip, layer, i0[0], i0[1], i1[2], bool_and(k, bool_and(k, bool_and(k, r0[0].valid, r0[1].valid), z1v), lvalid));
    Val d10 = fetch_float4(k, ref, mip, layer, i1[0], i0[1], i1[2], bool_and(k, bool_and(k, bool_and(k, r1[0].valid, r0[1].valid), z1v), lvalid));
    Val d01 = fetch_float4(k, ref, mip, layer, i0[0], i1[1], i1[2], bool_and(k, bool_and(k, bool_and(k, r0[0].valid, r1[1].valid), z1v), lvalid));
    Val d11 = fetch_float4(k, ref, mip, layer, i1[0], i1[1], i1[2], bool_and(k, bool_and(k, bool_and(k, r1[0].valid, r1[1].valid), z1v), lvalid));
    Val top2 = mix_vec(k, d00, d10, wt[0]);
    Val bot2 = mix_vec(k, d01, d11, wt[0]);
    Val res2 = mix_vec(k, top2, bot2, wt[1]);
    res = mix_vec(k, res, res2, wt[2]);
  }
  (void)c00;
  return raw_from_float4(k, res);
}

static Val emit_image_read(KE *k, Expr *e, int kind) {
  int na = e->u.call.nargs;
  ImageRef ref;
  Expr *coord_e = 0, *sampler_e = 0;
  int has_sampler = 0;
  if (na < 2 || na > 5) { eerr(k, "invalid number of arguments to read_image builtin"); return undef_val(k); }
  if (!get_image_ref(k, e->u.call.args[0], &ref)) return undef_val(k);
  if (na == 2) {
    coord_e = e->u.call.args[1];
  } else {
    sampler_e = e->u.call.args[1];
    coord_e = e->u.call.args[2];
    has_sampler = 1;
  }
  Val coord = emit_expr(k, coord_e);
  if (!val_ok(k, coord)) return undef_val(k);
  Val sampler = ik(k, 0);
  if (has_sampler) sampler = get_sampler_value(k, sampler_e);
  Val mip = ik(k, 0);
  if (na == 4) {
    Val lod = emit_expr(k, e->u.call.args[3]);
    if (!val_ok(k, lod)) return undef_val(k);
    lod = convert_val(k, lod, et_scalar(K_F, 0));
    mip = clamp_mip_from_lod(k, &ref, lod);
  } else if (na == 5) {
    Val gx = emit_expr(k, e->u.call.args[3]);
    Val gy = emit_expr(k, e->u.call.args[4]);
    if (!val_ok(k, gx) || !val_ok(k, gy)) return undef_val(k);
    EType ft = {K_F, gx.t.ncomp > 0 ? gx.t.ncomp : 1, 0, 4};
    gx = convert_val(k, gx, ft);
    EType ft2 = {K_F, gy.t.ncomp > 0 ? gy.t.ncomp : 1, 0, 4};
    gy = convert_val(k, gy, ft2);
    mip = gradient_mip(k, &ref, gx, gy);
  }
  uint32_t slot = alloc_private(k, 16, 4);
  for (int c = 0; c < 4; ++c) store_word_at(k, mkptr(SPACE_POOL, 0, priv_addr(k, slot + (uint32_t)c * 4), k->ast->int_t), const_i(k, 0));
  if (has_sampler && kind == 0) {
    Val bits = convert_val(k, sampler, et_scalar(K_I, 1));
    Val linword = apply_binop(k, OP_BAND, bits, ik(k, 16));
    Val islin = apply_binop(k, OP_NE, linword, ik(k, 0));
    uint32_t lin_l = new_id(k), near_l = new_id(k), done_l = new_id(k);
    eop(k, OpSelectionMerge, 2, done_l, 0);
    eop(k, OpBranchConditional, 3, islin.id, lin_l, near_l);
    k->cur_open = 0;
    open_label(k, lin_l);
    Val lraw = linear_texel_raw(k, &ref, mip, coord, sampler, 1);
    for (int c = 0; c < 4; ++c) {
      Val comp = extract_comp(k, lraw, c);
      store_word_at(k, mkptr(SPACE_POOL, 0, priv_addr(k, slot + (uint32_t)c * 4), k->ast->int_t), comp.id);
    }
    branch(k, done_l);
    open_label(k, near_l);
    Val nraw = nearest_texel_raw(k, &ref, mip, coord, sampler, 1);
    for (int c = 0; c < 4; ++c) {
      Val comp = extract_comp(k, nraw, c);
      store_word_at(k, mkptr(SPACE_POOL, 0, priv_addr(k, slot + (uint32_t)c * 4), k->ast->int_t), comp.id);
    }
    branch(k, done_l);
    open_label(k, done_l);
  } else {
    Val nraw = nearest_texel_raw(k, &ref, mip, coord, sampler, has_sampler);
    for (int c = 0; c < 4; ++c) {
      Val comp = extract_comp(k, nraw, c);
      store_word_at(k, mkptr(SPACE_POOL, 0, priv_addr(k, slot + (uint32_t)c * 4), k->ast->int_t), comp.id);
    }
  }
  Val raw = load_slot(k, slot, (EType){K_I, 4, 0, 4});
  if (kind == 0) return raw_to_float4(k, raw);
  return int4_from_words(k, raw, kind == 2 ? 1 : 0);
}

static Val emit_image_write(KE *k, Expr *e, int kind) {
  int na = e->u.call.nargs;
  if (na != 3 && na != 4) { eerr(k, "invalid number of arguments to write_image builtin"); return undef_val(k); }
  ImageRef ref;
  if (!get_image_ref(k, e->u.call.args[0], &ref)) return undef_val(k);
  Val coord = emit_expr(k, e->u.call.args[1]);
  if (!val_ok(k, coord)) return undef_val(k);
  Val lod = ik(k, 0);
  Expr *color_e = e->u.call.args[2];
  if (na == 4) {
    Val lv = emit_expr(k, e->u.call.args[2]);
    if (!val_ok(k, lv)) return undef_val(k);
    lod = convert_val(k, lv, et_scalar(K_I, 0));
    color_e = e->u.call.args[3];
  }
  Val color = emit_expr(k, color_e);
  if (!val_ok(k, color)) return undef_val(k);
  EType target;
  if (kind == 0) target = (EType){K_F, 4, 0, 4};
  else target = (EType){K_I, 4, kind == 2 ? 1 : 0, 4};
  color = convert_val(k, color, target);
  Val x = convert_val(k, coord_component(k, coord, 0), et_scalar(K_I, 0));
  Val y = ref.dim >= 2 ? convert_val(k, coord_component(k, coord, 1), et_scalar(K_I, 0)) : ik(k, 0);
  Val z = ref.dim == 3 ? convert_val(k, coord_component(k, coord, 2), et_scalar(K_I, 0)) : ik(k, 0);
  Val layer = ik(k, 0), lvalid = btrue(k);
  if (ref.array) {
    layer = convert_val(k, coord_component(k, coord, ref.dim), et_scalar(K_I, 0));
    Val sz = image_array_size(k, &ref);
    lvalid = bool_and(k, apply_binop(k, OP_GE, layer, ik(k, 0)), apply_binop(k, OP_LT, layer, sz));
  }
  Val mw = image_mip_dim(k, &ref, 0, lod), mh = image_mip_dim(k, &ref, 1, lod), md = image_mip_dim(k, &ref, 2, lod);
  Val zero = ik(k, 0);
  Val valid = bool_and(k, bool_and(k, apply_binop(k, OP_GE, x, zero), apply_binop(k, OP_LT, x, mw)),
                       bool_and(k, bool_and(k, apply_binop(k, OP_GE, y, zero), apply_binop(k, OP_LT, y, mh)),
                                bool_and(k, apply_binop(k, OP_GE, z, zero), apply_binop(k, OP_LT, z, md))));
  if (ref.array) valid = bool_and(k, valid, lvalid);
  Val nm = image_nmips(k, &ref);
  Val mip_ok = bool_and(k, apply_binop(k, OP_GE, lod, zero), apply_binop(k, OP_LT, lod, nm));
  valid = bool_and(k, valid, mip_ok);
  uint32_t store_l = new_id(k), done_l = new_id(k);
  eop(k, OpSelectionMerge, 2, done_l, 0);
  eop(k, OpBranchConditional, 3, valid.id, store_l, done_l);
  k->cur_open = 0;
  open_label(k, store_l);
  Val mip_byte = apply_binop(k, OP_MUL, lod, ik(k, 4));
  uint32_t base = load_word_at(k, mkptr(SPACE_BUF, ref.binding, mip_byte.id, k->ast->int_t));
  Val lz = ref.array ? apply_binop(k, OP_ADD, apply_binop(k, OP_MUL, layer, md), z) : z;
  Val yz = apply_binop(k, OP_ADD, apply_binop(k, OP_MUL, lz, mh), y);
  Val pix = apply_binop(k, OP_ADD, apply_binop(k, OP_MUL, yz, mw), x);
  uint32_t pixsh = new_id(k);
  eop(k, OpShiftLeftLogical, 4, t_int(k), pixsh, pix.id, const_i(k, 4));
  uint32_t addr = new_id(k);
  eop(k, OpIAdd, 4, t_int(k), addr, base, pixsh);
  for (int c = 0; c < 4; ++c) {
    Val comp = extract_comp(k, color, c);
    uint32_t w;
    if (kind == 0) {
      w = new_id(k);
      eop(k, OpBitcast, 3, t_int(k), w, comp.id);
    } else w = comp.id;
    uint32_t wa = addr;
    if (c) {
      wa = new_id(k);
      eop(k, OpIAdd, 4, t_int(k), wa, addr, const_i(k, (int32_t)c * 4));
    }
    uint32_t ptr = word_ptr(k, mkptr(SPACE_BUF, ref.binding, wa, k->ast->int_t));
    eop(k, OpStore, 2, ptr, w);
  }
  branch(k, done_l);
  open_label(k, done_l);
  return mkval(et_scalar(K_I, 0), const_i(k, 0));
}

static Val emit_image_query(KE *k, Expr *e, const char *nm) {
  if (e->u.call.nargs < 1) { eerr(k, "image query without an image argument"); return undef_val(k); }
  ImageRef ref;
  if (!get_image_ref(k, e->u.call.args[0], &ref)) return undef_val(k);
  if (str_eq(nm, "get_image_width")) return mkval(et_scalar(K_I, 1), push_word(k, ref.meta + 0));
  if (str_eq(nm, "get_image_height")) {
    if (ref.dim == 1) return mkval(et_scalar(K_I, 1), const_i(k, 0));
    return mkval(et_scalar(K_I, 1), push_word(k, ref.meta + 1));
  }
  if (str_eq(nm, "get_image_depth")) {
    if (ref.dim != 3) return mkval(et_scalar(K_I, 1), const_i(k, 0));
    return mkval(et_scalar(K_I, 1), push_word(k, ref.meta + 2));
  }
  if (str_eq(nm, "get_image_array_size")) {
    if (!ref.array) return mkval(et_scalar(K_I, 1), const_i(k, 0));
    Val sz = image_array_size(k, &ref);
    return mkval(et_scalar(K_I, 1), sz.id);
  }
  if (str_eq(nm, "get_image_num_mip_levels")) {
    Val raw = image_num_mips_raw(k, &ref);
    return mkval(et_scalar(K_I, 1), raw.id);
  }
  if (str_eq(nm, "get_image_channel_order")) {
    Val w = image_push(k, &ref, 4);
    Val c = apply_binop(k, OP_BAND, w, ik(k, 0xffff));
    return mkval(et_scalar(K_I, 1), c.id);
  }
  if (str_eq(nm, "get_image_channel_data_type")) return mkval(et_scalar(K_I, 1), push_word(k, ref.meta + 5));
  if (str_eq(nm, "get_image_dim")) {
    Val w = mkval(et_scalar(K_I, 0), push_word(k, ref.meta + 0));
    Val h = mkval(et_scalar(K_I, 0), ref.dim == 1 ? const_i(k, 0) : push_word(k, ref.meta + 1));
    Val d = mkval(et_scalar(K_I, 0), push_word(k, ref.meta + 2));
    if (ref.dim == 3) {
      Val parts[4] = {w, h, d, ik(k, 0)};
      return construct_vec(k, (EType){K_I, 4, 0, 4}, parts, 4);
    }
    Val parts[2] = {w, h};
    return construct_vec(k, (EType){K_I, 2, 0, 4}, parts, 2);
  }
  eerr(k, "unknown image query");
  return undef_val(k);
}

/* ---- calls --------------------------------------------------------------------------------------------------------------- */
static Function *find_user_fn(KE *k, const char *name) {
  for (Function *f = k->ast->functions; f; f = f->next)
    if (f->name && str_eq(f->name, name)) return f;
  return 0;
}

static Val inline_call(KE *k, Function *f, Expr *call) {
  if (k->inline_depth > 8) { eerr(k, "helper call depth too large (recursion is not supported)"); return undef_val(k); }
  for (int i = 0; i < k->ncall_names; ++i)
    if (str_eq(k->call_names[i], f->name)) { eerr(k, "recursive helper functions are not supported"); return undef_val(k); }
  if (call->u.call.nargs < f->param_count) { eerr(k, "too few arguments in a helper call"); return undef_val(k); }
  int has_res = 1;
  EType ret_et;
  ret_et = et_scalar(K_I, 0);
  if (!f->ret || (f->ret->kind == TK_BASE && f->ret->base == B_VOID)) has_res = 0;
  else if (f->ret->kind != TK_BASE) { eerr(k, "helper functions returning pointers or structs are not supported"); return undef_val(k); }
  else if (!base_etype(k, f->ret, &ret_et)) return undef_val(k);
  struct {
    uint32_t off;
    int is_ptr;
    int space;
    int binding;
    int is_image;
    int image_binding;
    int image_dim;
    int image_array;
    uint32_t image_meta;
    int is_sampler;
  } av[32];
  for (int i = 0; i < f->param_count; ++i) {
    Param *pm = &f->params[i];
    Expr *arg = call->u.call.args[i];
    for (size_t z = 0; z < sizeof av[i]; ++z) ((unsigned char *)&av[i])[z] = 0;
    if (!pm->type) { eerr(k, "parameter without a type"); return undef_val(k); }
    if (pm->type->kind == TK_IMAGE) {
      ImageRef ir;
      if (!get_image_ref(k, arg, &ir)) return undef_val(k);
      av[i].is_image = 1;
      av[i].image_binding = ir.binding;
      av[i].image_dim = ir.dim;
      av[i].image_array = ir.array;
      av[i].image_meta = ir.meta;
    } else if (pm->type->kind == TK_SAMPLER) {
      Val sv = get_sampler_value(k, arg);
      if (!val_ok(k, sv)) return undef_val(k);
      sv = convert_val(k, sv, et_scalar(K_I, 1));
      uint32_t off = alloc_private(k, 4, 4);
      store_word_at(k, mkptr(SPACE_POOL, 0, priv_addr(k, off), k->ast->int_t), sv.id);
      av[i].is_sampler = 1;
      av[i].off = off;
    } else if (pm->type->kind == TK_PTR) {
      Ptr p = emit_ptr(k, arg);
      if (k->failed) return undef_val(k);
      uint32_t off = alloc_private(k, 4, 4);
      Ptr slot = mkptr(SPACE_POOL, 0, priv_addr(k, off), k->ast->int_t);
      store_word_at(k, slot, p.addr);
      av[i].off = off;
      av[i].is_ptr = 1;
      av[i].space = p.space;
      av[i].binding = p.binding;
    } else if (pm->type->kind == TK_BASE) {
      EType et;
      if (!base_etype(k, pm->type, &et)) return undef_val(k);
      Val v = emit_expr(k, arg);
      if (!val_ok(k, v)) return undef_val(k);
      v = convert_val(k, v, et);
      uint32_t align = clc_type_align(pm->type);
      uint32_t off = alloc_private(k, clc_type_size(pm->type), align);
      Ptr slot = mkptr(SPACE_POOL, 0, priv_addr(k, off), pm->type);
      store_typed_ptr(k, slot, v);
      av[i].off = off;
      av[i].is_ptr = 0;
    } else {
      eerr(k, "unsupported helper parameter type");
      return undef_val(k);
    }
  }
  uint32_t flag_off = alloc_private(k, 4, 4);
  store_word_at(k, mkptr(SPACE_POOL, 0, priv_addr(k, flag_off), k->ast->int_t), const_i(k, 0));
  uint32_t res_off = 0;
  if (has_res) res_off = alloc_private(k, (uint32_t)ret_et.ncomp * 4, 4);
  scope_push(k);
  for (int i = 0; i < f->param_count; ++i) {
    Param *pm = &f->params[i];
    VarInfo *vi = add_var(k, pm->name, pm->type);
    if (!vi) return undef_val(k);
    if (av[i].is_image) {
      vi->is_image = 1;
      vi->image_binding = av[i].image_binding;
      vi->image_dim = av[i].image_dim;
      vi->image_array = av[i].image_array;
      vi->image_meta = av[i].image_meta;
      continue;
    }
    if (av[i].is_sampler) {
      vi->is_sampler = 1;
      vi->sampler_meta = 0xffffffffu;
      vi->space = SP_PRIVATE;
      vi->offset = av[i].off;
      continue;
    }
    vi->offset = av[i].off;
    vi->is_ptr = av[i].is_ptr;
    if (vi->is_ptr) {
      vi->space = SP_PRIVATE;
      vi->ptr_space = av[i].space;
      vi->ptr_binding = av[i].binding;
      vi->binding_known = 1;
    } else {
      vi->space = SP_PRIVATE;
    }
  }
  uint32_t header = new_id(k), test = new_id(k), body_l = new_id(k), cont = new_id(k), merge_l = new_id(k);
  branch(k, header);
  open_label(k, header);
  eop(k, OpLoopMerge, 3, merge_l, cont, 0);
  eop(k, OpBranch, 1, test);
  open_label(k, test);
  uint32_t flag = load_word_at(k, mkptr(SPACE_POOL, 0, priv_addr(k, flag_off), k->ast->int_t));
  uint32_t fnz = new_id(k);
  eop(k, OpINotEqual, 4, t_bool(k), fnz, flag, const_i(k, 0));
  eop(k, OpBranchConditional, 3, fnz, merge_l, body_l);
  open_label(k, body_l);
  RetCtx rc;
  rc.cont = cont;
  rc.flag_off = flag_off;
  rc.result_off = res_off;
  rc.ret_type = f->ret;
  rc.has_result = has_res;
  rc.prev = k->ret;
  k->ret = &rc;
  k->call_names[k->ncall_names++] = f->name;
  ++k->inline_depth;
  if (f->body && k->cur_open) emit_stmt(k, f->body);
  --k->inline_depth;
  --k->ncall_names;
  k->ret = rc.prev;
  if (k->cur_open) {
    store_word_at(k, mkptr(SPACE_POOL, 0, priv_addr(k, flag_off), k->ast->int_t), const_i(k, 1));
    branch(k, cont);
  }
  open_label(k, cont);
  eop(k, OpBranch, 1, header);
  open_label(k, merge_l);
  scope_pop(k);
  if (has_res) {
    Ptr rp = mkptr(SPACE_POOL, 0, priv_addr(k, res_off), f->ret);
    Val r = load_typed_ptr(k, rp);
    r = convert_val(k, r, ret_et);
    return r;
  }
  return mkval(et_scalar(K_I, 0), const_i(k, 0));
}

static Val emit_vload(KE *k, Expr *e, int n) {
  if (e->u.call.nargs < 2) { eerr(k, "vload with too few arguments"); return undef_val(k); }
  Val off = emit_expr(k, e->u.call.args[0]);
  Ptr p = emit_ptr(k, e->u.call.args[1]);
  if (k->failed) return undef_val(k);
  if (!p.pointee || p.pointee->kind != TK_BASE || p.pointee->vec != 1) { eerr(k, "vload from a non-scalar pointer"); return undef_val(k); }
  int is_unsigned = 0;
  int csize = clc_base_size(p.pointee->base, &is_unsigned);
  Ptr base = adjust_ptr_arith(k, p, off, 0);
  base = ptr_add_const(k, base, (int32_t)((n - 1) * csize));
  /* adjust again so offset is scaled by n elements: base = p + off*n*csize */
  EType st;
  if (!base_etype(k, p.pointee, &st)) return undef_val(k);
  EType rt = st;
  rt.ncomp = n;
  Val parts[4];
  Ptr start = p;
  {
    Val idx = convert_val(k, off, et_scalar(K_I, 1));
    uint32_t addr = p.addr;
    if (n * csize != 0) {
      uint32_t scaled;
      uint32_t scale = (uint32_t)(n * csize);
      if ((scale & (scale - 1)) == 0) {
        uint32_t sh = 0;
        while ((1u << sh) < scale) ++sh;
        scaled = new_id(k);
        eop(k, OpShiftLeftLogical, 4, t_int(k), scaled, idx.id, const_i(k, (int32_t)sh));
      } else {
        scaled = new_id(k);
        eop(k, OpIMul, 4, t_int(k), scaled, idx.id, const_i(k, (int32_t)scale));
      }
      uint32_t na = new_id(k);
      eop(k, OpIAdd, 4, t_int(k), na, addr, scaled);
      start.addr = na;
    }
  }
  (void)base;
  for (int c = 0; c < n; ++c) {
    Ptr cp = ptr_add_const(k, start, (int32_t)(c * csize));
    Val v = load_scalar_base(k, cp, p.pointee->base);
    parts[c] = convert_val(k, v, st);
  }
  return construct_vec(k, rt, parts, n);
}

static Val emit_vstore(KE *k, Expr *e, int n) {
  if (e->u.call.nargs < 3) { eerr(k, "vstore with too few arguments"); return undef_val(k); }
  Val v = emit_expr(k, e->u.call.args[0]);
  if (!val_ok(k, v)) return undef_val(k);
  Val off = emit_expr(k, e->u.call.args[1]);
  Ptr p = emit_ptr(k, e->u.call.args[2]);
  if (k->failed) return undef_val(k);
  if (!p.pointee || p.pointee->kind != TK_BASE || p.pointee->vec != 1) { eerr(k, "vstore to a non-scalar pointer"); return undef_val(k); }
  int is_unsigned = 0;
  int csize = clc_base_size(p.pointee->base, &is_unsigned);
  Val idx = convert_val(k, off, et_scalar(K_I, 1));
  uint32_t scale = (uint32_t)(n * csize);
  uint32_t scaled;
  if (scale == 0) scaled = const_i(k, 0);
  else if ((scale & (scale - 1)) == 0) {
    uint32_t sh = 0;
    while ((1u << sh) < scale) ++sh;
    scaled = new_id(k);
    eop(k, OpShiftLeftLogical, 4, t_int(k), scaled, idx.id, const_i(k, (int32_t)sh));
  } else {
    scaled = new_id(k);
    eop(k, OpIMul, 4, t_int(k), scaled, idx.id, const_i(k, (int32_t)scale));
  }
  uint32_t na = new_id(k);
  eop(k, OpIAdd, 4, t_int(k), na, p.addr, scaled);
  Ptr start = p;
  start.addr = na;
  EType et;
  if (!base_etype(k, p.pointee, &et)) return undef_val(k);
  EType vt = et;
  vt.ncomp = n;
  v = convert_val(k, v, vt);
  for (int c = 0; c < n; ++c) {
    Val comp = extract_comp(k, v, c);
    EType st = et;
    st.ncomp = 1;
    comp = convert_val(k, comp, st);
    Ptr cp = ptr_add_const(k, start, (int32_t)(c * csize));
    store_scalar_base(k, cp, p.pointee->base, comp);
  }
  return mkval(et_scalar(K_I, 0), const_i(k, 0));
}

static Val emit_call(KE *k, Expr *e) {
  const char *raw = e->u.call.name;
  if (!raw) { eerr(k, "indirect function calls are not supported"); return undef_val(k); }
  Function *uf = find_user_fn(k, raw);
  if (uf && uf->body) return inline_call(k, uf, e);
  char nm[64];
  norm_name(raw, nm, sizeof nm);
  int na = e->u.call.nargs;
  /* work-item functions */
  if (str_eq(nm, "get_global_id") || str_eq(nm, "get_local_id") || str_eq(nm, "get_group_id")) {
    if (na < 1) { eerr(k, "work-item builtin without a dimension"); return undef_val(k); }
    Val dim = emit_expr(k, e->u.call.args[0]);
    uint32_t var = str_eq(nm, "get_global_id") ? k->builtin_global : str_eq(nm, "get_local_id") ? k->builtin_local : k->builtin_group;
    Val v = builtin_load_vec3(k, var);
    if (str_eq(nm, "get_global_id")) {
      uint32_t base = k->meta.system_offset / 4;
      Val parts[3];
      for (int d = 0; d < 3; ++d) parts[d] = mkval(et_scalar(K_I, 1), push_word(k, base + CLC_SYS_GLOBAL_OFFSET + (uint32_t)d));
      Val offs = construct_vec(k, (EType){K_I, 3, 1, 4}, parts, 3);
      uint32_t sum = new_id(k);
      eop(k, OpIAdd, 4, t_vector(k, K_I, 3), sum, v.id, offs.id);
      v = mkval((EType){K_I, 3, 1, 4}, sum);
    }
    return select3(k, v, dim);
  }
  if (str_eq(nm, "get_global_size") || str_eq(nm, "get_local_size") || str_eq(nm, "get_num_groups") || str_eq(nm, "get_global_offset")) {
    if (na < 1) { eerr(k, "work-item builtin without a dimension"); return undef_val(k); }
    Val dim = emit_expr(k, e->u.call.args[0]);
    int which = str_eq(nm, "get_global_size") ? CLC_SYS_GLOBAL_SIZE : str_eq(nm, "get_local_size") ? CLC_SYS_LOCAL_SIZE :
                str_eq(nm, "get_num_groups") ? CLC_SYS_NUM_GROUPS : CLC_SYS_GLOBAL_OFFSET;
    return sys_word_sel(k, which, dim);
  }
  if (str_eq(nm, "get_work_dim")) return sys_word(k, CLC_SYS_WORK_DIM);
  /* image and sampler builtins */
  if (str_eq(nm, "read_imagef")) return emit_image_read(k, e, 0);
  if (str_eq(nm, "read_imagei")) return emit_image_read(k, e, 1);
  if (str_eq(nm, "read_imageui")) return emit_image_read(k, e, 2);
  if (str_eq(nm, "write_imagef")) return emit_image_write(k, e, 0);
  if (str_eq(nm, "write_imagei")) return emit_image_write(k, e, 1);
  if (str_eq(nm, "write_imageui")) return emit_image_write(k, e, 2);
  if (str_eq(nm, "get_image_width") || str_eq(nm, "get_image_height") || str_eq(nm, "get_image_depth") ||
      str_eq(nm, "get_image_dim") || str_eq(nm, "get_image_channel_order") || str_eq(nm, "get_image_channel_data_type") ||
      str_eq(nm, "get_image_array_size") || str_eq(nm, "get_image_num_mip_levels"))
    return emit_image_query(k, e, nm);
  /* barriers */
  if (str_eq(nm, "barrier") || str_eq(nm, "work_group_barrier")) {
    if (na >= 1) (void)emit_expr(k, e->u.call.args[0]);
    eop(k, OpControlBarrier, 3, const_i(k, 2), const_i(k, 1), const_i(k, 0x308));
    return mkval(et_scalar(K_I, 0), const_i(k, 0));
  }
  if (str_eq(nm, "mem_fence") || str_eq(nm, "read_mem_fence") || str_eq(nm, "write_mem_fence")) {
    if (na >= 1) (void)emit_expr(k, e->u.call.args[0]);
    eop(k, OpMemoryBarrier, 2, const_i(k, 1), const_i(k, 0x308));
    return mkval(et_scalar(K_I, 0), const_i(k, 0));
  }
  if (str_starts(nm, "atomic_")) return emit_atomic(k, e, nm);
  if (str_starts(raw, "convert_")) return emit_convert_builtin(k, e, raw, 0);
  if (str_starts(raw, "as_")) return emit_convert_builtin(k, e, raw, 1);
  if (str_starts(nm, "vload")) {
    int n = 0;
    for (const char *p = nm + 5; *p >= '0' && *p <= '9'; ++p) n = n * 10 + (*p - '0');
    if (n < 2 || n > 4) { eerr(k, "unsupported vload width"); return undef_val(k); }
    return emit_vload(k, e, n);
  }
  if (str_starts(nm, "vstore")) {
    int n = 0;
    for (const char *p = nm + 6; *p >= '0' && *p <= '9'; ++p) n = n * 10 + (*p - '0');
    if (n < 2 || n > 4) { eerr(k, "unsupported vstore width"); return undef_val(k); }
    return emit_vstore(k, e, n);
  }
  /* math builtins */
  static const struct { const char *name; int ext; } ext1_names[] = {
    {"floor", 8}, {"ceil", 9}, {"trunc", 3}, {"round", 1}, {"rint", 2}, {"fract", 10}, {"sqrt", 31},
    {"rsqrt", 32}, {"sin", 13}, {"cos", 14}, {"tan", 15}, {"exp", 27}, {"log", 28}, {"exp2", 29},
    {"log2", 30}, {"radians", 11}, {"degrees", 12}
  };
  for (size_t i = 0; i < sizeof ext1_names / sizeof ext1_names[0]; ++i) {
    if (str_eq(nm, ext1_names[i].name)) {
      if (na < 1) { eerr(k, "math builtin without an argument"); return undef_val(k); }
      Val a = emit_expr(k, e->u.call.args[0]);
      if (!val_ok(k, a)) return undef_val(k);
      EType ft = et_scalar(K_F, 0);
      ft.ncomp = a.t.ncomp;
      a = convert_val(k, a, ft);
      return ext1(k, (uint32_t)ext1_names[i].ext, a);
    }
  }
  if (str_eq(nm, "pow")) {
    if (na < 2) { eerr(k, "pow without two arguments"); return undef_val(k); }
    Val a = emit_expr(k, e->u.call.args[0]), b = emit_expr(k, e->u.call.args[1]);
    if (!val_ok(k, a) || !val_ok(k, b)) return undef_val(k);
    Val common = common_ab(k, &a, &b);
    EType ft = et_scalar(K_F, 0);
    ft.ncomp = common.t.ncomp;
    a = convert_val(k, a, ft);
    b = convert_val(k, b, ft);
    return ext2(k, 26, a, b, ft);
  }
  if (str_eq(nm, "fma") || str_eq(nm, "mad")) {
    if (na < 3) { eerr(k, "fma without three arguments"); return undef_val(k); }
    Val a = emit_expr(k, e->u.call.args[0]), b = emit_expr(k, e->u.call.args[1]), c = emit_expr(k, e->u.call.args[2]);
    if (!val_ok(k, a) || !val_ok(k, b) || !val_ok(k, c)) return undef_val(k);
    (void)common_ab(k, &a, &b);
    EType ft = et_scalar(K_F, 0);
    ft.ncomp = a.t.ncomp;
    a = convert_val(k, a, ft);
    b = convert_val(k, b, ft);
    c = convert_val(k, c, ft);
    return ext3(k, 50, a, b, c, ft);
  }
  if (str_eq(nm, "min") || str_eq(nm, "max")) {
    if (na < 2) { eerr(k, "min/max without two arguments"); return undef_val(k); }
    Val a = emit_expr(k, e->u.call.args[0]), b = emit_expr(k, e->u.call.args[1]);
    if (!val_ok(k, a) || !val_ok(k, b)) return undef_val(k);
    Val common = common_ab(k, &a, &b);
    int ismin = str_eq(nm, "min");
    uint32_t id;
    if (common.t.kind == K_F) id = ismin ? 37 : 40;
    else id = common.t.is_unsigned ? (ismin ? 38 : 41) : (ismin ? 39 : 42);
    return ext2(k, id, a, b, common.t);
  }
  if (str_eq(nm, "clamp")) {
    if (na < 3) { eerr(k, "clamp without three arguments"); return undef_val(k); }
    Val a = emit_expr(k, e->u.call.args[0]), b = emit_expr(k, e->u.call.args[1]), c = emit_expr(k, e->u.call.args[2]);
    if (!val_ok(k, a) || !val_ok(k, b) || !val_ok(k, c)) return undef_val(k);
    Val common = common_ab(k, &b, &c);
    EType rt = common.t;
    a = convert_val(k, a, rt);
    b = convert_val(k, b, rt);
    c = convert_val(k, c, rt);
    uint32_t id = rt.kind == K_F ? 43 : rt.is_unsigned ? 44 : 45;
    return ext3(k, id, a, b, c, rt);
  }
  if (str_eq(nm, "mix")) {
    if (na < 3) { eerr(k, "mix without three arguments"); return undef_val(k); }
    Val a = emit_expr(k, e->u.call.args[0]), b = emit_expr(k, e->u.call.args[1]), c = emit_expr(k, e->u.call.args[2]);
    if (!val_ok(k, a) || !val_ok(k, b) || !val_ok(k, c)) return undef_val(k);
    (void)common_ab(k, &a, &b);
    EType ft = et_scalar(K_F, 0);
    ft.ncomp = a.t.ncomp;
    a = convert_val(k, a, ft);
    b = convert_val(k, b, ft);
    c = convert_val(k, c, ft);
    return ext3(k, 46, a, b, c, ft);
  }
  if (str_eq(nm, "step")) {
    if (na < 2) { eerr(k, "step without two arguments"); return undef_val(k); }
    Val a = emit_expr(k, e->u.call.args[0]), b = emit_expr(k, e->u.call.args[1]);
    if (!val_ok(k, a) || !val_ok(k, b)) return undef_val(k);
    Val common = common_ab(k, &a, &b);
    EType ft = et_scalar(K_F, 0);
    ft.ncomp = common.t.ncomp;
    a = convert_val(k, a, ft);
    b = convert_val(k, b, ft);
    return ext2(k, 48, a, b, ft);
  }
  if (str_eq(nm, "smoothstep")) {
    if (na < 3) { eerr(k, "smoothstep without three arguments"); return undef_val(k); }
    Val a = emit_expr(k, e->u.call.args[0]), b = emit_expr(k, e->u.call.args[1]), c = emit_expr(k, e->u.call.args[2]);
    if (!val_ok(k, a) || !val_ok(k, b) || !val_ok(k, c)) return undef_val(k);
    Val common = common_ab(k, &a, &b);
    EType ft = et_scalar(K_F, 0);
    ft.ncomp = common.t.ncomp;
    a = convert_val(k, a, ft);
    b = convert_val(k, b, ft);
    c = convert_val(k, c, ft);
    return ext3(k, 49, a, b, c, ft);
  }
  if (str_eq(nm, "abs") || str_eq(nm, "fabs")) {
    if (na < 1) { eerr(k, "abs without an argument"); return undef_val(k); }
    Val a = emit_expr(k, e->u.call.args[0]);
    if (!val_ok(k, a)) return undef_val(k);
    if (a.t.kind == K_F) return ext1(k, 4, a);
    if (a.t.kind == K_B) return convert_val(k, a, et_scalar(K_I, 0));
    if (a.t.is_unsigned) return a;
    return ext1(k, 5, a);
  }
  if (str_eq(nm, "sign")) {
    if (na < 1) { eerr(k, "sign without an argument"); return undef_val(k); }
    Val a = emit_expr(k, e->u.call.args[0]);
    if (!val_ok(k, a)) return undef_val(k);
    if (a.t.kind == K_F) return ext1(k, 6, a);
    EType it = a.t;
    it.is_unsigned = 0;
    a = convert_val(k, a, it);
    EType st = it;
    st.ncomp = 1;
    Val zero = mkval(st, const_i(k, 0));
    if (it.ncomp > 1) zero = broadcast(k, zero, it.ncomp);
    Val gt = convert_val(k, apply_binop(k, OP_GT, a, zero), it);
    Val lt = convert_val(k, apply_binop(k, OP_LT, a, zero), it);
    return apply_binop(k, OP_SUB, gt, lt);
  }
  if (str_eq(nm, "dot")) {
    if (na < 2) { eerr(k, "dot without two arguments"); return undef_val(k); }
    Val a = emit_expr(k, e->u.call.args[0]), b = emit_expr(k, e->u.call.args[1]);
    if (!val_ok(k, a) || !val_ok(k, b)) return undef_val(k);
    (void)common_ab(k, &a, &b);
    EType ft = et_scalar(K_F, 0);
    ft.ncomp = a.t.ncomp;
    a = convert_val(k, a, ft);
    b = convert_val(k, b, ft);
    return dot_val(k, a, b);
  }
  if (str_eq(nm, "length")) {
    if (na < 1) { eerr(k, "length without an argument"); return undef_val(k); }
    Val a = emit_expr(k, e->u.call.args[0]);
    if (!val_ok(k, a)) return undef_val(k);
    EType ft = et_scalar(K_F, 0);
    ft.ncomp = a.t.ncomp;
    a = convert_val(k, a, ft);
    Val d = dot_val(k, a, a);
    return ext1(k, 31, d);
  }
  if (str_eq(nm, "distance")) {
    if (na < 2) { eerr(k, "distance without two arguments"); return undef_val(k); }
    Val a = emit_expr(k, e->u.call.args[0]), b = emit_expr(k, e->u.call.args[1]);
    if (!val_ok(k, a) || !val_ok(k, b)) return undef_val(k);
    (void)common_ab(k, &a, &b);
    EType ft = et_scalar(K_F, 0);
    ft.ncomp = a.t.ncomp;
    a = convert_val(k, a, ft);
    b = convert_val(k, b, ft);
    Val d = apply_binop(k, OP_SUB, a, b);
    Val dd = dot_val(k, d, d);
    return ext1(k, 31, dd);
  }
  if (str_eq(nm, "normalize")) {
    if (na < 1) { eerr(k, "normalize without an argument"); return undef_val(k); }
    Val a = emit_expr(k, e->u.call.args[0]);
    if (!val_ok(k, a)) return undef_val(k);
    EType ft = et_scalar(K_F, 0);
    ft.ncomp = a.t.ncomp;
    a = convert_val(k, a, ft);
    Val d = dot_val(k, a, a);
    Val rs = ext1(k, 32, d);
    if (a.t.ncomp > 1) rs = broadcast(k, rs, a.t.ncomp);
    rs.t = ft;
    return apply_binop(k, OP_MUL, a, rs);
  }
  if (str_eq(nm, "cross")) {
    if (na < 2) { eerr(k, "cross without two arguments"); return undef_val(k); }
    Val a = emit_expr(k, e->u.call.args[0]), b = emit_expr(k, e->u.call.args[1]);
    if (!val_ok(k, a) || !val_ok(k, b)) return undef_val(k);
    EType ft = et_scalar(K_F, 0);
    ft.ncomp = 3;
    a = convert_val(k, a, ft);
    b = convert_val(k, b, ft);
    return ext2(k, 68, a, b, ft);
  }
  if (str_eq(nm, "select")) {
    if (na < 3) { eerr(k, "select without three arguments"); return undef_val(k); }
    Val a = emit_expr(k, e->u.call.args[0]), b = emit_expr(k, e->u.call.args[1]), c = emit_expr(k, e->u.call.args[2]);
    if (!val_ok(k, a) || !val_ok(k, b) || !val_ok(k, c)) return undef_val(k);
    Val common = common_ab(k, &a, &b);
    EType bt = et_scalar(K_B, 0);
    bt.ncomp = common.t.ncomp;
    if (c.t.ncomp == 1 && bt.ncomp > 1) c = broadcast(k, convert_val(k, c, et_scalar(K_B, 0)), bt.ncomp);
    else c = convert_val(k, c, bt);
    uint32_t id = new_id(k);
    eop(k, OpSelect, 5, spv_type(k, common.t), id, c.id, a.id, b.id);
    return mkval(common.t, id);
  }
  eerr(k, "unsupported built-in function");
  clc_logf(k->prog, "note: kernel %s line %d: function %s\n", k->fn ? k->fn->name : "?", e->line, raw);
  return undef_val(k);
}

/* ---- statements ---------------------------------------------------------------------------------------------------------- */
static int emit_return(KE *k, Stmt *s) {
  if (!k->ret) { eerr(k, "return outside a function body"); return 0; }
  RetCtx *rc = k->ret;
  if (rc->has_result && s->u.jump.value) {
    EType et;
    if (!base_etype(k, rc->ret_type, &et)) return 0;
    Val v = emit_expr(k, s->u.jump.value);
    if (!val_ok(k, v)) return 0;
    v = convert_val(k, v, et);
    Ptr rp = mkptr(SPACE_POOL, 0, priv_addr(k, rc->result_off), rc->ret_type);
    store_typed_ptr(k, rp, v);
  }
  store_word_at(k, mkptr(SPACE_POOL, 0, priv_addr(k, rc->flag_off), k->ast->int_t), const_i(k, 1));
  branch(k, rc->cont);
  return 1;
}

static int emit_stmt(KE *k, Stmt *s) {
  if (!s || k->failed) return !k->failed;
  if (!k->cur_open) return 1; /* dead code after return/break/continue */
  k->line = s->line;
  switch (s->kind) {
    case ST_EMPTY: return 1;
    case ST_EXPR:
      (void)emit_expr(k, s->u.expr);
      return !k->failed;
    case ST_BLOCK: {
      scope_push(k);
      for (int i = 0; i < s->u.block.count; ++i) {
        if (k->failed) break;
        if (!emit_stmt(k, s->u.block.items[i])) break;
      }
      scope_pop(k);
      return !k->failed;
    }
    case ST_DECL: {
      for (int i = 0; i < s->u.decl.count; ++i) {
        VarDecl *vd = s->u.decl.vars[i];
        if (!vd || !vd->type) { eerr(k, "bad variable declaration"); return 0; }
        k->line = vd->line;
        Type *t = vd->type;
        if (t->kind == TK_BASE && t->base == B_VOID) { eerr(k, "variable of type void"); return 0; }
        if (t->kind == TK_IMAGE) { eerr(k, "image variables are only supported as kernel or helper arguments"); return 0; }
        if (t->kind == TK_SAMPLER) {
          uint32_t off = alloc_private(k, 4, 4);
          VarInfo *vi = add_var(k, vd->name, t);
          if (!vi) return 0;
          vi->space = SP_PRIVATE;
          vi->offset = off;
          vi->is_sampler = 1;
          vi->sampler_meta = 0xffffffffu;
          if (vd->init) {
            Val sv = emit_expr(k, vd->init);
            if (!val_ok(k, sv)) return 0;
            sv = convert_val(k, sv, et_scalar(K_I, 1));
            store_word_at(k, mkptr(SPACE_POOL, 0, priv_addr(k, off), k->ast->int_t), sv.id);
          }
          continue;
        }
        if (t->kind == TK_PTR) {
          uint32_t off = alloc_private(k, 4, 4);
          VarInfo *vi = add_var(k, vd->name, t);
          if (!vi) return 0;
          vi->space = SP_PRIVATE;
          vi->offset = off;
          vi->is_ptr = 1;
          vi->ptr_space = t->space == SP_LOCAL ? SPACE_POOL : SPACE_BUF;
          vi->ptr_binding = 0;
          vi->binding_known = 0;
          if (vd->init) {
            Ptr p = emit_ptr(k, vd->init);
            if (k->failed) return 0;
            Ptr slot = mkptr(SPACE_POOL, 0, priv_addr(k, off), k->ast->int_t);
            store_word_at(k, slot, p.addr);
            vi->ptr_space = p.space;
            if (p.space == SPACE_BUF) {
              vi->ptr_binding = p.binding;
              vi->binding_known = 1;
            } else {
              vi->binding_known = 1;
            }
          }
          continue;
        }
        uint32_t size = clc_type_size(t);
        uint32_t align = clc_type_align(t);
        if (align < 4) align = 4;
        if (vd->space == SP_LOCAL) {
          uint32_t off = alloc_static_local(k, size, align);
          VarInfo *vi = add_var(k, vd->name, t);
          if (!vi) return 0;
          vi->space = SP_LOCAL;
          vi->offset = off;
          if (vd->init) {
            Ptr p = mkptr(SPACE_POOL, 0, pool_addr(k, off), t);
            store_initializer(k, p, t, vd->init);
          }
        } else {
          uint32_t off = alloc_private(k, size, align);
          VarInfo *vi = add_var(k, vd->name, t);
          if (!vi) return 0;
          vi->space = SP_PRIVATE;
          vi->offset = off;
          if (vd->init) {
            Ptr p = mkptr(SPACE_POOL, 0, priv_addr(k, off), t);
            store_initializer(k, p, t, vd->init);
          }
        }
        if (k->failed) return 0;
      }
      return 1;
    }
    case ST_IF: {
      Val cond = bool_to_cond(k, emit_expr(k, s->u.ifs.cond));
      if (!val_ok(k, cond)) return 0;
      uint32_t then_l = new_id(k), merge_l = new_id(k);
      uint32_t else_l = s->u.ifs.else_s ? new_id(k) : merge_l;
      eop(k, OpSelectionMerge, 2, merge_l, 0);
      eop(k, OpBranchConditional, 3, cond.id, then_l, else_l);
      k->cur_open = 0;
      open_label(k, then_l);
      if (!emit_stmt(k, s->u.ifs.then_s)) return 0;
      if (k->cur_open) branch(k, merge_l);
      if (s->u.ifs.else_s) {
        open_label(k, else_l);
        if (!emit_stmt(k, s->u.ifs.else_s)) return 0;
        if (k->cur_open) branch(k, merge_l);
      }
      open_label(k, merge_l);
      return 1;
    }
    case ST_WHILE: {
      uint32_t header = new_id(k), cond_l = new_id(k), body_l = new_id(k), cont_l = new_id(k), merge_l = new_id(k);
      branch(k, header);
      open_label(k, header);
      eop(k, OpLoopMerge, 3, merge_l, cont_l, 0);
      eop(k, OpBranch, 1, cond_l);
      open_label(k, cond_l);
      Val cond = bool_to_cond(k, emit_expr(k, s->u.loop.cond));
      if (!val_ok(k, cond)) return 0;
      eop(k, OpBranchConditional, 3, cond.id, body_l, merge_l);
      k->cur_open = 0;
      open_label(k, body_l);
      LoopCtx lc;
      lc.brk = merge_l;
      lc.cont = cont_l;
      lc.prev = k->loops;
      k->loops = &lc;
      if (!emit_stmt(k, s->u.loop.body)) { k->loops = lc.prev; return 0; }
      k->loops = lc.prev;
      if (k->cur_open) branch(k, cont_l);
      open_label(k, cont_l);
      eop(k, OpBranch, 1, header);
      open_label(k, merge_l);
      return 1;
    }
    case ST_DO: {
      uint32_t header = new_id(k), body_l = new_id(k), cont_l = new_id(k), merge_l = new_id(k);
      branch(k, header);
      open_label(k, header);
      eop(k, OpLoopMerge, 3, merge_l, cont_l, 0);
      eop(k, OpBranch, 1, body_l);
      open_label(k, body_l);
      LoopCtx lc;
      lc.brk = merge_l;
      lc.cont = cont_l;
      lc.prev = k->loops;
      k->loops = &lc;
      if (!emit_stmt(k, s->u.loop.body)) { k->loops = lc.prev; return 0; }
      k->loops = lc.prev;
      if (k->cur_open) branch(k, cont_l);
      open_label(k, cont_l);
      Val cond = bool_to_cond(k, emit_expr(k, s->u.loop.cond));
      if (!val_ok(k, cond)) return 0;
      eop(k, OpBranchConditional, 3, cond.id, header, merge_l);
      k->cur_open = 0;
      open_label(k, merge_l);
      return 1;
    }
    case ST_FOR: {
      scope_push(k);
      if (s->u.fors.init_stmt && !emit_stmt(k, s->u.fors.init_stmt)) { scope_pop(k); return 0; }
      uint32_t header = new_id(k), cond_l = new_id(k), body_l = new_id(k), cont_l = new_id(k), merge_l = new_id(k);
      branch(k, header);
      open_label(k, header);
      eop(k, OpLoopMerge, 3, merge_l, cont_l, 0);
      eop(k, OpBranch, 1, cond_l);
      open_label(k, cond_l);
      Val cond;
      if (s->u.fors.cond) {
        cond = bool_to_cond(k, emit_expr(k, s->u.fors.cond));
        if (!val_ok(k, cond)) { scope_pop(k); return 0; }
        eop(k, OpBranchConditional, 3, cond.id, body_l, merge_l);
      } else {
        eop(k, OpBranch, 1, body_l);
      }
      k->cur_open = 0;
      open_label(k, body_l);
      LoopCtx lc;
      lc.brk = merge_l;
      lc.cont = cont_l;
      lc.prev = k->loops;
      k->loops = &lc;
      if (!emit_stmt(k, s->u.fors.body)) { k->loops = lc.prev; scope_pop(k); return 0; }
      k->loops = lc.prev;
      if (k->cur_open) branch(k, cont_l);
      open_label(k, cont_l);
      if (s->u.fors.step) {
        (void)emit_expr(k, s->u.fors.step);
        if (k->failed) { scope_pop(k); return 0; }
      }
      eop(k, OpBranch, 1, header);
      open_label(k, merge_l);
      scope_pop(k);
      return 1;
    }
    case ST_BREAK:
      if (!k->loops) { eerr(k, "break outside a loop"); return 0; }
      branch(k, k->loops->brk);
      return 1;
    case ST_CONTINUE:
      if (!k->loops) { eerr(k, "continue outside a loop"); return 0; }
      branch(k, k->loops->cont);
      return 1;
    case ST_RETURN:
      return emit_return(k, s);
    default:
      eerr(k, "unsupported statement");
      return 0;
  }
}

/* ---- module construction ------------------------------------------------------------------------------------------------- */
static void deco1(KE *k, uint32_t id, uint32_t d) { dop(k, &k->deco, OpDecorate, 2, id, d); }
static void deco2(KE *k, uint32_t id, uint32_t d, uint32_t v) { dop(k, &k->deco, OpDecorate, 3, id, d, v); }
static void mdeco3(KE *k, uint32_t id, uint32_t member, uint32_t d, uint32_t v) { dop(k, &k->deco, OpMemberDecorate, 4, id, member, d, v); }

static uint32_t make_input_var(KE *k, uint32_t ptr_type, uint32_t builtin) {
  uint32_t id = new_id(k);
  dop(k, &k->globals, OpVariable, 3, ptr_type, id, SCInput);
  deco2(k, id, DecoBuiltIn, builtin);
  if (k->ninterface < 32) k->interface_ids[k->ninterface++] = id;
  return id;
}

static void set_meta_str(KE *k, char *dst, size_t cap, const char *src) {
  (void)k;
  if (!src) { dst[0] = 0; return; }
  size_t i = 0;
  while (src[i] && i + 1 < cap) { dst[i] = src[i]; ++i; }
  dst[i] = 0;
}
static int is_unsigned_base(int base) { return base == B_UCHAR || base == B_USHORT || base == B_UINT; }

static int emit_kernel(KE *k, Function *fn) {
  /* set up module state */
  k->fn = fn;
  k->next_id = 1;
  k->entry_id = new_id(k);
  k->id_ext = new_id(k);
  t_void(k);
  t_int(k);
  t_float(k);
  t_bool(k);
  set_meta_str(k, k->meta.name, sizeof k->meta.name, fn->name);
  k->meta.local_hint[0] = fn->local_hint[0];
  k->meta.local_hint[1] = fn->local_hint[1];
  k->meta.local_hint[2] = fn->local_hint[2];
  if (!fn->ret || fn->ret->kind != TK_BASE || fn->ret->base != B_VOID) {
    eerr(k, "a __kernel function must return void");
    return 0;
  }
  if (fn->param_count > CLC_MAX_ARGS) { eerr(k, "too many kernel arguments"); return 0; }
  k->meta.num_args = (uint32_t)fn->param_count;
  uint32_t push_words = 0;
  int bindings = 0, rw = 0, ro = 0;
  for (int i = 0; i < fn->param_count; ++i) {
    Param *pm = &fn->params[i];
    ClcArg *a = &k->meta.args[i];
    for (size_t z = 0; z < sizeof *a; ++z) ((unsigned char *)a)[z] = 0;
    set_meta_str(k, a->name, sizeof a->name, pm->name);
    Type *pt = pm->type;
    if (!pt) { eerr(k, "kernel parameter without a type"); return 0; }
    if (pt->kind == TK_PTR) {
      int sp = pt->space;
      if (sp != SP_LOCAL && sp != SP_CONST && sp != SP_GLOBAL) sp = SP_GLOBAL;
      int is_const = pt->is_const || (pt->elem && pt->elem->is_const);
      a->size = 4;
      if (pt->elem && pt->elem->kind == TK_BASE) {
        a->base = (uint8_t)pt->elem->base;
        a->vec = (uint8_t)(pt->elem->vec < 1 ? 1 : pt->elem->vec);
        a->is_unsigned = (uint8_t)is_unsigned_base(pt->elem->base);
      } else {
        a->base = CLC_BASE_UINT;
        a->vec = 1;
      }
      if (sp == SP_LOCAL) {
        a->kind = CLC_ARG_LOCAL;
        a->push_offset = (uint16_t)(push_words * 4);
        push_words += 1;
      } else {
        if (bindings >= MAX_BUFS) { eerr(k, "too many buffer arguments (Vulkan compute supports 8 storage buffers)"); return 0; }
        a->kind = is_const ? CLC_ARG_CONST : CLC_ARG_GLOBAL;
        a->is_const = (uint8_t)(is_const ? 1 : 0);
        a->binding = (uint8_t)bindings;
        bindings++;
        if (is_const) { if (++ro > 4) { eerr(k, "too many read-only buffer arguments (Vulkan compute backend supports 4)"); return 0; } }
        else { if (++rw > 4) { eerr(k, "too many read-write buffer arguments (Vulkan compute backend supports 4)"); return 0; } }
      }
    } else if (pt->kind == TK_IMAGE) {
      if (bindings >= MAX_BUFS) { eerr(k, "too many buffer/image arguments (Vulkan compute supports 8 storage buffers)"); return 0; }
      a->kind = CLC_ARG_IMAGE;
      a->base = CLC_BASE_UINT;
      a->vec = 1;
      a->image_dim = (uint8_t)pt->image_dim;
      a->image_array = (uint8_t)(pt->image_array ? 1 : 0);
      a->binding = (uint8_t)bindings;
      bindings++;
      if (++rw > 4) { eerr(k, "too many read-write buffer/image arguments (Vulkan compute backend supports 4)"); return 0; }
      a->push_offset = (uint16_t)(push_words * 4);
      push_words += 6;
    } else if (pt->kind == TK_SAMPLER) {
      a->kind = CLC_ARG_SAMPLER;
      a->base = CLC_BASE_UINT;
      a->vec = 1;
      a->size = 4;
      a->push_offset = (uint16_t)(push_words * 4);
      push_words += 1;
    } else if (pt->kind == TK_BASE) {
      EType et;
      if (!base_etype(k, pt, &et)) return 0;
      uint32_t sz = clc_type_size(pt);
      if (sz > 0xffff) { eerr(k, "kernel argument too large"); return 0; }
      a->kind = CLC_ARG_SCALAR;
      a->base = (uint8_t)pt->base;
      a->vec = (uint8_t)et.ncomp;
      a->is_unsigned = (uint8_t)(et.is_unsigned ? 1 : 0);
      a->size = (uint16_t)(pt->base == B_BOOL ? 4 : sz);
      a->push_offset = (uint16_t)(push_words * 4);
      int nw = et.ncomp == 1 ? 1 : (et.ncomp == 3 ? 4 : et.ncomp);
      push_words += (uint32_t)nw;
    } else {
      eerr(k, "unsupported kernel argument type");
      return 0;
    }
  }
  k->meta.system_offset = push_words * 4;
  k->push_nwords = push_words + (uint32_t)CLC_SYS_WORDS;
  /* Push constants travel as whole 16-byte blocks (Vulkan's push constant range and the OS Vulkan driver's command stream): the tail of the block is zero. */
  k->meta.push_bytes = (k->push_nwords * 4 + 15u) & ~15u;
  /* push constant block */
  k->id_push_struct = new_id(k);
  {
    uint32_t s = (uint32_t)k->decls.len;
    bpush(k, &k->decls, 0);
    bpush(k, &k->decls, k->id_push_struct);
    for (uint32_t i = 0; i < k->push_nwords; ++i) bpush(k, &k->decls, t_int(k));
    k->decls.data[s] = (((uint32_t)(k->decls.len - s)) << 16) | OpTypeStruct;
  }
  deco1(k, k->id_push_struct, DecoBlock);
  for (uint32_t i = 0; i < k->push_nwords; ++i) mdeco3(k, k->id_push_struct, i, DecoOffset, i * 4);
  k->id_push_ptr = t_pointer(k, SCPushConstant, k->id_push_struct);
  k->push_var = new_id(k);
  dop(k, &k->globals, OpVariable, 3, k->id_push_ptr, k->push_var, SCPushConstant);
  /* storage buffer block type */
  k->id_array_rt = new_id(k);
  dop(k, &k->decls, OpTypeRuntimeArray, 2, k->id_array_rt, t_int(k));
  deco2(k, k->id_array_rt, DecoArrayStride, 4);
  k->id_buf_struct = new_id(k);
  dop(k, &k->decls, OpTypeStruct, 2, k->id_buf_struct, k->id_array_rt);
  deco1(k, k->id_buf_struct, DecoBlock);
  mdeco3(k, k->id_buf_struct, 0, DecoOffset, 0);
  k->id_buf_ptr = t_pointer(k, SCStorageBuffer, k->id_buf_struct);
  for (int i = 0; i < fn->param_count; ++i) {
    Param *pm = &fn->params[i];
    ClcArg *a = &k->meta.args[i];
    if (!pm->type || (pm->type->kind != TK_PTR && pm->type->kind != TK_IMAGE) || a->kind == CLC_ARG_LOCAL) continue;
    int b = a->binding;
    if (k->buf_vars[b]) continue;
    uint32_t v = new_id(k);
    dop(k, &k->globals, OpVariable, 3, k->id_buf_ptr, v, SCStorageBuffer);
    deco2(k, v, DecoDescriptorSet, 0);
    deco2(k, v, DecoBinding, (uint32_t)b);
    if (a->kind == CLC_ARG_CONST) deco1(k, v, DecoNonWritable);
    k->buf_vars[b] = v;
    k->buf_readonly[b] = a->kind == CLC_ARG_CONST;
  }
  /* Workgroup pool: [2][4096] i32 (32 KiB); each array is at most 4096 elements for the Vulkan driver's translator. */
  uint32_t half_id = const_i(k, 4096);
  k->id_pool_inner = new_id(k);
  dop(k, &k->decls, OpTypeArray, 3, k->id_pool_inner, t_int(k), half_id);
  deco2(k, k->id_pool_inner, DecoArrayStride, 4);
  k->id_pool_array = new_id(k);
  dop(k, &k->decls, OpTypeArray, 3, k->id_pool_array, k->id_pool_inner, const_i(k, 2));
  deco2(k, k->id_pool_array, DecoArrayStride, 16384);
  k->id_pool_ptr = t_pointer(k, SCWorkgroup, k->id_pool_array);
  k->pool_var = new_id(k);
  dop(k, &k->globals, OpVariable, 3, k->id_pool_ptr, k->pool_var, SCWorkgroup);
  /* built-in inputs */
  uint32_t vec3u = t_vector(k, K_I, 3);
  k->id_input_vec3_ptr = t_pointer(k, SCInput, vec3u);
  k->id_input_i32_ptr = t_pointer(k, SCInput, t_int(k));
  k->builtin_global = make_input_var(k, k->id_input_vec3_ptr, BuiltInGlobalInvocationId);
  k->builtin_local = make_input_var(k, k->id_input_vec3_ptr, BuiltInLocalInvocationId);
  k->builtin_group = make_input_var(k, k->id_input_vec3_ptr, BuiltInWorkgroupId);
  k->builtin_lin = make_input_var(k, k->id_input_i32_ptr, BuiltInLocalInvocationIndex);
  /* function type */
  k->entry_functype = new_id(k);
  dop(k, &k->decls, OpTypeFunction, 2, k->entry_functype, t_void(k));
  /* the function body */
  dop(k, &k->code, OpFunction, 4, t_void(k), k->entry_id, 0, k->entry_functype);
  uint32_t entry_l = new_id(k);
  open_label(k, entry_l);
  /* private base address for this invocation */
  {
    uint32_t sysbase = k->meta.system_offset / 4;
    uint32_t lin = new_id(k);
    eop(k, OpLoad, 3, t_int(k), lin, k->builtin_lin);
    uint32_t pbase = push_word(k, sysbase + CLC_SYS_PRIV_BASE);
    uint32_t pstride = push_word(k, sysbase + CLC_SYS_PRIV_STRIDE);
    uint32_t prod = new_id(k);
    eop(k, OpIMul, 4, t_int(k), prod, lin, pstride);
    uint32_t base = new_id(k);
    eop(k, OpIAdd, 4, t_int(k), base, pbase, prod);
    k->priv_base_addr = base;
  }
  uint32_t flag_off = alloc_private(k, 4, 4);
  store_word_at(k, mkptr(SPACE_POOL, 0, priv_addr(k, flag_off), k->ast->int_t), const_i(k, 0));
  uint32_t header = new_id(k), test = new_id(k), body_l = new_id(k), cont_l = new_id(k), merge_l = new_id(k);
  branch(k, header);
  open_label(k, header);
  eop(k, OpLoopMerge, 3, merge_l, cont_l, 0);
  eop(k, OpBranch, 1, test);
  open_label(k, test);
  {
    uint32_t flag = load_word_at(k, mkptr(SPACE_POOL, 0, priv_addr(k, flag_off), k->ast->int_t));
    uint32_t nz = new_id(k);
    eop(k, OpINotEqual, 4, t_bool(k), nz, flag, const_i(k, 0));
    eop(k, OpBranchConditional, 3, nz, merge_l, body_l);
  }
  open_label(k, body_l);
  RetCtx rc;
  rc.cont = cont_l;
  rc.flag_off = flag_off;
  rc.result_off = 0;
  rc.ret_type = fn->ret;
  rc.has_result = 0;
  rc.prev = 0;
  k->ret = &rc;
  /* guard: global work groups that reach past global_size did not run (non-uniform work groups) */
  {
    Val gid = builtin_load_vec3(k, k->builtin_global);
    uint32_t sysbase = k->meta.system_offset / 4;
    uint32_t cond = const_bool(k, 1);
    for (int d = 0; d < 3; ++d) {
      Val c = extract_comp(k, gid, d);
      uint32_t gs = push_word(k, sysbase + CLC_SYS_GLOBAL_SIZE + (uint32_t)d);
      uint32_t lt = new_id(k);
      eop(k, OpULessThan, 4, t_bool(k), lt, c.id, gs);
      if (d == 0) cond = lt;
      else {
        uint32_t both = new_id(k);
        eop(k, OpLogicalAnd, 4, t_bool(k), both, cond, lt);
        cond = both;
      }
    }
    uint32_t keep_l = new_id(k);
    eop(k, OpBranchConditional, 3, cond, keep_l, merge_l);
    k->cur_open = 0;
    open_label(k, keep_l);
  }
  scope_push(k);
  /* parameter variables */
  for (int i = 0; i < fn->param_count; ++i) {
    Param *pm = &fn->params[i];
    ClcArg *a = &k->meta.args[i];
    Type *pt = pm->type;
    if (!pt) continue;
    if (pt->kind == TK_PTR) {
      uint32_t off = alloc_private(k, 4, 4);
      VarInfo *vi = add_var(k, pm->name, pt);
      if (!vi) break;
      vi->space = SP_PRIVATE;
      vi->offset = off;
      vi->is_ptr = 1;
      vi->ptr_space = a->kind == CLC_ARG_LOCAL ? SPACE_POOL : SPACE_BUF;
      vi->ptr_binding = a->kind == CLC_ARG_LOCAL ? 0 : (int)a->binding;
      vi->binding_known = 1;
      uint32_t addr = a->kind == CLC_ARG_LOCAL ? push_word(k, a->push_offset / 4) : const_i(k, 0);
      Ptr slot = mkptr(SPACE_POOL, 0, priv_addr(k, off), k->ast->int_t);
      store_word_at(k, slot, addr);
    } else if (pt->kind == TK_IMAGE) {
      VarInfo *vi = add_var(k, pm->name, pt);
      if (!vi) break;
      vi->is_image = 1;
      vi->image_binding = a->binding;
      vi->image_dim = pt->image_dim;
      vi->image_array = pt->image_array;
      vi->image_meta = a->push_offset / 4;
    } else if (pt->kind == TK_SAMPLER) {
      VarInfo *vi = add_var(k, pm->name, pt);
      if (!vi) break;
      vi->is_sampler = 1;
      vi->sampler_meta = a->push_offset / 4;
    } else if (pt->kind == TK_BASE) {
      EType et;
      if (!base_etype(k, pt, &et)) break;
      uint32_t size = clc_type_size(pt);
      uint32_t align = clc_type_align(pt);
      uint32_t off = alloc_private(k, size, align);
      VarInfo *vi = add_var(k, pm->name, pt);
      if (!vi) break;
      vi->space = SP_PRIVATE;
      vi->offset = off;
      uint32_t word0 = a->push_offset / 4;
      Val v;
      if (et.ncomp == 1) {
        uint32_t w = push_word(k, word0);
        if (et.kind == K_F) {
          uint32_t id = new_id(k);
          eop(k, OpBitcast, 3, t_float(k), id, w);
          v = mkval(et_scalar(K_F, 0), id);
        } else if (et.kind == K_B) {
          uint32_t id = new_id(k);
          eop(k, OpINotEqual, 4, t_bool(k), id, w, const_i(k, 0));
          v = mkval(et_scalar(K_B, 0), id);
        } else {
          v = convert_val(k, mkval(et_scalar(K_I, 1), w), et);
        }
      } else {
        Val parts[4];
        EType st = et;
        st.ncomp = 1;
        for (int c = 0; c < et.ncomp; ++c) {
          uint32_t w = push_word(k, word0 + (uint32_t)c);
          if (st.kind == K_F) {
            uint32_t id = new_id(k);
            eop(k, OpBitcast, 3, t_float(k), id, w);
            parts[c] = mkval(st, id);
          } else if (st.kind == K_B) {
            uint32_t id = new_id(k);
            eop(k, OpINotEqual, 4, t_bool(k), id, w, const_i(k, 0));
            parts[c] = mkval(st, id);
          } else {
            parts[c] = mkval(st, w);
          }
        }
        v = construct_vec(k, et, parts, et.ncomp);
      }
      Ptr slot = mkptr(SPACE_POOL, 0, priv_addr(k, off), pt);
      store_typed_ptr(k, slot, v);
    }
    if (k->failed) break;
  }
  if (!k->failed && fn->body) emit_stmt(k, fn->body);
  scope_pop(k);
  k->ret = 0;
  if (k->failed) return 0;
  if (k->cur_open) {
    store_word_at(k, mkptr(SPACE_POOL, 0, priv_addr(k, flag_off), k->ast->int_t), const_i(k, 1));
    branch(k, cont_l);
  }
  open_label(k, cont_l);
  eop(k, OpBranch, 1, header);
  open_label(k, merge_l);
  eop(k, OpReturn, 0);
  dop(k, &k->code, OpFunctionEnd, 0);
  k->meta.private_bytes = align_up(k->private_bytes, 16);
  k->meta.static_local_bytes = align_up(k->static_local_bytes, 16);
  return 1;
}

static void append_string_words(KE *k, Buf *b, const char *s) {
  size_t n = strlen_e(s);
  size_t words = (n + 1 + 3) / 4;
  for (size_t w = 0; w < words; ++w) {
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) {
      size_t idx = w * 4 + (size_t)i;
      uint32_t ch = idx < n ? (unsigned char)s[idx] : 0;
      v |= ch << (8 * i);
    }
    bpush(k, b, v);
  }
}

static int assemble_module(KE *k, Buf *mod) {
  /* header */
  bpush(k, mod, 0x07230203u);
  bpush(k, mod, 0x00010300u); /* SPIR-V 1.3 */
  bpush(k, mod, 0);
  bpush(k, mod, k->next_id);
  bpush(k, mod, 0);
  /* capabilities */
  dop(k, mod, OpCapability, 1, 1 /* Shader */);
  /* ext inst import */
  {
    size_t start = mod->len;
    bpush(k, mod, 0);
    bpush(k, mod, k->id_ext);
    append_string_words(k, mod, "GLSL.std.450");
    mod->data[start] = (((uint32_t)(mod->len - start)) << 16) | OpExtInstImport;
  }
  dop(k, mod, OpMemoryModel, 2, 0 /* Logical */, 1 /* GLSL450 */);
  /* entry point */
  {
    size_t start = mod->len;
    bpush(k, mod, 0);
    bpush(k, mod, 5 /* GLCompute */);
    bpush(k, mod, k->entry_id);
    append_string_words(k, mod, k->meta.name);
    for (int i = 0; i < k->ninterface; ++i) bpush(k, mod, k->interface_ids[i]);
    mod->data[start] = (((uint32_t)(mod->len - start)) << 16) | OpEntryPoint;
  }
  /* execution mode LocalSize; remember where the x literal is for patching */
  {
    size_t start = mod->len;
    bpush(k, mod, 0);
    bpush(k, mod, k->entry_id);
    bpush(k, mod, 17 /* LocalSize */);
    k->local_size_word_off = (uint32_t)mod->len;
    bpush(k, mod, 1);
    bpush(k, mod, 1);
    bpush(k, mod, 1);
    mod->data[start] = (((uint32_t)(mod->len - start)) << 16) | OpExecutionMode;
  }
  /* decorations, declarations, globals, function */
  for (size_t i = 0; i < k->deco.len; ++i) bpush(k, mod, k->deco.data[i]);
  for (size_t i = 0; i < k->decls.len; ++i) bpush(k, mod, k->decls.data[i]);
  for (size_t i = 0; i < k->globals.len; ++i) bpush(k, mod, k->globals.data[i]);
  for (size_t i = 0; i < k->code.len; ++i) bpush(k, mod, k->code.data[i]);
  return 1;
}

int clc_emit_all(Arena *ast_arena, ClcProgram *prog, ProgramAst *ast) {
  int any = 0;
  for (Function *fn = ast->functions; fn; fn = fn->next) {
    if (!fn->is_kernel || !fn->body) continue;
    any = 1;
    KE *k = (KE *)prog->alloc.alloc(prog->alloc.user, sizeof(KE));
    if (!k) { clc_logf(prog, "error: out of memory\n"); prog->failed = 1; return 0; }
    for (size_t i = 0; i < sizeof *k; ++i) ((unsigned char *)k)[i] = 0;
    k->prog = prog;
    k->ast = ast;
    k->ast_arena = ast_arena;
    int ok = emit_kernel(k, fn);
    Buf mod;
    mod.data = 0;
    mod.len = mod.cap = 0;
    if (ok) ok = assemble_module(k, &mod);
    if (ok) {
      /* copy the kernel metadata */
      uint32_t nk = prog->kernel_count + 1;
      ClcKernel *nkernels = (ClcKernel *)prog->alloc.alloc(prog->alloc.user, sizeof(ClcKernel) * nk);
      if (!nkernels) { ok = 0; }
      else {
        for (uint32_t i = 0; i < prog->kernel_count; ++i) nkernels[i] = prog->kernels[i];
        nkernels[prog->kernel_count] = k->meta;
        nkernels[prog->kernel_count].spirv_offset = prog->word_count;
        nkernels[prog->kernel_count].spirv_words = (uint32_t)mod.len;
        nkernels[prog->kernel_count].local_size_word_offset = k->local_size_word_off;
        if (prog->kernels) prog->alloc.free(prog->alloc.user, prog->kernels);
        prog->kernels = nkernels;
        uint32_t nw = prog->word_count + (uint32_t)mod.len;
        uint32_t *nwords = (uint32_t *)prog->alloc.alloc(prog->alloc.user, sizeof(uint32_t) * (nw ? nw : 1));
        if (!nwords) ok = 0;
        else {
          for (uint32_t i = 0; i < prog->word_count; ++i) nwords[i] = prog->words[i];
          for (size_t i = 0; i < mod.len; ++i) nwords[prog->word_count + i] = mod.data[i];
          if (prog->words) prog->alloc.free(prog->alloc.user, prog->words);
          prog->words = nwords;
          prog->word_count = nw;
          prog->kernel_count = nk;
        }
      }
    }
    bfree(k, &mod);
    bfree(k, &k->decls);
    bfree(k, &k->globals);
    bfree(k, &k->deco);
    bfree(k, &k->code);
    prog->alloc.free(prog->alloc.user, k);
    if (!ok) {
      prog->failed = 1;
      if (!prog->log) clc_logf(prog, "error: failed to compile kernel %s\n", fn->name);
      return 0;
    }
  }
  if (!any) {
    clc_logf(prog, "error: the program has no __kernel function\n");
    prog->failed = 1;
    return 0;
  }
  return 1;
}
