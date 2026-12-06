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
/* The extended processor state in a CONTEXT (CONTEXT_EX, XSTATE) and the functions that lay it out and copy it, for the x64 and the i386 CONTEXT alike (either ntdll handles
 * both layouts, as Windows' does): RtlGetEnabledExtendedFeatures, RtlGetExtendedContextLength(2), RtlInitializeExtendedContext(2), RtlLocateLegacyContext,
 * RtlLocateExtendedFeature(2), RtlGet/SetExtendedFeaturesMask, RtlCopyExtendedContext and RtlCopyContext.
 *
 * A CONTEXT with CONTEXT_XSTATE is followed by a CONTEXT_EX: three chunks (All, Legacy, XState), each an offset from the CONTEXT_EX and a length. The XState chunk is an
 * XSAVE area without its legacy part: the 64-byte header (Mask = XSTATE_BV, CompactionMask = XCOMP_BV) and then the components AVX, AVX-512 and so on, 64-byte aligned.
 * Where the processor has XSAVEC (KUSER_SHARED_DATA.XState.CompactionEnabled) the components are packed (bit 63 of CompactionMask set, its other bits the components
 * present); otherwise each is at its fixed offset in the standard layout. The kernel describes the layout in KUSER_SHARED_DATA.XState (src/Process/WindowsStartup.cpp). */

typedef struct { ULONG Offset, Size; } TCOS_XSTATE_FEATURE;
typedef struct {
  ULONG64 EnabledFeatures, EnabledVolatileFeatures;
  ULONG Size, ControlFlags;      /* ControlFlags: 1 OptimizedSave (XSAVEOPT), 2 CompactionEnabled (XSAVEC) */
  TCOS_XSTATE_FEATURE Features[64];
  ULONG64 EnabledSupervisorFeatures, AlignedFeatures;
  ULONG AllFeatureSize, AllFeatures[64];
  ULONG64 EnabledUserVisibleSupervisorFeatures, ExtendedFeatureDisableFeatures;
  ULONG AllNonLargeFeatureSize, Spare;
} TCOS_XSTATE_CONFIGURATION;
_Static_assert(sizeof(TCOS_XSTATE_CONFIGURATION) == 0x348, "XSTATE_CONFIGURATION");
typedef struct { LONG Offset; ULONG Length; } TCOS_CONTEXT_CHUNK;
typedef struct { TCOS_CONTEXT_CHUNK All, Legacy, XState; } TCOS_CONTEXT_EX;      /* (x64 and the current i386 one pad it to 0x20) */
typedef struct { ULONG64 Mask, CompactionMask, Reserved[6]; } TCOS_XSTATE_HEADER;

#define XSTATE_LEGACY_BYTES_ 512u                  /* the FXSAVE part of an XSAVE area, which a CONTEXT holds itself */
#define XSTATE_HEADER_BYTES_ 64u
#define XSTATE_COMPACTED_ (1ull << 63)
#define XSTATE_LEGACY_MASK_ 3ull                   /* x87 and SSE */
#define CONTEXT_XSTATE_BIT_ 0x40u
#define CONTEXT_EXTENDED_BIT_ 0x20u
static const TCOS_XSTATE_CONFIGURATION *xstate_configuration(void) { return (const TCOS_XSTATE_CONFIGURATION *)(ULONG_PTR)0x7FFE03D8; }      /* KUSER_SHARED_DATA.XState */
static BOOL xstate_compaction(void) { return (xstate_configuration()->ControlFlags & 2) != 0; }

EXPORT ULONG64 NTAPI RtlGetEnabledExtendedFeatures(ULONG64 feature_mask) { return xstate_configuration()->EnabledFeatures & feature_mask; }

/* What each CONTEXT layout looks like: the flags it accepts, its size (and that of its legacy part: an i386 CONTEXT without CONTEXT_EXTENDED_REGISTERS ends before
 * ExtendedRegisters), the CONTEXT_EX after it, the alignment the length allows for and the one the buffer gets, where ContextFlags is, and the parts each flag copies. */
