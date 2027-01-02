/*
 * TheoryCraftOS - OpenCL C to SPIR-V compiler (src/OpenCL/clc.h).
 *
 * A program is compiled into one Vulkan compute SPIR-V module per __kernel function.
 * The module uses the ABI of the runtime (src/OpenCL/opencl_core.c):
 *   set 0, binding n: one storage buffer per __global/__constant pointer argument and
 *                     per image argument, a block { int data[]; } in byte-accessed
 *                     i32 words (NonWritable for __constant / const pointers)
 *   push constants:   the scalar, __local, sampler and image arguments and the system
 *                     words, as u32 (ClcArg::push_offset is the byte offset of each)
 *                     An image argument has six words: width, height, depth,
 *                     format class flags with the array size in bits 8..31,
 *                     channel order in bits 0..15 with num_mip_levels in bits 16..31,
 *                     channel data type; the image data buffer starts with a 64-byte
 *                     header holding one absolute byte offset per mip level (16 u32
 *                     entries), followed by the mip texel blocks; texels are kept as
 *                     four 32-bit RGBA words (16 bytes) by the runtime.
 *                     A sampler argument has one word: addressing mode (bits 0-2),
 *                     normalized coordinates (bit 3), linear filter (bit 4).
 *   Workgroup:        one 32 KiB pool (when the kernel uses private or __local memory)
 * Every kernel takes its work-group size from the LocalSize literal at
 * ClcKernel::local_size_word_offset, which the runtime patches per launch.
 *
 * Argument layout: scalar arguments are converted to 32-bit device values by the
 * runtime (char/short sign- or zero-extended), pointers are bindings, __local pointer
 * arguments hold the byte offset into the Workgroup pool (the runtime fills it).
 */
#ifndef TCOS_CLC_H
#define TCOS_CLC_H
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CLC_MAX_ARGS 32
#define CLC_SHARED_BYTES 32768

enum { CLC_ARG_SCALAR = 0, CLC_ARG_GLOBAL = 1, CLC_ARG_CONST = 2, CLC_ARG_LOCAL = 3, CLC_ARG_IMAGE = 4, CLC_ARG_SAMPLER = 5 };

enum {
  CLC_BASE_VOID = 0,
  CLC_BASE_BOOL,
  CLC_BASE_CHAR,
  CLC_BASE_UCHAR,
  CLC_BASE_SHORT,
  CLC_BASE_USHORT,
  CLC_BASE_INT,
  CLC_BASE_UINT,
  CLC_BASE_LONG,
  CLC_BASE_ULONG,
  CLC_BASE_FLOAT,
  CLC_BASE_DOUBLE,
  CLC_BASE_HALF
};

typedef struct ClcArg {
  uint8_t kind;        /* CLC_ARG_* */
  uint8_t base;        /* CLC_BASE_* of a scalar (or the pointee of a pointer) */
  uint8_t vec;         /* 1 for a scalar, 2, 3, 4 for a vector */
  uint8_t binding;     /* storage buffer binding of a pointer argument */
  uint16_t size;       /* size in bytes of a scalar argument as the API passes it */
  uint16_t push_offset;/* byte offset of the push constant words of this argument */
  uint8_t is_const;    /* pointer to const: read-only binding */
  uint8_t is_unsigned; /* integer scalar is unsigned (base has it too) */
  uint8_t image_dim;   /* image arguments: 1, 2 or 3 */
  uint8_t image_array; /* image arguments: 1 for image arrays */
  char name[32];
} ClcArg;

typedef struct ClcKernel {
  char name[64];
  uint32_t num_args;
  ClcArg args[CLC_MAX_ARGS];
  uint32_t push_bytes;          /* multiple of 16 (push constants are sent as 16-byte blocks) */
  uint32_t system_offset;       /* byte offset of the 16 system u32 words */
  uint32_t local_size_word_offset; /* word index (in the module) of LocalSize x */
  uint32_t private_bytes;       /* private memory one work item may use */
  uint32_t static_local_bytes;  /* __local variables declared in the kernel */
  uint32_t local_hint[3];       /* reqd_work_group_size, 0 when none */
  uint32_t spirv_offset;        /* first word in ClcProgram::words */
  uint32_t spirv_words;         /* module word count */
} ClcKernel;

/* The system words at ClcKernel::system_offset, u32 each, in this order. */
enum {
  CLC_SYS_GLOBAL_OFFSET = 0,   /* 3 (x, y, z) */
  CLC_SYS_GLOBAL_SIZE = 3,     /* 3 */
  CLC_SYS_LOCAL_SIZE = 6,      /* 3 */
  CLC_SYS_NUM_GROUPS = 9,      /* 3 */
  CLC_SYS_WORK_DIM = 12,
  CLC_SYS_PRIV_BASE = 13,
  CLC_SYS_PRIV_STRIDE = 14,
  CLC_SYS_RESERVED = 15,
  CLC_SYS_WORDS = 16
};

typedef struct ClcAllocator {
  void *(*alloc)(void *user, size_t bytes);
  void (*free)(void *user, void *memory);
  void *user;
} ClcAllocator;

typedef struct ClcProgram {
  ClcAllocator alloc;
  void *blocks;             /* arena blocks owned by the program */
  ClcKernel *kernels;
  uint32_t kernel_count;
  uint32_t *words;          /* all SPIR-V modules */
  uint32_t word_count;
  char *log;                /* build log (errors), NUL terminated */
  uint32_t log_len;
  int failed;
} ClcProgram;

/* Compiles OpenCL C source into kernels and SPIR-V. Returns 0 on success; on failure
 * *out still holds the program with the diagnostic in its log. `options`: the
 * -D/-cl-std build options of clBuildProgram (other options are ignored). */
int clc_compile(const ClcAllocator *alloc, const char *source, size_t length, const char *options, ClcProgram **out);
void clc_free(ClcProgram *program);

#ifdef __cplusplus
}
#endif
#endif