struct context_copy_range { ULONG start, flag; };
static const struct context_copy_range g_copy_ranges_amd64[] = {
    {0x38, 0x1}, {0x3a, 0x4}, {0x42, 0x1}, {0x48, 0x10}, {0x78, 0x2}, {0x98, 0x1}, {0xa0, 0x2}, {0xf8, 0x1}, {0x100, 0x8}, {0x2a0, 0}, {0x4b0, 0x10}, {0x4d0, 0}};
static const struct context_copy_range g_copy_ranges_i386[] = {
    {0x4, 0x10}, {0x1c, 0x8}, {0x8c, 0x4}, {0x9c, 0x2}, {0xb4, 0x1}, {0xcc, 0x20}, {0x1ec, 0}, {0x2cc, 0}};
struct context_parameters {
  ULONG arch_flag, supported_flags, context_size, legacy_size, context_ex_size, alignment, true_alignment, flags_offset;
  const struct context_copy_range *copy_ranges;
};
static const struct context_parameters g_context_parameters[] = {
    {0x00100000, 0xf800005f, 0x4d0, 0x4d0, 0x20, 15, 15, 0x30, g_copy_ranges_amd64},      /* CONTEXT_AMD64 */
    {0x00010000, 0xf800007f, 0x2cc, 0xcc, 0x20, 3, 3, 0, g_copy_ranges_i386},             /* CONTEXT_i386 */
};
static const struct context_parameters *context_parameters(ULONG context_flags) {
  for (unsigned i = 0; i < sizeof(g_context_parameters) / sizeof(g_context_parameters[0]); ++i) {
    const struct context_parameters *p = &g_context_parameters[i];
    if (context_flags & p->arch_flag) return (context_flags & ~(p->supported_flags | p->arch_flag)) ? NULL : p;
  }
  return NULL;
}

/* Where component `feature` starts in an XSAVE area (counted from the start of the legacy part) whose header has `compaction_mask`: its fixed place in the standard
 * layout, or, compacted, after the components before it that the mask has (each 64-byte aligned where the processor wants it so). */
static ULONG xstate_feature_offset(const TCOS_XSTATE_CONFIGURATION *config, ULONG64 compaction_mask, ULONG feature) {
  if (!(compaction_mask & XSTATE_COMPACTED_)) return config->Features[feature].Offset;
  ULONG offset = XSTATE_LEGACY_BYTES_ + XSTATE_HEADER_BYTES_;
  for (ULONG i = 2; i < feature; ++i) {
    if (!(compaction_mask & (1ull << i))) continue;
    if (config->AlignedFeatures & (1ull << i)) offset = (offset + 63) & ~63u;
    offset += config->Features[i].Size;
  }
  if (config->AlignedFeatures & (1ull << feature)) offset = (offset + 63) & ~63u;
  return offset;
}
/* The bytes an XSTATE needs (header and components, without the legacy part) to hold the components of `mask`, laid out by `compaction_mask`. */
static ULONG xstate_size(const TCOS_XSTATE_CONFIGURATION *config, ULONG64 compaction_mask, ULONG64 mask) {
  mask &= ~XSTATE_LEGACY_MASK_ & ~XSTATE_COMPACTED_;
  if (!mask) return XSTATE_HEADER_BYTES_;
  const ULONG last = 63 - (ULONG)__builtin_clzll(mask);
  return xstate_feature_offset(config, compaction_mask, last) + config->Features[last].Size - XSTATE_LEGACY_BYTES_;
}
/* The header a new XSTATE of the components `compaction_mask` asks for gets (CompactionMask), and the size it takes. */
static ULONG64 xstate_layout_for(ULONG64 compaction_mask, ULONG *size) {
  const TCOS_XSTATE_CONFIGURATION *config = xstate_configuration();
  const ULONG64 wanted = compaction_mask & config->EnabledFeatures;
  if (xstate_compaction()) {
    *size = xstate_size(config, XSTATE_COMPACTED_ | wanted, wanted);
    return XSTATE_COMPACTED_ | wanted;
  }
  *size = xstate_size(config, 0, wanted);
  return 0;
}

EXPORT NTSTATUS NTAPI RtlGetExtendedContextLength2(ULONG context_flags, PULONG length, ULONG64 compaction_mask) {
  const struct context_parameters *p = context_parameters(context_flags);
  if (!p) return STATUS_INVALID_PARAMETER;
  if (!(context_flags & CONTEXT_XSTATE_BIT_)) {
    *length = p->context_size + p->context_ex_size + p->alignment;
    return STATUS_SUCCESS;
  }
  if (!RtlGetEnabledExtendedFeatures(~0ull)) return (NTSTATUS)0xC00000BB;      /* STATUS_NOT_SUPPORTED */
  ULONG size;
  xstate_layout_for(compaction_mask, &size);
  *length = p->context_size + p->context_ex_size + 63 + size;      /* (63: the XSTATE starts on 64 bytes) */
  return STATUS_SUCCESS;
}
EXPORT NTSTATUS NTAPI RtlGetExtendedContextLength(ULONG context_flags, PULONG length) { return RtlGetExtendedContextLength2(context_flags, length, ~0ull); }

EXPORT NTSTATUS NTAPI RtlInitializeExtendedContext2(PVOID context, ULONG context_flags, TCOS_CONTEXT_EX **context_ex, ULONG64 compaction_mask) {
  const struct context_parameters *p = context_parameters(context_flags);
  if (!p) return STATUS_INVALID_PARAMETER;
  if ((context_flags & CONTEXT_XSTATE_BIT_) && !RtlGetEnabledExtendedFeatures(~0ull)) return (NTSTATUS)0xC00000BB;      /* STATUS_NOT_SUPPORTED */
  BYTE *base = (BYTE *)(((ULONG_PTR)context + p->true_alignment) & ~(ULONG_PTR)p->true_alignment);
  *(ULONG *)(base + p->flags_offset) = context_flags;
  TCOS_CONTEXT_EX *ex = (TCOS_CONTEXT_EX *)(base + p->context_size);
  *context_ex = ex;
  ex->Legacy.Offset = ex->All.Offset = -(LONG)p->context_size;
  ex->Legacy.Length = (context_flags & CONTEXT_EXTENDED_BIT_) ? p->context_size : p->legacy_size;
  if (context_flags & CONTEXT_XSTATE_BIT_) {
    BYTE *xs = (BYTE *)(((ULONG_PTR)ex + p->context_ex_size + 63) & ~(ULONG_PTR)63);
    ULONG size;
    const ULONG64 layout = xstate_layout_for(compaction_mask, &size);
    ex->XState.Offset = (LONG)(xs - (BYTE *)ex);
    ex->XState.Length = size;
    memset(xs, 0, size);
    ((TCOS_XSTATE_HEADER *)xs)->CompactionMask = layout;
    ex->All.Length = p->context_size + (ULONG)ex->XState.Offset + size;
  } else {
    /* (what Windows leaves there without CONTEXT_XSTATE: an offset just past the CONTEXT_EX and nothing in it) */
    ex->XState.Offset = (LONG)p->context_ex_size + 1;
    ex->XState.Length = 0;
    ex->All.Length = p->context_size + p->context_ex_size;
  }
  return STATUS_SUCCESS;
}
EXPORT NTSTATUS NTAPI RtlInitializeExtendedContext(PVOID context, ULONG context_flags, TCOS_CONTEXT_EX **context_ex) {
  return RtlInitializeExtendedContext2(context, context_flags, context_ex, ~0ull);
}

EXPORT PVOID NTAPI RtlLocateLegacyContext(TCOS_CONTEXT_EX *context_ex, PULONG length) {
  if (length) *length = context_ex->Legacy.Length;
  return (BYTE *)context_ex + context_ex->Legacy.Offset;
}

/* The place of component `feature_id` (2 and up: the legacy ones are in the CONTEXT itself) in the XSTATE of `context_ex`, as `config` lays it out; *length gets its size.
 * NULL if the component is not enabled, not in this XSTATE's layout, or does not fit in it. */
EXPORT PVOID NTAPI RtlLocateExtendedFeature2(TCOS_CONTEXT_EX *context_ex, ULONG feature_id, const TCOS_XSTATE_CONFIGURATION *config, PULONG length) {
  if (!config || feature_id < 2 || feature_id >= 64 || !(config->EnabledFeatures & (1ull << feature_id))) return NULL;
  const ULONG size = config->Features[feature_id].Size;
  if (length) *length = size;
  if (context_ex->XState.Length < XSTATE_HEADER_BYTES_) return NULL;
  BYTE *xs = (BYTE *)context_ex + context_ex->XState.Offset;
  const ULONG64 compaction = ((TCOS_XSTATE_HEADER *)xs)->CompactionMask;
  if ((compaction & XSTATE_COMPACTED_) && !(compaction & (1ull << feature_id))) return NULL;
  const ULONG offset = xstate_feature_offset(config, compaction, feature_id) - XSTATE_LEGACY_BYTES_;
  if (offset > context_ex->XState.Length || size > context_ex->XState.Length - offset) return NULL;
  return xs + offset;
}
EXPORT PVOID NTAPI RtlLocateExtendedFeature(TCOS_CONTEXT_EX *context_ex, ULONG feature_id, PULONG length) {
  return RtlLocateExtendedFeature2(context_ex, feature_id, xstate_configuration(), length);
}

EXPORT ULONG64 NTAPI RtlGetExtendedFeaturesMask(TCOS_CONTEXT_EX *context_ex) {
  const TCOS_XSTATE_HEADER *xs = (const TCOS_XSTATE_HEADER *)((BYTE *)context_ex + context_ex->XState.Offset);
  return xs->Mask & ~XSTATE_LEGACY_MASK_;
}
EXPORT void NTAPI RtlSetExtendedFeaturesMask(TCOS_CONTEXT_EX *context_ex, ULONG64 feature_mask) {
  TCOS_XSTATE_HEADER *xs = (TCOS_XSTATE_HEADER *)((BYTE *)context_ex + context_ex->XState.Offset);
  xs->Mask = RtlGetEnabledExtendedFeatures(feature_mask) & ~XSTATE_LEGACY_MASK_;
}

/* The parts of a CONTEXT that `context_flags` names, from `s` to `d` (the ranges run to the end of the CONTEXT: runs of those the flags name are copied in one
 * piece), and the flags into the destination's ContextFlags. */
static void copy_context_parts(BYTE *d, const BYTE *s, ULONG context_flags, const struct context_parameters *p) {
  *(ULONG *)(d + p->flags_offset) |= context_flags;
  ULONG start = 0;
  for (const struct context_copy_range *range = p->copy_ranges;; ++range) {
    if (range->flag & context_flags) {
      if (!start) start = range->start;
    } else if (start) {
      memcpy(d + start, s + start, range->start - start);
      start = 0;
    }
    if (range->start == p->context_size) break;
  }
}
/* The extended state of `src` into the XSTATE of `dst`: the components in use in the source, in the layout the destination's XSTATE gets (compacted where the
 * processor compacts). STATUS_BUFFER_OVERFLOW if the destination has no room for an XSTATE header. */
static NTSTATUS copy_xstate(TCOS_CONTEXT_EX *dst, const TCOS_CONTEXT_EX *src, ULONG64 enabled) {
  if (dst->XState.Length < XSTATE_HEADER_BYTES_) return STATUS_BUFFER_OVERFLOW;
  const TCOS_XSTATE_CONFIGURATION *config = xstate_configuration();
  TCOS_XSTATE_HEADER *dst_xs = (TCOS_XSTATE_HEADER *)((BYTE *)dst + dst->XState.Offset);
  const TCOS_XSTATE_HEADER *src_xs = (const TCOS_XSTATE_HEADER *)((const BYTE *)src + src->XState.Offset);
  const ULONG64 src_mask = src_xs->Mask, src_compaction = src_xs->CompactionMask;
  const BOOL src_has_header = src->XState.Length >= XSTATE_HEADER_BYTES_;
  /* (a compacted source has only what its CompactionMask names; a standard one has room for everything) */
  const ULONG64 described = (src_compaction & XSTATE_COMPACTED_) ? src_compaction & enabled : enabled;
  memset(dst_xs, 0, XSTATE_HEADER_BYTES_);
  dst_xs->Mask = src_has_header ? src_mask & ~XSTATE_LEGACY_MASK_ & described : 0;
  dst_xs->CompactionMask = xstate_compaction() ? XSTATE_COMPACTED_ | described : 0;
  for (ULONG64 left = dst_xs->Mask; left; left &= left - 1) {
    const ULONG feature = (ULONG)__builtin_ctzll(left);
    const ULONG size = config->Features[feature].Size;
    const ULONG from = xstate_feature_offset(config, src_compaction, feature) - XSTATE_LEGACY_BYTES_;
    const ULONG to = xstate_feature_offset(config, dst_xs->CompactionMask, feature) - XSTATE_LEGACY_BYTES_;
    if (from > src->XState.Length || size > src->XState.Length - from || to > dst->XState.Length || size > dst->XState.Length - to) continue;      /* (no room for it) */
    memcpy((BYTE *)dst_xs + to, (const BYTE *)src_xs + from, size);
  }
  return STATUS_SUCCESS;
}

/* Copies the parts `context_flags` names from the context of `src` to that of `dst` (both described by their CONTEXT_EX), and with CONTEXT_XSTATE the extended
 * state. STATUS_BUFFER_OVERFLOW if the destination has no room for an XSTATE header (the CONTEXT itself is copied by then). */
EXPORT NTSTATUS NTAPI RtlCopyExtendedContext(TCOS_CONTEXT_EX *dst, ULONG context_flags, TCOS_CONTEXT_EX *src) {
  const struct context_parameters *p = context_parameters(context_flags);
  if (!p) return STATUS_INVALID_PARAMETER;
  const ULONG64 enabled = RtlGetEnabledExtendedFeatures(~0ull);
  if (!enabled && (context_flags & CONTEXT_XSTATE_BIT_)) return (NTSTATUS)0xC00000BB;      /* STATUS_NOT_SUPPORTED */
  copy_context_parts(RtlLocateLegacyContext(dst, NULL), RtlLocateLegacyContext(src, NULL), context_flags, p);
  return (context_flags & CONTEXT_XSTATE_BIT_) ? copy_xstate(dst, src, enabled) : STATUS_SUCCESS;
}

/* Copies the parts `context_flags` names from the CONTEXT `src` to `dst`; with CONTEXT_XSTATE both are followed by their CONTEXT_EX. Both must be CONTEXTs of the
 * architecture the flags name; only the parts the source has are copied, and extended state only into a destination that has room for it. */
EXPORT NTSTATUS NTAPI RtlCopyContext(PVOID dst, ULONG context_flags, PVOID src) {
  const ULONG arch_mask = 0x00010000 | 0x00100000;
  const ULONG64 enabled = RtlGetEnabledExtendedFeatures(~0ull);
  if ((context_flags & CONTEXT_XSTATE_BIT_) && !enabled) return (NTSTATUS)0xC00000BB;      /* STATUS_NOT_SUPPORTED */
  const ULONG arch = context_flags & arch_mask;
  const struct context_parameters *p = context_parameters(context_flags);
  if (!p || arch != p->arch_flag) return STATUS_INVALID_PARAMETER;
  BYTE *d = dst, *s = src;
  const ULONG dst_flags = *(ULONG *)(d + p->flags_offset), src_flags = *(ULONG *)(s + p->flags_offset);
  if ((dst_flags & arch_mask) != arch || (src_flags & arch_mask) != arch) return STATUS_INVALID_PARAMETER;
  context_flags &= src_flags;
  if (context_flags & ~dst_flags & CONTEXT_XSTATE_BIT_) return STATUS_BUFFER_OVERFLOW;
  copy_context_parts(d, s, context_flags, p);
  if (!(context_flags & CONTEXT_XSTATE_BIT_)) return STATUS_SUCCESS;
  return copy_xstate((TCOS_CONTEXT_EX *)(d + p->context_size), (const TCOS_CONTEXT_EX *)(s + p->context_size), enabled);
}
