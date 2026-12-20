/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as
 * published by the Free Software Foundation, either version 3 of the
 * License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/* gdiplus.dll: GpFontFamily, GpFont, GpStringFormat, font collections and text layout/rendering over the kernel font
 * service (NtTcosFont, src/Process/WindowsFonts.hpp). Text is laid out with the face's real metrics and advances and
 * drawn from the glyph coverage bitmaps the service rasterises. Supports text rendering hints (including 1bpp and
 * ClearType subpixel blending), right-to-left/bidirectional runs, vertical rotated columns, hotkey prefixes and
 * character/word/path ellipsis trimming. Included by gdiplus.c after raster.inc. */

#define GP_FONT_FAMILY_NOT_FOUND 14
#define GP_FONT_STYLE_NOT_FOUND 15
#define GP_FILE_NOT_FOUND_ 10

typedef INT32 StringAlignment;
typedef INT32 StringTrimming;
typedef INT32 StringDigitSubstitute;
typedef struct { INT32 First, Length; } CharacterRange;

enum {
  FontStyleRegular_ = 0,
  FontStyleBold_ = 1,
  FontStyleItalic_ = 2,
  FontStyleBoldItalic_ = 3,
  FontStyleUnderline_ = 4,
  FontStyleStrikeout_ = 8
};

enum {
  StringAlignmentNear_ = 0,
  StringAlignmentCenter_ = 1,
  StringAlignmentFar_ = 2
};

enum {
  StringTrimmingNone_ = 0,
  StringTrimmingCharacter_ = 1,
  StringTrimmingWord_ = 2,
  StringTrimmingEllipsisCharacter_ = 3,
  StringTrimmingEllipsisWord_ = 4,
  StringTrimmingEllipsisPath_ = 5
};

enum {
  StringDigitSubstituteUser_ = 0,
  StringDigitSubstituteNone_ = 1,
  StringDigitSubstituteNational_ = 2,
  StringDigitSubstituteTraditional_ = 3
};

enum {
  HotkeyPrefixNone_ = 0,
  HotkeyPrefixShow_ = 1,
  HotkeyPrefixHide_ = 2
};

enum {
  TextHintSystemDefault_ = 0,
  TextHintSingleBitPerPixelGridFit_ = 1,
  TextHintSingleBitPerPixel_ = 2,
  TextHintAntiAliasGridFit_ = 3,
  TextHintAntiAlias_ = 4,
  TextHintClearTypeGridFit_ = 5
};

#define SFF_RIGHT_TO_LEFT 0x00000001
#define SFF_VERTICAL       0x00000002
#define SFF_NO_FIT_BLACK   0x00000004
#define SFF_MEASURE_TRAIL  0x00000800
#define SFF_NO_WRAP        0x00001000
#define SFF_LINE_LIMIT     0x00002000
#define SFF_NO_CLIP        0x00004000

/* ---- NtTcosFont (the same 64-byte request ABI as src/Process/WindowsFonts.hpp) ---- */
typedef LONG NTSTATUS;
__declspec(dllimport) NTSTATUS NTAPI NtTcosFont(void *request);

typedef struct GpFontRequest {
  ULONG size, op, face, x, y, count;
  ULONGLONG in, out;
  ULONG capacity, r0, r1, r2, r3, reserved;
} GpFontRequest;
typedef char GpFontRequestSizeCheck[sizeof(GpFontRequest) == 64 ? 1 : -1];
enum { T_OP_FACE_COUNT = 1, T_OP_FACE_INFO, T_OP_FACE_STRING, T_OP_MAP_CODEPOINTS, T_OP_GLYPH_BOXES, T_OP_KERNING, T_OP_RASTERIZE, T_OP_OUTLINE, T_OP_FONT_DATA, T_OP_ADD_FONT };

typedef struct GpFaceInfo {
  UINT32 units_per_em;
  INT32 ascent, descent, line_gap, x_height, cap_height;
  UINT32 glyph_count;
  UINT16 weight, stretch;
  UINT32 flags;
  BYTE reserved[24];
} GpFaceInfo;
typedef struct GpGlyphBox { INT32 advance, x_min, y_min, x_max, y_max; } GpGlyphBox;

static NTSTATUS text_font_call(ULONG op, ULONG face, ULONG x, ULONG y, ULONG count, const void *in, void *out, ULONG capacity, GpFontRequest *result) {
  GpFontRequest r;
  memset(&r, 0, sizeof(r));
  r.size = sizeof(r);
  r.op = op; r.face = face; r.x = x; r.y = y; r.count = count;
  r.in = (ULONGLONG)(ULONG_PTR)in;
  r.out = (ULONGLONG)(ULONG_PTR)out;
  r.capacity = capacity;
  const NTSTATUS status = NtTcosFont(&r);
  if (result) *result = r;
  return status;
}

static SIZE_T tw_len(const WCHAR *s) { SIZE_T n = 0; while (s && s[n]) ++n; return n; }
static WCHAR tw_lower(WCHAR c) { return c >= 'A' && c <= 'Z' ? (WCHAR)(c + 32) : c; }
static int tw_ieq(const WCHAR *a, const WCHAR *b) {
  if (!a || !b) return a == b;
  for (; *a && *b; ++a, ++b) if (tw_lower(*a) != tw_lower(*b)) return 0;
  return *a == *b;
}
static WCHAR *tw_dup(const WCHAR *s) {
  const SIZE_T n = tw_len(s);
  WCHAR *r = mem_alloc((n + 1) * sizeof(WCHAR));
  if (r) memcpy(r, s, (n + 1) * sizeof(WCHAR));
  return r;
}

static UINT32 text_face_count(void) {
  GpFontRequest r;
  if (text_font_call(T_OP_FACE_COUNT, 0, 0, 0, 0, NULL, NULL, 0, &r) != 0) return 0;
  return r.r0;
}
/* Fills the face info (the service writes 64 bytes into out). */
static BOOL text_face_info_get(UINT32 face, GpFaceInfo *out) {
  if (!out) return FALSE;
  memset(out, 0, sizeof(*out));
  return text_font_call(T_OP_FACE_INFO, face, 0, 0, 0, NULL, out, sizeof(*out) + 1, NULL) == 0;
}
static WCHAR *text_face_name(UINT32 face, UINT32 which) {
  GpFontRequest r;
  const NTSTATUS query = text_font_call(T_OP_FACE_STRING, face, which, 0, 0, NULL, NULL, 0, &r);
  if (query != 0 && query != (NTSTATUS)0xC0000023) return NULL;
  const UINT32 len = r.r0;
  if (len > 4096) return NULL;
  WCHAR *buf = mem_alloc((SIZE_T)(len + 1) * sizeof(WCHAR));
  if (!buf) return NULL;
  if (text_font_call(T_OP_FACE_STRING, face, which, 0, 0, NULL, buf, (len + 1) * 2, NULL) != 0) { mem_free(buf); return NULL; }
  buf[len] = 0;
  return buf;
}
static UINT16 text_map_glyph(UINT32 face, UINT32 cp) {
  UINT32 in = cp;
  UINT16 out = 0;
  if (text_font_call(T_OP_MAP_CODEPOINTS, face, 0, 0, 1, &in, &out, 2, NULL) != 0) return 0;
  return out;
}
static BOOL text_glyph_box(UINT32 face, UINT16 glyph, GpGlyphBox *out) {
  GpGlyphBox box;
  memset(&box, 0, sizeof(box));
  if (text_font_call(T_OP_GLYPH_BOXES, face, 0, 0, 1, &glyph, &box, sizeof(box), NULL) != 0) return FALSE;
  *out = box;
  return TRUE;
}
static BOOL text_rasterize(UINT32 face, UINT16 glyph, UINT32 subpixel, INT32 size26, BYTE **pixels, INT32 *left, INT32 *top, UINT32 *width, UINT32 *height) {
  GpFontRequest r;
  *pixels = NULL;
  if (size26 <= 0 || text_font_call(T_OP_RASTERIZE, face, glyph, subpixel, (ULONG)size26, NULL, NULL, 0, &r) != 0) return FALSE;
  *left = (INT32)r.r0; *top = (INT32)r.r1; *width = r.r2; *height = r.r3;
  if (r.r2 == 0 || r.r3 == 0) return TRUE;
  BYTE *buf = mem_alloc((SIZE_T)r.r2 * r.r3);
  if (!buf) return FALSE;
  if (text_font_call(T_OP_RASTERIZE, face, glyph, subpixel, (ULONG)size26, NULL, buf, r.r2 * r.r3, NULL) != 0) { mem_free(buf); return FALSE; }
  *pixels = buf;
  return TRUE;
}
static UINT32 text_add_font(const void *data, ULONG size) {
  GpFontRequest r;
  if (!data || size == 0 || text_font_call(T_OP_ADD_FONT, 0, 0, 0, size, data, NULL, 0, &r) != 0) return (UINT32)-1;
  return r.r0;
}

/* ---- objects and family aliases ---- */
typedef struct GpFontFamily {
  int kind;                 /* 4: font family */
  LONG refs;
  int immortal;             /* installed families live until shutdown */
  WCHAR *name;              /* the name programs see (e.g. "Tahoma", "TCOS Sans") */
  WCHAR *kernel_name;       /* the bundled family in the font service (e.g. "TCOS Sans") */
  INT32 face[4];            /* face index for regular, bold, italic, bold-italic; -1 = absent */
} GpFontFamily;

typedef struct GpFont {
  int kind;                 /* 5: font */
  struct GpFontFamily *family;     /* held with a reference */
  REAL size;
  INT32 style;
  GpUnit unit;
  UINT32 face;
  GpFaceInfo info;
} GpFont;

typedef struct GpStringFormat {
  int kind;                 /* 6: string format */
  int immortal;             /* the generic default and typographic formats */
  INT32 flags;
  INT32 align, line_align;
  INT32 trimming;
  INT32 hotkey_prefix;
  INT32 digit_substitute, langid;
  REAL first_tab;
  INT32 tab_count;
  REAL *tabs;
  INT32 range_count;
  void *ranges;
} GpStringFormat;

typedef struct GpFontCollection {
  int kind;                 /* 7: font collection */
  int installed;
  int family_count, family_cap;
  GpFontFamily **families;
} GpFontCollection;

static GpFontFamily *text_family_alloc(const WCHAR *kernel, const WCHAR *display) {
  GpFontFamily *f = mem_alloc(sizeof(*f));
  if (!f) return NULL;
  f->kind = 4;
  f->refs = 1;
  f->face[0] = f->face[1] = f->face[2] = f->face[3] = -1;
  f->kernel_name = tw_dup(kernel);
  f->name = tw_dup(display);
  if (!f->kernel_name || !f->name) {
    if (f->kernel_name) mem_free(f->kernel_name);
    if (f->name) mem_free(f->name);
    mem_free(f);
    return NULL;
  }
  return f;
}
static void text_family_destroy(GpFontFamily *f) {
  if (!f) return;
  if (f->name) mem_free(f->name);
  if (f->kernel_name) mem_free(f->kernel_name);
  mem_free(f);
}

/* Map a Windows family name to a bundled family and the canonical name programs see. */
static BOOL text_family_target(const WCHAR *name, const WCHAR **kernel, WCHAR **display) {
  static const struct { const WCHAR *alias; const WCHAR *kernel; } aliases[] = {
    { L"Tahoma", L"TCOS Sans" }, { L"Arial", L"TCOS Sans" }, { L"Segoe UI", L"TCOS Sans" },
    { L"Verdana", L"TCOS Sans" }, { L"Liberation Sans", L"TCOS Sans" }, { L"Helvetica", L"TCOS Sans" },
    { L"Times New Roman", L"TCOS Serif" }, { L"Georgia", L"TCOS Serif" }, { L"Liberation Serif", L"TCOS Serif" },
    { L"Times", L"TCOS Serif" },
    { L"Consolas", L"TCOS Mono" }, { L"Courier New", L"TCOS Mono" }, { L"Liberation Mono", L"TCOS Mono" },
    { L"Lucida Console", L"TCOS Mono" }, { L"Courier", L"TCOS Mono" },
    { L"Symbol", L"TCOS Symbols" }, { L"Wingdings", L"TCOS Symbols" }, { L"Marlett", L"TCOS Symbols" },
    { L"TCOS Fallback", L"TCOS Fallback" }, { L"TCOS Scripture", L"TCOS Scripture" }, { L"TCOS Symbols", L"TCOS Symbols" },
    { L"TCOS Arabic", L"TCOS Arabic" }
  };
  *kernel = NULL;
  *display = NULL;
  if (!name || !name[0]) return FALSE;
  if (tw_ieq(name, L"MS Shell Dlg") || tw_ieq(name, L"MS Shell Dlg 2")) {
    const UINT32 n = text_face_count();
    for (UINT32 i = 0; i < n; ++i) {
      WCHAR *fn = text_face_name(i, 0);
      if (fn && tw_ieq(fn, L"TCOS Sans")) {
        mem_free(fn);
        *kernel = L"TCOS Sans";
        *display = tw_dup(L"Tahoma");
        return *display != NULL;
      }
      if (fn) mem_free(fn);
    }
    *kernel = L"TCOS Sans";
    *display = tw_dup(L"Tahoma");
    return *display != NULL;
  }
  if (tw_ieq(name, L"TCOS Sans") || tw_ieq(name, L"TCOS Serif") || tw_ieq(name, L"TCOS Mono") ||
      tw_ieq(name, L"TCOS Fallback") || tw_ieq(name, L"TCOS Scripture") || tw_ieq(name, L"TCOS Symbols") || tw_ieq(name, L"TCOS Arabic")) {
    /* preserve the service's exact kernel spelling as the display name */
    const UINT32 n = text_face_count();
    for (UINT32 i = 0; i < n; ++i) {
      WCHAR *fn = text_face_name(i, 0);
      if (fn && tw_ieq(fn, name)) {
        *kernel = tw_dup(fn);
        *display = tw_dup(fn);
        mem_free(fn);
        return *kernel && *display;
      }
      if (fn) mem_free(fn);
    }
    return FALSE;
  }
  for (size_t i = 0; i < sizeof(aliases) / sizeof(aliases[0]); ++i) {
    if (tw_ieq(name, aliases[i].alias)) {
      *kernel = aliases[i].kernel;
      *display = tw_dup(name);
      return *display != NULL;
    }
  }
  return FALSE;
}

static void text_family_scan(GpFontFamily *f) {
  const UINT32 count = text_face_count();
  for (UINT32 i = 0; i < count; ++i) {
    WCHAR *fn = text_face_name(i, 0);
    if (!fn) continue;
    const BOOL match = tw_ieq(fn, f->kernel_name);
    mem_free(fn);
    if (!match) continue;
    GpFaceInfo info;
    if (!text_face_info_get(i, &info)) continue;
    INT32 style = 0;
    if (info.flags & 2) style |= 1;
    if (info.flags & 1) style |= 2;
    if (f->face[style] < 0) f->face[style] = (INT32)i;
  }
}

#define TEXT_FAMILY_CACHE 32
static GpFontFamily *g_text_family_cache[TEXT_FAMILY_CACHE];

static GpFontFamily *text_system_family(const WCHAR *kernel, const WCHAR *display) {
  for (int i = 0; i < TEXT_FAMILY_CACHE; ++i) {
    GpFontFamily *f = g_text_family_cache[i];
    if (f && tw_ieq(f->name, display)) return f;
  }
  GpFontFamily *f = text_family_alloc(kernel, display);
  if (!f) return NULL;
  text_family_scan(f);
  if (f->face[0] < 0) {
    for (int i = 0; i < 4; ++i) if (f->face[i] >= 0) { f->face[0] = f->face[i]; break; }
  }
  f->immortal = 1;
  for (int i = 0; i < TEXT_FAMILY_CACHE; ++i) {
    if (!g_text_family_cache[i]) { g_text_family_cache[i] = f; return f; }
  }
  return f;
}

EXPORT GpStatus WINAPI GdipCreateFontFamilyFromName(const WCHAR *name, GpFontCollection *collection, GpFontFamily **family) {
  if (!family) return GP_INVALID_PARAMETER;
  *family = NULL;
  GpStatus st = check_initialized();
  if (st != GP_OK) return st;
  if (!name) return GP_INVALID_PARAMETER;
  if (collection && collection->kind != 7) return GP_INVALID_PARAMETER;
  if (collection && !collection->installed) {
    for (int i = 0; i < collection->family_count; ++i) {
      GpFontFamily *f = collection->families[i];
      if (f && tw_ieq(f->name, name)) { f->refs++; *family = f; return GP_OK; }
    }
    return GP_FONT_FAMILY_NOT_FOUND;
  }
  const WCHAR *kernel = NULL;
  WCHAR *display = NULL;
  if (!text_family_target(name, &kernel, &display)) return GP_FONT_FAMILY_NOT_FOUND;
  GpFontFamily *f = text_system_family(kernel, display);
  if (display) mem_free(display);
  if (!f) return GP_FONT_FAMILY_NOT_FOUND;
  f->refs++;
  *family = f;
  return GP_OK;
}

EXPORT GpStatus WINAPI GdipDeleteFontFamily(GpFontFamily *family) {
  if (!family || family->kind != 4) return GP_INVALID_PARAMETER;
  if (family->immortal) return GP_OK;
  if (--family->refs <= 0) text_family_destroy(family);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipCloneFontFamily(GpFontFamily *family, GpFontFamily **clone) {
  if (!family || family->kind != 4 || !clone) return GP_INVALID_PARAMETER;
  family->refs++;
  *clone = family;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetFamilyName(const GpFontFamily *family, WCHAR name[LF_FACESIZE], LANGID langid) {
  (void)langid;
  if (!family || family->kind != 4) return GP_INVALID_PARAMETER;
  if (!name) return GP_OK;             /* Windows returns Ok and writes nothing */
  UINT32 i = 0;
  for (; family->name && family->name[i] && i < LF_FACESIZE - 1; ++i) name[i] = family->name[i];
  name[i] = 0;
  return GP_OK;
}
static int text_style_face_index(INT32 style) {
  int idx = 0;
  if (style & FontStyleBold_) idx |= 1;
  if (style & FontStyleItalic_) idx |= 2;
  return idx;
}
EXPORT GpStatus WINAPI GdipIsStyleAvailable(const GpFontFamily *family, INT32 style, BOOL *available) {
  if (!family || family->kind != 4 || !available) return GP_INVALID_PARAMETER;
  INT32 s = style;
  if (s < 0 || s > 15 || (s & ~(FontStyleBold_ | FontStyleItalic_ | FontStyleUnderline_ | FontStyleStrikeout_))) return GP_INVALID_PARAMETER;
  const int idx = text_style_face_index(s);
  *available = family->face[idx] >= 0;
  return GP_OK;
}
static GpStatus text_family_metric(const GpFontFamily *family, INT32 style, UINT16 *out, int which) {
  if (!family || family->kind != 4 || !out) return GP_INVALID_PARAMETER;
  if (style < 0 || style > 15) return GP_INVALID_PARAMETER;
  int idx = text_style_face_index(style);
  INT32 face = family->face[idx] >= 0 ? family->face[idx] : family->face[0];
  if (face < 0) return GP_FONT_STYLE_NOT_FOUND;
  GpFaceInfo info;
  if (!text_face_info_get((UINT32)face, &info) || info.units_per_em == 0) return GP_FONT_STYLE_NOT_FOUND;
  UINT32 v = 0;
  switch (which) {
    case 0: v = info.units_per_em; break;
    case 1: v = (UINT32)info.ascent; break;
    case 2: v = (UINT32)info.descent; break;
    default: v = (UINT32)(info.ascent + info.descent + info.line_gap); break;
  }
  if (v > 0xFFFFu) v = 0xFFFFu;
  *out = (UINT16)v;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetEmHeight(const GpFontFamily *family, INT32 style, UINT16 *em) { return text_family_metric(family, style, em, 0); }
EXPORT GpStatus WINAPI GdipGetCellAscent(const GpFontFamily *family, INT32 style, UINT16 *ascent) { return text_family_metric(family, style, ascent, 1); }
EXPORT GpStatus WINAPI GdipGetCellDescent(const GpFontFamily *family, INT32 style, UINT16 *descent) { return text_family_metric(family, style, descent, 2); }
EXPORT GpStatus WINAPI GdipGetLineSpacing(const GpFontFamily *family, INT32 style, UINT16 *spacing) { return text_family_metric(family, style, spacing, 3); }

EXPORT GpStatus WINAPI GdipGetGenericFontFamilySansSerif(GpFontFamily **family) {
  if (!family) return GP_INVALID_PARAMETER;
  *family = NULL;
  GpStatus st = check_initialized(); if (st != GP_OK) return st;
  GpFontFamily *f = text_system_family(L"TCOS Sans", L"TCOS Sans");
  if (!f) return GP_FONT_FAMILY_NOT_FOUND;
  f->refs++;
  *family = f;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetGenericFontFamilySerif(GpFontFamily **family) {
  if (!family) return GP_INVALID_PARAMETER;
  *family = NULL;
  GpStatus st = check_initialized(); if (st != GP_OK) return st;
  GpFontFamily *f = text_system_family(L"TCOS Serif", L"TCOS Serif");
  if (!f) return GP_FONT_FAMILY_NOT_FOUND;
  f->refs++;
  *family = f;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetGenericFontFamilyMonospace(GpFontFamily **family) {
  if (!family) return GP_INVALID_PARAMETER;
  *family = NULL;
  GpStatus st = check_initialized(); if (st != GP_OK) return st;
  GpFontFamily *f = text_system_family(L"TCOS Mono", L"TCOS Mono");
  if (!f) return GP_FONT_FAMILY_NOT_FOUND;
  f->refs++;
  *family = f;
  return GP_OK;
}

/* ---- font collections ---- */
static GpFontCollection g_installed_collection = { 7, 1, 0, 0, NULL };

static void text_installed_families(void) {
  if (g_installed_collection.family_count > 0) return;
  static const struct { const WCHAR *kernel; const WCHAR *display; } list[] = {
    { L"TCOS Sans", L"TCOS Sans" }, { L"TCOS Sans", L"Tahoma" }, { L"TCOS Sans", L"Arial" }, { L"TCOS Sans", L"Segoe UI" },
    { L"TCOS Serif", L"TCOS Serif" }, { L"TCOS Serif", L"Times New Roman" }, { L"TCOS Serif", L"Georgia" },
    { L"TCOS Mono", L"TCOS Mono" }, { L"TCOS Mono", L"Courier New" }, { L"TCOS Mono", L"Consolas" }
  };
  GpFontFamily **arr = mem_alloc(sizeof(*arr) * (sizeof(list) / sizeof(list[0])));
  if (!arr) return;
  for (size_t i = 0; i < sizeof(list) / sizeof(list[0]); ++i) {
    GpFontFamily *f = text_system_family(list[i].kernel, list[i].display);
    if (f) arr[g_installed_collection.family_count++] = f;
  }
  g_installed_collection.families = arr;
  g_installed_collection.family_cap = (int)(sizeof(list) / sizeof(list[0]));
}
EXPORT GpStatus WINAPI GdipNewInstalledFontCollection(GpFontCollection **collection) {
  if (!collection) return GP_INVALID_PARAMETER;
  GpStatus st = check_initialized(); if (st != GP_OK) return st;
  text_installed_families();
  *collection = &g_installed_collection;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipNewPrivateFontCollection(GpFontCollection **collection) {
  if (!collection) return GP_INVALID_PARAMETER;
  *collection = NULL;
  GpStatus st = check_initialized(); if (st != GP_OK) return st;
  GpFontCollection *c = mem_alloc(sizeof(*c));
  if (!c) return GP_OUT_OF_MEMORY;
  c->kind = 7;
  *collection = c;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipDeletePrivateFontCollection(GpFontCollection **collection) {
  if (!collection || !*collection || (*collection)->kind != 7 || (*collection)->installed) return GP_INVALID_PARAMETER;
  GpFontCollection *c = *collection;
  for (int i = 0; i < c->family_count; ++i) {
    GpFontFamily *f = c->families[i];
    if (f && !f->immortal && --f->refs <= 0) text_family_destroy(f);
  }
  if (c->families) mem_free(c->families);
  mem_free(c);
  *collection = NULL;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetFontCollectionFamilyCount(GpFontCollection *collection, INT *count) {
  if (!collection || collection->kind != 7 || !count) return GP_INVALID_PARAMETER;
  if (collection->installed) text_installed_families();
  *count = collection->family_count;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetFontCollectionFamilyList(GpFontCollection *collection, INT num, GpFontFamily **families, INT *found) {
  if (!collection || collection->kind != 7 || !families || !found || num <= 0) return GP_INVALID_PARAMETER;
  if (collection->installed) text_installed_families();
  INT n = num < collection->family_count ? num : collection->family_count;
  for (INT i = 0; i < n; ++i) families[i] = collection->families[i];
  *found = n;
  return GP_OK;
}
static GpStatus text_collection_add_face(GpFontCollection *c, UINT32 face) {
  WCHAR *fname = text_face_name(face, 0);
  if (!fname || !fname[0]) { if (fname) mem_free(fname); return GP_OUT_OF_MEMORY; }
  for (int i = 0; i < c->family_count; ++i) {
    GpFontFamily *f = c->families[i];
    if (f && tw_ieq(f->name, fname)) {
      GpFaceInfo info;
      if (text_face_info_get(face, &info)) {
        int idx = ((info.flags & 2) ? 1 : 0) | ((info.flags & 1) ? 2 : 0);
        if (f->face[idx] < 0) f->face[idx] = (INT32)face;
      }
      mem_free(fname);
      return GP_OK;
    }
  }
  GpFontFamily *f = text_family_alloc(fname, fname);
  mem_free(fname);
  if (!f) return GP_OUT_OF_MEMORY;
  GpFaceInfo info;
  if (text_face_info_get(face, &info)) {
    int idx = ((info.flags & 2) ? 1 : 0) | ((info.flags & 1) ? 2 : 0);
    f->face[idx] = (INT32)face;
    if (f->face[0] < 0) f->face[0] = (INT32)face;
  } else f->face[0] = (INT32)face;
  if (c->family_count >= c->family_cap) {
    INT nc = c->family_cap ? c->family_cap * 2 : 4;
    GpFontFamily **na = mem_alloc((size_t)nc * sizeof(*na));
    if (!na) { text_family_destroy(f); return GP_OUT_OF_MEMORY; }
    if (c->families) { memcpy(na, c->families, (size_t)c->family_count * sizeof(*na)); mem_free(c->families); }
    c->families = na;
    c->family_cap = nc;
  }
  c->families[c->family_count++] = f;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipPrivateAddMemoryFont(GpFontCollection *collection, const void *data, INT size) {
  if (!collection || collection->kind != 7 || collection->installed || !data || size <= 0) return GP_INVALID_PARAMETER;
  UINT32 face = text_add_font(data, (ULONG)size);
  if (face == (UINT32)-1) return GP_FILE_NOT_FOUND_;
  return text_collection_add_face(collection, face);
}
EXPORT GpStatus WINAPI GdipPrivateAddFontFile(GpFontCollection *collection, const WCHAR *filename) {
  if (!collection || collection->kind != 7 || collection->installed || !filename) return GP_INVALID_PARAMETER;
  HANDLE file = CreateFileW(filename, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
  if (file == INVALID_HANDLE_VALUE) return GP_FILE_NOT_FOUND_;
  BYTE *buf = NULL;
  DWORD total = 0;
  LARGE_INTEGER sz;
  GpStatus st = GP_OUT_OF_MEMORY;
  if (GetFileSizeEx(file, &sz) && sz.QuadPart > 0 && sz.QuadPart <= 8 * 1024 * 1024) {
    total = (DWORD)sz.QuadPart;
    buf = mem_alloc(total);
    DWORD got = 0;
    if (buf && ReadFile(file, buf, total, &got, NULL) && got == total) st = GdipPrivateAddMemoryFont(collection, buf, (INT)total);
    if (st == GP_OUT_OF_MEMORY && buf) st = GP_FILE_NOT_FOUND_;
  }
  if (buf) mem_free(buf);
  CloseHandle(file);
  return st;
}

/* ---- fonts ---- */
static BOOL text_valid_unit(GpUnit u) { return (INT32)u >= UnitWorld && (INT32)u <= UnitMillimeter; }
static BOOL text_valid_style(INT32 style) {
  return style >= 0 && style <= 15 && (style & ~(FontStyleBold_ | FontStyleItalic_ | FontStyleUnderline_ | FontStyleStrikeout_)) == 0;
}

EXPORT GpStatus WINAPI GdipCreateFont(const GpFontFamily *family, REAL size, INT32 style, GpUnit unit, GpFont **font) {
  if (!font) return GP_INVALID_PARAMETER;
  *font = NULL;
  GpStatus st = check_initialized(); if (st != GP_OK) return st;
  if (!family || family->kind != 4 || !(size > 0.0f) || !text_valid_style(style) || !text_valid_unit(unit)) return GP_INVALID_PARAMETER;
  const int idx = text_style_face_index(style);
  INT32 face = family->face[idx] >= 0 ? family->face[idx] : -1;
  if (face < 0) return GP_FONT_STYLE_NOT_FOUND;
  GpFont *f = mem_alloc(sizeof(*f));
  if (!f) return GP_OUT_OF_MEMORY;
  f->kind = 5;
  f->family = (GpFontFamily *)family;
  f->family->refs++;
  f->size = size;
  f->style = style;
  f->unit = unit;
  f->face = (UINT32)face;
  if (!text_face_info_get(f->face, &f->info) || f->info.units_per_em == 0) {
    f->family->refs--;
    mem_free(f);
    return GP_FONT_STYLE_NOT_FOUND;
  }
  *font = f;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipDeleteFont(GpFont *font) {
  if (!font || font->kind != 5) return GP_INVALID_PARAMETER;
  if (font->family) {
    if (!font->family->immortal && --font->family->refs <= 0) text_family_destroy(font->family);
  }
  mem_free(font);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipCloneFont(GpFont *font, GpFont **clone) {
  if (!font || font->kind != 5 || !clone) return GP_INVALID_PARAMETER;
  GpFont *f = mem_alloc(sizeof(*f));
  if (!f) { *clone = NULL; return GP_OUT_OF_MEMORY; }
  *f = *font;
  f->family->refs++;
  *clone = f;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetFamily(GpFont *font, GpFontFamily **family) {
  if (!font || font->kind != 5 || !family) return GP_INVALID_PARAMETER;
  font->family->refs++;
  *family = font->family;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetFontStyle(GpFont *font, INT *style) {
  if (!font || font->kind != 5 || !style) return GP_INVALID_PARAMETER;
  *style = font->style;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetFontSize(GpFont *font, REAL *size) {
  if (!font || font->kind != 5 || !size) return GP_INVALID_PARAMETER;
  *size = font->size;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetFontUnit(GpFont *font, GpUnit *unit) {
  if (!font || font->kind != 5 || !unit) return GP_INVALID_PARAMETER;
  *unit = font->unit;
  return GP_OK;
}
/* Font size in device pixels at a DPI. */
static float text_font_unit_px(const GpFont *font, REAL dpi) {
  switch (font->unit) {
    case UnitPoint: return font->size * dpi / 72.0f;
    case UnitInch: return font->size * dpi;
    case UnitDocument: return font->size * dpi / 300.0f;
    case UnitMillimeter: return font->size * dpi / 25.4f;
    default: return font->size;       /* World, Display, Pixel */
  }
}
static float text_font_line_ratio(const GpFont *font) {
  if (!font->info.units_per_em) return 0.0f;
  return (float)(font->info.ascent + font->info.descent + font->info.line_gap) / (float)font->info.units_per_em;
}
static float text_font_ascent_ratio(const GpFont *font) { return font->info.units_per_em ? (float)font->info.ascent / (float)font->info.units_per_em : 0.0f; }
EXPORT GpStatus WINAPI GdipGetFontHeightGivenDPI(const GpFont *font, REAL dpi, REAL *height) {
  if (!font || font->kind != 5 || !height || !(dpi > 0.0f)) return GP_INVALID_PARAMETER;
  *height = text_font_unit_px(font, dpi) * text_font_line_ratio(font);
  return GP_OK;
}
static float text_gfx_world_scale_x(GpGraphics *g) { return gp_sqrtf(g->world.m[0] * g->world.m[0] + g->world.m[1] * g->world.m[1]); }
static float text_gfx_world_scale_y(GpGraphics *g) { return gp_sqrtf(g->world.m[2] * g->world.m[2] + g->world.m[3] * g->world.m[3]); }
static float text_gfx_page_factor_x(GpGraphics *g) { return g ? g->page_scale * graphics_unit_factor_x(g, g->page_unit) : 1.0f; }
static float text_gfx_page_factor_y(GpGraphics *g) { return g ? g->page_scale * graphics_unit_factor_y(g, g->page_unit) : 1.0f; }
EXPORT GpStatus WINAPI GdipGetFontHeight(const GpFont *font, const GpGraphics *graphics, REAL *height) {
  if (!font || font->kind != 5 || !height) return GP_INVALID_PARAMETER;
  const REAL dpi = graphics ? graphics->dpi_y : 96.0f;
  REAL h = text_font_unit_px(font, dpi) * text_font_line_ratio(font);
  if (graphics) h *= text_gfx_world_scale_y((GpGraphics *)graphics);
  *height = h;
  return GP_OK;
}

/* LOGFONT conversions. The face name is the family name programs see. */
static void text_fill_logfontW(const GpFont *font, const GpGraphics *g, LOGFONTW *lf) {
  memset(lf, 0, sizeof(*lf));
  REAL dpi = g ? g->dpi_y : 96.0f;
  float px = text_font_unit_px(font, dpi);
  if (g) {
    /* GDI+ scales the LOGFONT height by the world transform's vertical magnitude. */
    px *= text_gfx_world_scale_y((GpGraphics *)g);
  }
  LONG h = (LONG)(px + 0.5f);
  if (h == 0) h = 1;
  lf->lfHeight = -h;
  lf->lfWeight = (font->style & FontStyleBold_) ? 700 : 400;
  lf->lfItalic = (font->style & FontStyleItalic_) ? 1 : 0;
  lf->lfUnderline = (font->style & FontStyleUnderline_) ? 1 : 0;
  lf->lfStrikeOut = (font->style & FontStyleStrikeout_) ? 1 : 0;
  lf->lfCharSet = ANSI_CHARSET;
  UINT32 i = 0;
  for (; font->family->name && font->family->name[i] && i < LF_FACESIZE - 1; ++i) lf->lfFaceName[i] = font->family->name[i];
  lf->lfFaceName[i] = 0;
}
EXPORT GpStatus WINAPI GdipGetLogFontW(GpFont *font, GpGraphics *graphics, LOGFONTW *lf) {
  if (!font || font->kind != 5 || !graphics || graphics->kind != 2 || !lf) return GP_INVALID_PARAMETER;
  text_fill_logfontW(font, graphics, lf);
  return GP_OK;
}
static void text_w_to_a(const WCHAR *src, char *dst, size_t n) {
  size_t i = 0;
  for (; src && src[i] && i + 1 < n; ++i) dst[i] = (char)(src[i] < 128 ? src[i] : '?');
  if (n) dst[i] = 0;
}
EXPORT GpStatus WINAPI GdipGetLogFontA(GpFont *font, GpGraphics *graphics, LOGFONTA *lf) {
  if (!font || font->kind != 5 || !graphics || graphics->kind != 2 || !lf) return GP_INVALID_PARAMETER;
  LOGFONTW w;
  text_fill_logfontW(font, graphics, &w);
  memset(lf, 0, sizeof(*lf));
  lf->lfHeight = w.lfHeight; lf->lfWeight = w.lfWeight; lf->lfItalic = w.lfItalic;
  lf->lfUnderline = w.lfUnderline; lf->lfStrikeOut = w.lfStrikeOut; lf->lfCharSet = w.lfCharSet;
  text_w_to_a(w.lfFaceName, lf->lfFaceName, LF_FACESIZE);
  return GP_OK;
}

static GpStatus text_create_from_metrics(const WCHAR *face_name, REAL size_px, INT32 style, GpFont **font) {
  const WCHAR *req = (face_name && face_name[0]) ? face_name : L"Tahoma";
  const WCHAR *kernel = NULL;
  WCHAR *display = NULL;
  if (!text_family_target(req, &kernel, &display)) {
    /* Unknown LOGFONT faces substitute the sans-serif default, like Windows. */
    if (!text_family_target(L"Tahoma", &kernel, &display)) return GP_FONT_FAMILY_NOT_FOUND;
  }
  GpFontFamily *family = text_system_family(kernel, display);
  if (display) mem_free(display);
  if (!family) return GP_FONT_FAMILY_NOT_FOUND;
  /* Positive LOGFONT heights are cell heights: convert to em size. */
  REAL size = size_px;
  if (size <= 0.0f) size = 12.0f;
  GpFont *f = NULL;
  GpStatus st = GdipCreateFont(family, size, style, UnitWorld, &f);
  if (st == GP_OK) *font = f;
  return st;
}

EXPORT GpStatus WINAPI GdipCreateFontFromLogfontW(HDC hdc, const LOGFONTW *lf, GpFont **font) {
  (void)hdc;
  if (!font) return GP_INVALID_PARAMETER;
  *font = NULL;
  GpStatus st = check_initialized(); if (st != GP_OK) return st;
  if (!lf) return GP_INVALID_PARAMETER;
  INT32 style = FontStyleRegular_;
  if (lf->lfWeight >= 600) style |= FontStyleBold_;
  if (lf->lfItalic) style |= FontStyleItalic_;
  if (lf->lfUnderline) style |= FontStyleUnderline_;
  if (lf->lfStrikeOut) style |= FontStyleStrikeout_;
  REAL size = lf->lfHeight < 0 ? (REAL)(-lf->lfHeight) : (REAL)lf->lfHeight;
  if (lf->lfHeight > 0) {
    /* positive height is the cell height; the em size is smaller */
    GpFaceInfo info;
    const WCHAR *kernel = NULL; WCHAR *display = NULL; UINT32 face = 0; BOOL have = FALSE;
    const WCHAR *req = lf->lfFaceName[0] ? lf->lfFaceName : L"Tahoma";
    if (text_family_target(req, &kernel, &display)) {
      GpFontFamily *fam = text_system_family(kernel, display);
      if (display) mem_free(display);
      if (fam) {
        int idx = text_style_face_index(style);
        INT32 fi = fam->face[idx] >= 0 ? fam->face[idx] : fam->face[0];
        if (fi >= 0 && text_face_info_get((UINT32)fi, &info) && info.units_per_em) {
          const float ratio = (float)(info.ascent + info.descent + info.line_gap) / (float)info.units_per_em;
          if (ratio > 0.0f) size /= ratio;
          have = TRUE;
        }
      }
    }
    (void)face; (void)have;
  }
  return text_create_from_metrics(lf->lfFaceName, size, style, font);
}
EXPORT GpStatus WINAPI GdipCreateFontFromLogfontA(HDC hdc, const LOGFONTA *lf, GpFont **font) {
  if (!font) return GP_INVALID_PARAMETER;
  *font = NULL;
  if (!lf) return GP_INVALID_PARAMETER;
  WCHAR name[LF_FACESIZE];
  int i = 0;
  for (; i < LF_FACESIZE - 1 && lf->lfFaceName[i]; ++i) name[i] = (WCHAR)(unsigned char)lf->lfFaceName[i];
  name[i] = 0;
  LOGFONTW w;
  memset(&w, 0, sizeof(w));
  w.lfHeight = lf->lfHeight; w.lfWidth = lf->lfWidth; w.lfWeight = lf->lfWeight;
  w.lfItalic = lf->lfItalic; w.lfUnderline = lf->lfUnderline; w.lfStrikeOut = lf->lfStrikeOut;
  w.lfCharSet = lf->lfCharSet;
  memcpy(w.lfFaceName, name, sizeof(name));
  return GdipCreateFontFromLogfontW(hdc, &w, font);
}
EXPORT GpStatus WINAPI GdipCreateFontFromDC(HDC hdc, GpFont **font) {
  if (!font) return GP_INVALID_PARAMETER;
  *font = NULL;
  GpStatus st = check_initialized(); if (st != GP_OK) return st;
  if (!hdc) return GP_INVALID_PARAMETER;
  HFONT hf = (HFONT)GetCurrentObject(hdc, OBJ_FONT);
  if (!hf) return GP_NOT_IMPLEMENTED;
  LOGFONTW lf;
  memset(&lf, 0, sizeof(lf));
  if (!GetObjectW(hf, sizeof(lf), &lf)) return GP_INVALID_PARAMETER;
  return GdipCreateFontFromLogfontW(hdc, &lf, font);
}

/* ---- string format ---- */
static void text_format_init(GpStringFormat *f) {
  memset(f, 0, sizeof(*f));
  f->kind = 6;
  f->flags = 0;
  f->align = StringAlignmentNear_;
  f->line_align = StringAlignmentNear_;
  f->trimming = StringTrimmingCharacter_;
  f->hotkey_prefix = 0;
  f->digit_substitute = StringDigitSubstituteUser_;
  f->langid = 0;
  f->first_tab = 0.0f;
}
static GpStringFormat g_generic_default;
static GpStringFormat g_generic_typographic;
static int g_generic_ready;
static void text_generic_init(void) {
  if (g_generic_ready) return;
  text_format_init(&g_generic_default);
  g_generic_default.immortal = 1;
  text_format_init(&g_generic_typographic);
  g_generic_typographic.immortal = 1;
  g_generic_typographic.flags = SFF_NO_FIT_BLACK | SFF_LINE_LIMIT | SFF_NO_CLIP;
  g_generic_typographic.trimming = StringTrimmingNone_;
  g_generic_ready = 1;
}
EXPORT GpStatus WINAPI GdipCreateStringFormat(INT flags, LANGID langid, GpStringFormat **format) {
  if (!format) return GP_INVALID_PARAMETER;
  *format = NULL;
  GpStatus st = check_initialized(); if (st != GP_OK) return st;
  GpStringFormat *f = mem_alloc(sizeof(*f));
  if (!f) return GP_OUT_OF_MEMORY;
  text_format_init(f);
  f->flags = flags;
  f->langid = langid;
  *format = f;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipStringFormatGetGenericDefault(GpStringFormat **format) {
  if (!format) return GP_INVALID_PARAMETER;
  GpStatus st = check_initialized(); if (st != GP_OK) return st;
  text_generic_init();
  *format = &g_generic_default;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipStringFormatGetGenericTypographic(GpStringFormat **format) {
  if (!format) return GP_INVALID_PARAMETER;
  GpStatus st = check_initialized(); if (st != GP_OK) return st;
  text_generic_init();
  *format = &g_generic_typographic;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipDeleteStringFormat(GpStringFormat *format) {
  if (!format || format->kind != 6) return GP_INVALID_PARAMETER;
  if (format->immortal) return GP_OK;
  if (format->tabs) mem_free(format->tabs);
  if (format->ranges) mem_free(format->ranges);
  mem_free(format);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipCloneStringFormat(const GpStringFormat *format, GpStringFormat **clone) {
  if (!format || format->kind != 6 || !clone) return GP_INVALID_PARAMETER;
  GpStringFormat *f = mem_alloc(sizeof(*f));
  if (!f) { *clone = NULL; return GP_OUT_OF_MEMORY; }
  *f = *format;
  f->immortal = 0;
  f->tabs = NULL; f->ranges = NULL;
  if (format->tab_count > 0 && format->tabs) {
    f->tabs = mem_alloc((size_t)format->tab_count * sizeof(REAL));
    if (!f->tabs) { mem_free(f); *clone = NULL; return GP_OUT_OF_MEMORY; }
    memcpy(f->tabs, format->tabs, (size_t)format->tab_count * sizeof(REAL));
  }
  if (format->range_count > 0 && format->ranges) {
    f->ranges = mem_alloc((size_t)format->range_count * 8);
    if (!f->ranges) { if (f->tabs) mem_free(f->tabs); mem_free(f); *clone = NULL; return GP_OUT_OF_MEMORY; }
    memcpy(f->ranges, format->ranges, (size_t)format->range_count * 8);
  }
  *clone = f;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetStringFormatFlags(const GpStringFormat *format, INT *flags) {
  if (!format || format->kind != 6 || !flags) return GP_INVALID_PARAMETER;
  *flags = format->flags; return GP_OK;
}
EXPORT GpStatus WINAPI GdipSetStringFormatFlags(GpStringFormat *format, INT flags) {
  if (!format || format->kind != 6) return GP_INVALID_PARAMETER;
  format->flags = flags; return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetStringFormatAlign(const GpStringFormat *format, StringAlignment *align) {
  if (!format || format->kind != 6 || !align) return GP_INVALID_PARAMETER;
  *align = (StringAlignment)format->align; return GP_OK;
}
EXPORT GpStatus WINAPI GdipSetStringFormatAlign(GpStringFormat *format, StringAlignment align) {
  if (!format || format->kind != 6) return GP_INVALID_PARAMETER;
  if ((INT32)align < 0 || (INT32)align > 2) return GP_INVALID_PARAMETER;
  format->align = align; return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetStringFormatLineAlign(const GpStringFormat *format, StringAlignment *align) {
  if (!format || format->kind != 6 || !align) return GP_INVALID_PARAMETER;
  *align = (StringAlignment)format->line_align; return GP_OK;
}
EXPORT GpStatus WINAPI GdipSetStringFormatLineAlign(GpStringFormat *format, StringAlignment align) {
  if (!format || format->kind != 6) return GP_INVALID_PARAMETER;
  if ((INT32)align < 0 || (INT32)align > 2) return GP_INVALID_PARAMETER;
  format->line_align = align; return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetStringFormatTrimming(const GpStringFormat *format, StringTrimming *trimming) {
  if (!format || format->kind != 6 || !trimming) return GP_INVALID_PARAMETER;
  *trimming = (StringTrimming)format->trimming; return GP_OK;
}
EXPORT GpStatus WINAPI GdipSetStringFormatTrimming(GpStringFormat *format, StringTrimming trimming) {
  if (!format || format->kind != 6) return GP_INVALID_PARAMETER;
  if ((INT32)trimming < 0 || (INT32)trimming > 5) return GP_INVALID_PARAMETER;
  format->trimming = trimming; return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetStringFormatHotkeyPrefix(const GpStringFormat *format, INT *prefix) {
  if (!format || format->kind != 6 || !prefix) return GP_INVALID_PARAMETER;
  *prefix = format->hotkey_prefix; return GP_OK;
}
EXPORT GpStatus WINAPI GdipSetStringFormatHotkeyPrefix(GpStringFormat *format, INT prefix) {
  if (!format || format->kind != 6) return GP_INVALID_PARAMETER;
  format->hotkey_prefix = prefix; return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetStringFormatDigitSubstitution(const GpStringFormat *format, LANGID *langid, StringDigitSubstitute *sub) {
  if (!format || format->kind != 6) return GP_INVALID_PARAMETER;
  if (langid) *langid = (LANGID)format->langid;
  if (sub) *sub = (StringDigitSubstitute)format->digit_substitute;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipSetStringFormatDigitSubstitution(GpStringFormat *format, LANGID langid, StringDigitSubstitute sub) {
  if (!format || format->kind != 6) return GP_INVALID_PARAMETER;
  format->langid = langid;
  format->digit_substitute = sub;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipSetStringFormatTabStops(GpStringFormat *format, REAL first, INT count, const REAL *tabs) {
  if (!format || format->kind != 6 || !tabs) return GP_INVALID_PARAMETER;
  if (count < 0) count = 0;
  if (count > 0) {
    REAL *copy = mem_alloc((size_t)count * sizeof(REAL));
    if (!copy) return GP_OUT_OF_MEMORY;
    memcpy(copy, tabs, (size_t)count * sizeof(REAL));
    if (format->tabs) mem_free(format->tabs);
    format->tabs = copy;
    format->tab_count = count;
    format->first_tab = first;
  } else {
    /* Windows ignores a zero tab count for storage (test_tabstops), only updates first. */
    if (format->tab_count == 0) format->first_tab = first;
  }
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetStringFormatTabStopCount(const GpStringFormat *format, INT *count) {
  if (!format || format->kind != 6 || !count) return GP_INVALID_PARAMETER;
  *count = format->tab_count; return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetStringFormatTabStops(const GpStringFormat *format, INT count, REAL *first, REAL *tabs) {
  if (!format || format->kind != 6 || !first || !tabs) return GP_INVALID_PARAMETER;
  *first = format->first_tab;
  INT n = count < format->tab_count ? count : format->tab_count;
  for (INT i = 0; i < n; ++i) tabs[i] = format->tabs[i];
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetStringFormatMeasurableCharacterRangeCount(const GpStringFormat *format, INT *count) {
  if (!format || format->kind != 6 || !count) return GP_INVALID_PARAMETER;
  *count = format->range_count; return GP_OK;
}
EXPORT GpStatus WINAPI GdipSetStringFormatMeasurableCharacterRanges(GpStringFormat *format, INT count, const void *ranges) {
  if (!format || format->kind != 6) return GP_INVALID_PARAMETER;
  if (count < 0 || (count > 0 && !ranges)) return GP_INVALID_PARAMETER;
  if (format->ranges) { mem_free(format->ranges); format->ranges = NULL; }
  format->range_count = 0;
  if (count > 0) {
    void *copy = mem_alloc((size_t)count * 8);
    if (!copy) return GP_OUT_OF_MEMORY;
    memcpy(copy, ranges, (size_t)count * 8);
    format->ranges = copy;
    format->range_count = count;
  }
  return GP_OK;
}

/* ---- text measurement and layout ---- */
typedef struct TextItem {
  UINT32 cp;
  INT index;                  /* UTF-16 index in the caller's text */
  UINT8 units;                /* UTF-16 code units represented (2 for a pair) */
  UINT8 hotkey;               /* 1 when this glyph is the hotkey target */
} TextItem;

typedef struct TextLine {
  INT start, end;             /* item range for the prefix */
  INT tail_start, tail_end;   /* item range for the suffix (ellipsis path) */
  INT ellipsis;               /* append an ellipsis between prefix and suffix */
  float width;                /* horizontal width, or vertical length */
} TextLine;

typedef struct TextGlyphPos {
  UINT16 glyph;
  float x, y, advance;
  INT index;
  UINT8 underline, strikeout;
} TextGlyphPos;

typedef struct TextLayout {
  TextItem *items;
  int item_count, item_cap;
  TextLine *lines;
  int line_count, line_cap;
  TextGlyphPos *glyphs;
  int glyph_count, glyph_cap;
  float em_x, em_y, line_height, ascent, descent, line_ratio, max_width;
  float origin_x, origin_y;
  float rect_w, rect_h;
  float bounds_w, bounds_h;
  BOOL has_w, has_h, vertical, rtl;
  int chars_fitted, lines_filled;
  int x_align, y_align, trimming, hotkey, flags;
} TextLayout;

static void text_layout_free(TextLayout *l) {
  if (l->items) mem_free(l->items);
  if (l->lines) mem_free(l->lines);
  if (l->glyphs) mem_free(l->glyphs);
  memset(l, 0, sizeof(*l));
}
static BOOL text_layout_add_item(TextLayout *l, UINT32 cp, INT index, UINT8 units, UINT8 hotkey) {
  if (l->item_count >= l->item_cap) {
    int nc = l->item_cap ? l->item_cap * 2 : 32;
    TextItem *ni = mem_alloc((size_t)nc * sizeof(*ni));
    if (!ni) return FALSE;
    if (l->items) { memcpy(ni, l->items, (size_t)l->item_count * sizeof(*ni)); mem_free(l->items); }
    l->items = ni;
    l->item_cap = nc;
  }
  TextItem *it = &l->items[l->item_count++];
  it->cp = cp; it->index = index; it->units = units; it->hotkey = hotkey;
  return TRUE;
}
static BOOL text_layout_add_line(TextLayout *l, INT start, INT end, float width) {
  if (l->line_count >= l->line_cap) {
    int nc = l->line_cap ? l->line_cap * 2 : 8;
    TextLine *nl = mem_alloc((size_t)nc * sizeof(*nl));
    if (!nl) return FALSE;
    if (l->lines) { memcpy(nl, l->lines, (size_t)l->line_count * sizeof(*nl)); mem_free(l->lines); }
    l->lines = nl;
    l->line_cap = nc;
  }
  TextLine *ln = &l->lines[l->line_count++];
  ln->start = start; ln->end = end; ln->tail_start = ln->tail_end = -1; ln->ellipsis = 0; ln->width = width;
  return TRUE;
}
static BOOL text_layout_add_glyph(TextLayout *l, UINT16 glyph, float x, float y, float advance, INT index, UINT8 underline, UINT8 strikeout) {
  if (l->glyph_count >= l->glyph_cap) {
    int nc = l->glyph_cap ? l->glyph_cap * 2 : 32;
    TextGlyphPos *ng = mem_alloc((size_t)nc * sizeof(*ng));
    if (!ng) return FALSE;
    if (l->glyphs) { memcpy(ng, l->glyphs, (size_t)l->glyph_count * sizeof(*ng)); mem_free(l->glyphs); }
    l->glyphs = ng;
    l->glyph_cap = nc;
  }
  TextGlyphPos *g = &l->glyphs[l->glyph_count++];
  g->glyph = glyph; g->x = x; g->y = y; g->advance = advance; g->index = index;
  g->underline = underline; g->strikeout = strikeout;
  return TRUE;
}
static UINT32 text_next_codepoint(const WCHAR *text, INT len, INT *at) {
  const UINT32 c = text[*at];
  if (c >= 0xD800 && c <= 0xDBFF && *at + 1 < len) {
    const UINT32 d = text[*at + 1];
    if (d >= 0xDC00 && d <= 0xDFFF) {
      *at += 2;
      return 0x10000u + ((c - 0xD800u) << 10) + (d - 0xDC00u);
    }
  }
  *at += 1;
  return c;
}
static BOOL text_layout_build_items(TextLayout *L, const WCHAR *text, INT len) {
  INT i = 0;
  BOOL mark = FALSE;
  const BOOL prefix_mode = L->hotkey == HotkeyPrefixShow_ || L->hotkey == HotkeyPrefixHide_;
  while (i < len) {
    const WCHAR c = text[i];
    if (c == '\r' || c == '\n') {
      INT units = 1;
      if (c == '\r' && i + 1 < len && text[i + 1] == '\n') units = 2;
      if (!text_layout_add_item(L, '\n', i, (UINT8)units, 0)) return FALSE;
      mark = FALSE;
      i += units;
      continue;
    }
    if (prefix_mode && c == '&') {
      if (i + 1 < len && text[i + 1] == '&') {
        if (!text_layout_add_item(L, '&', i, 2, 0)) return FALSE;
        mark = FALSE;
        i += 2;
        continue;
      }
      if (i + 1 < len && text[i + 1] != '\r' && text[i + 1] != '\n') {
        mark = TRUE;
        ++i;
        continue;
      }
    }
    const INT start = i;
    const UINT32 cp = text_next_codepoint(text, len, &i);
    const UINT8 hot = (L->hotkey == HotkeyPrefixShow_ && mark) ? 1 : 0;
    if (!text_layout_add_item(L, cp, start, (UINT8)(i - start), hot)) return FALSE;
    mark = FALSE;
  }
  return TRUE;
}
static float text_item_advance(const TextLayout *L, const GpFont *font, UINT32 cp) {
  if (cp == '\n' || cp == '\r' || cp == 0x200B) return 0.0f;
  if (cp == '\t') return L->em_x * 4.0f;
  const UINT16 glyph = text_map_glyph(font->face, cp);
  GpGlyphBox box;
  memset(&box, 0, sizeof(box));
  text_glyph_box(font->face, glyph, &box);
  return (float)box.advance * L->em_x / (float)font->info.units_per_em;
}
static float text_items_width(const TextLayout *L, const GpFont *font, INT start, INT end) {
  float w = 0.0f;
  for (INT i = start; i < end && i < L->item_count; ++i) w += text_item_advance(L, font, L->items[i].cp);
  return w;
}
static UINT16 text_ellipsis_glyph(const GpFont *font, UINT32 *cp_out) {
  UINT16 g = text_map_glyph(font->face, 0x2026);
  if (g) { if (cp_out) *cp_out = 0x2026; return g; }
  g = text_map_glyph(font->face, '.');
  if (cp_out) *cp_out = '.';
  return g;
}
static float text_ellipsis_advance(const TextLayout *L, const GpFont *font) {
  const UINT16 g = text_ellipsis_glyph(font, NULL);
  GpGlyphBox box;
  memset(&box, 0, sizeof(box));
  text_glyph_box(font->face, g, &box);
  return (float)box.advance * L->em_x / (float)font->info.units_per_em;
}
static BOOL text_item_break(UINT32 cp) { return cp == ' ' || cp == '-' || cp == '\t'; }
static void text_layout_trim_line(TextLayout *L, const GpFont *font, INT li, float limit, BOOL force) {
  TextLine *ln = &L->lines[li];
  const int mode = L->trimming;
  const float ell = (mode >= StringTrimmingEllipsisCharacter_) ? text_ellipsis_advance(L, font) : 0.0f;
  if (!force && ln->width <= limit) return;
  if (mode == StringTrimmingNone_) return;
  const INT orig_end = ln->end;
  ln->tail_start = ln->tail_end = -1;
  ln->ellipsis = 0;
  if (mode <= StringTrimmingWord_) {
    INT end = ln->start;
    float w = 0.0f;
    INT last_break = -1;
    for (INT i = ln->start; i < orig_end; ++i) {
      const float adv = text_item_advance(L, font, L->items[i].cp);
      if (w + adv > limit + 0.0001f) break;
      w += adv;
      ++end;
      if (text_item_break(L->items[i].cp)) last_break = end;
    }
    if (mode == StringTrimmingWord_ && end < orig_end && last_break > ln->start) {
      end = last_break;
      while (end > ln->start && L->items[end - 1].cp == ' ') --end;
    }
    ln->end = end;
    ln->width = text_items_width(L, font, ln->start, ln->end);
    return;
  }
  ln->ellipsis = 1;
  if (mode == StringTrimmingEllipsisPath_) {
    INT t = orig_end;
    INT sep = -1;
    for (INT i = ln->start; i < orig_end; ++i) if (L->items[i].cp == '/' || L->items[i].cp == '\\') sep = i;
    if (sep >= ln->start && sep < orig_end && text_items_width(L, font, sep, orig_end) + ell <= limit + 0.0001f) t = sep;
    INT p = ln->start;
    while (p < t) {
      if (text_items_width(L, font, ln->start, p) + ell + text_items_width(L, font, t - 1, orig_end) <= limit + 0.0001f) --t;
      else if (text_items_width(L, font, ln->start, p + 1) + ell + text_items_width(L, font, t, orig_end) <= limit + 0.0001f) ++p;
      else break;
    }
    ln->end = p;
    ln->tail_start = t;
    ln->tail_end = orig_end;
    ln->width = text_items_width(L, font, ln->start, p) + ell + text_items_width(L, font, t, orig_end);
    return;
  }
  INT end = ln->start;
  float w = 0.0f;
  INT last_break = -1;
  for (INT i = ln->start; i < orig_end; ++i) {
    const float adv = text_item_advance(L, font, L->items[i].cp);
    if (w + adv + ell > limit + 0.0001f) break;
    w += adv;
    ++end;
    if (text_item_break(L->items[i].cp)) last_break = end;
  }
  if (mode == StringTrimmingEllipsisWord_ && end < orig_end && last_break > ln->start) {
    end = last_break;
    while (end > ln->start && L->items[end - 1].cp == ' ') --end;
  }
  ln->end = end;
  ln->width = text_items_width(L, font, ln->start, end) + ell;
}
static BOOL text_cp_rtl(UINT32 cp) {
  return (cp >= 0x0590 && cp <= 0x08FF && !(cp >= 0x0700 && cp <= 0x074F)) ||
         (cp >= 0xFB1D && cp <= 0xFDFF) || (cp >= 0xFE70 && cp <= 0xFEFF) ||
         (cp >= 0x10800 && cp <= 0x10FFF);
}
static BOOL text_cp_ltr_strong(UINT32 cp) {
  return (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z') || (cp >= 0x00C0 && cp <= 0x02AF) ||
         (cp >= 0x0370 && cp <= 0x058F) || (cp >= 0x0900 && cp <= 0x1FFF) || (cp >= '0' && cp <= '9');
}
static UINT32 text_mirror_cp(UINT32 cp) {
  switch (cp) {
    case '(': return ')'; case ')': return '(';
    case '[': return ']'; case ']': return '[';
    case '{': return '}'; case '}': return '{';
    case '<': return '>'; case '>': return '<';
    default: return cp;
  }
}

static void text_em_for_graphics(const GpFont *font, GpGraphics *g, float *em_x, float *em_y) {
  const REAL dpi_x = g ? g->dpi_x : 96.0f, dpi_y = g ? g->dpi_y : 96.0f;
  float px_x = text_font_unit_px(font, dpi_x);
  float px_y = text_font_unit_px(font, dpi_y);
  const float pf_x = text_gfx_page_factor_x(g);
  const float pf_y = text_gfx_page_factor_y(g);
  const float ws_x = g ? text_gfx_world_scale_x(g) : 1.0f;
  const float ws_y = g ? text_gfx_world_scale_y(g) : 1.0f;
  if (pf_x != 0.0f) px_x /= pf_x;
  if (pf_y != 0.0f) px_y /= pf_y;
  *em_x = px_x * ws_x;
  *em_y = px_y * ws_y;
}

typedef struct TextFmtView {
  INT32 flags, align, line_align, trimming, hotkey;
} TextFmtView;
static TextFmtView text_fmt_view(const GpStringFormat *f) {
  TextFmtView v;
  if (!f) {
    text_generic_init();
    f = &g_generic_default;
  }
  v.flags = f->flags; v.align = f->align; v.line_align = f->line_align; v.trimming = f->trimming; v.hotkey = f->hotkey_prefix;
  return v;
}

typedef struct TextRun { INT start, end; BOOL rtl; } TextRun;

/* Build lines and glyph positions in page units. rect is in page coordinates. */
static BOOL text_layout_build(const GpFont *font, GpGraphics *g, const GpStringFormat *fmt, const WCHAR *text, INT len,
                              const GpRectF *rect, BOOL rect_valid, TextLayout *L) {
  memset(L, 0, sizeof(*L));
  const TextFmtView v = text_fmt_view(fmt);
  L->x_align = v.align; L->y_align = v.line_align; L->trimming = v.trimming; L->hotkey = v.hotkey;
  L->flags = v.flags;
  L->rtl = (v.flags & SFF_RIGHT_TO_LEFT) != 0;
  L->vertical = (v.flags & SFF_VERTICAL) != 0;
  text_em_for_graphics(font, g, &L->em_x, &L->em_y);
  L->line_ratio = text_font_line_ratio(font);
  L->line_height = L->em_y * L->line_ratio;
  L->ascent = L->em_y * text_font_ascent_ratio(font);
  L->descent = font->info.units_per_em ? L->em_y * (float)font->info.descent / (float)font->info.units_per_em : 0.0f;
  if (rect_valid) {
    L->origin_x = rect->X; L->origin_y = rect->Y;
    L->rect_w = rect->Width; L->rect_h = rect->Height;
    L->has_w = rect->Width > 0.0f;
    L->has_h = rect->Height > 0.0f;
  }
  if (len <= 0 || L->line_height <= 0.0f) return TRUE;
  if (!text_layout_build_items(L, text, len)) { text_layout_free(L); return FALSE; }
  if (L->item_count == 0) return TRUE;
  const float limit = L->vertical ? L->rect_h : L->rect_w;
  const BOOL limited = L->vertical ? L->has_h : L->has_w;
  const BOOL wrap = limited && !(v.flags & SFF_NO_WRAP);
  INT pos = 0;
  while (pos <= L->item_count) {
    INT para_end = pos;
    while (para_end < L->item_count && L->items[para_end].cp != '\n') ++para_end;
    if (para_end == pos) {
      if (!text_layout_add_line(L, pos, pos, 0.0f)) { text_layout_free(L); return FALSE; }
    } else if (wrap) {
      INT p = pos;
      while (p < para_end) {
        INT q = p;
        INT last_break = -1;
        float w = 0.0f;
        BOOL overflow = FALSE;
        while (q < para_end) {
          const float adv = text_item_advance(L, font, L->items[q].cp);
          if (w + adv > limit + 0.0001f) { overflow = TRUE; break; }
          w += adv;
          if (text_item_break(L->items[q].cp)) last_break = q + 1;
          ++q;
        }
        if (overflow && q < para_end) {
          if (last_break > p) q = last_break;
          else if (q == p) q = p + 1;
        }
        if (q <= p) q = p + 1;
        if (q > para_end) q = para_end;
        if (!text_layout_add_line(L, p, q, text_items_width(L, font, p, q))) { text_layout_free(L); return FALSE; }
        TextLine *ln = &L->lines[L->line_count - 1];
        if (ln->width > limit + 0.0001f && L->trimming != StringTrimmingNone_) text_layout_trim_line(L, font, L->line_count - 1, limit, FALSE);
        p = q;
        while (p < para_end && L->items[p].cp == ' ') ++p;
      }
    } else {
      float w = text_items_width(L, font, pos, para_end);
      if (!text_layout_add_line(L, pos, para_end, w)) { text_layout_free(L); return FALSE; }
      if (limited && w > limit && L->trimming != StringTrimmingNone_) text_layout_trim_line(L, font, L->line_count - 1, limit, FALSE);
    }
    if (para_end >= L->item_count) break;
    pos = para_end + 1;
  }
  /* limit the number of lines or columns and show an ellipsis if requested */
  BOOL dropped = FALSE;
  if (L->line_height > 0.0f) {
    if (!L->vertical && L->has_h) {
      INT max_lines = (INT)gp_floorf(L->rect_h / L->line_height);
      if (max_lines < 0) max_lines = 0;
      if (L->line_count > max_lines) { L->line_count = max_lines; dropped = TRUE; }
    } else if (L->vertical && L->has_w) {
      INT max_cols = (INT)gp_floorf(L->rect_w / L->line_height);
      if (max_cols < 0) max_cols = 0;
      if (L->line_count > max_cols) { L->line_count = max_cols; dropped = TRUE; }
    }
  }
  if (dropped && L->trimming >= StringTrimmingEllipsisCharacter_ && L->line_count > 0) {
    const float force_limit = L->vertical ? (L->has_h ? L->rect_h : 1.0e30f) : (L->has_w ? L->rect_w : 1.0e30f);
    text_layout_trim_line(L, font, L->line_count - 1, force_limit, TRUE);
  }
  /* bounds and glyph positions */
  float max_line = 0.0f;
  for (int li = 0; li < L->line_count; ++li) if (L->lines[li].width > max_line) max_line = L->lines[li].width;
  L->max_width = max_line;
  const float total_cross = (float)L->line_count * L->line_height;
  if (!L->vertical) { L->bounds_w = max_line; L->bounds_h = total_cross; }
  else { L->bounds_w = total_cross; L->bounds_h = max_line; }
  float block_dy = 0.0f;
  if (!L->vertical && L->has_h && L->line_count > 0) {
    if (v.line_align == StringAlignmentCenter_) block_dy = (L->rect_h - total_cross) * 0.5f;
    else if (v.line_align == StringAlignmentFar_) block_dy = L->rect_h - total_cross;
  }
  float block_dx = 0.0f;
  if (L->vertical && L->has_w && L->line_count > 0) {
    if (v.line_align == StringAlignmentCenter_) block_dx = (L->rect_w - total_cross) * 0.5f;
    else if (v.line_align == StringAlignmentFar_) block_dx = L->rtl ? 0.0f : (L->rect_w - total_cross);
    else block_dx = L->rtl ? (L->rect_w - total_cross) : 0.0f;
  }
  UINT32 ell_cp = 0;
  if (!text_ellipsis_glyph(font, &ell_cp) || !ell_cp) ell_cp = '.';
  const float ell_adv = text_ellipsis_advance(L, font);
  const int cap = L->item_count + 2;
  INT *order = mem_alloc((size_t)cap * sizeof(INT));
  INT *order2 = mem_alloc((size_t)cap * sizeof(INT));
  TextRun *runs = mem_alloc((size_t)cap * sizeof(TextRun));
  if (!order || !order2 || !runs) {
    if (order) mem_free(order); if (order2) mem_free(order2); if (runs) mem_free(runs);
    text_layout_free(L); return FALSE;
  }
  const BOOL underline_font = (font->style & FontStyleUnderline_) != 0;
  const BOOL strike_font = (font->style & FontStyleStrikeout_) != 0;
  for (int li = 0; li < L->line_count; ++li) {
    TextLine *ln = &L->lines[li];
    INT n = 0;
    for (INT i = ln->start; i < ln->end; ++i) order[n++] = i;
    if (ln->ellipsis) order[n++] = -2;
    if (ln->tail_start >= 0) for (INT i = ln->tail_start; i < ln->tail_end; ++i) order[n++] = i;
    if (!L->vertical && n > 0) {
      INT run_n = 0, at = 0;
      while (at < n) {
        const INT e0 = order[at];
        const UINT32 cp0 = e0 == -2 ? ell_cp : L->items[e0].cp;
        const BOOL dir = L->rtl ? !text_cp_ltr_strong(cp0) : text_cp_rtl(cp0);
        INT end = at + 1;
        while (end < n) {
          const INT e1 = order[end];
          const UINT32 cp1 = e1 == -2 ? ell_cp : L->items[e1].cp;
          const BOOL d1 = L->rtl ? !text_cp_ltr_strong(cp1) : text_cp_rtl(cp1);
          if (d1 != dir) break;
          ++end;
        }
        runs[run_n].start = at; runs[run_n].end = end; runs[run_n].rtl = dir; ++run_n;
        at = end;
      }
      INT out = 0;
      if (L->rtl) {
        for (INT r = run_n - 1; r >= 0; --r) {
          if (runs[r].rtl) for (INT i = runs[r].end - 1; i >= runs[r].start; --i) order2[out++] = order[i];
          else for (INT i = runs[r].start; i < runs[r].end; ++i) order2[out++] = order[i];
        }
      } else {
        for (INT r = 0; r < run_n; ++r) {
          if (runs[r].rtl) for (INT i = runs[r].end - 1; i >= runs[r].start; --i) order2[out++] = order[i];
          else for (INT i = runs[r].start; i < runs[r].end; ++i) order2[out++] = order[i];
        }
      }
      for (INT i = 0; i < n; ++i) order[i] = order2[i];
    }
    if (!L->vertical) {
      INT align = v.align;
      if (L->rtl) align = align == StringAlignmentNear_ ? StringAlignmentFar_ : (align == StringAlignmentFar_ ? StringAlignmentNear_ : align);
      float dx = 0.0f;
      if (L->has_w) {
        if (align == StringAlignmentCenter_) dx = (L->rect_w - ln->width) * 0.5f;
        else if (align == StringAlignmentFar_) dx = L->rect_w - ln->width;
      }
      const float base_y = L->origin_y + block_dy + (float)li * L->line_height + L->ascent;
      const float line_x = L->origin_x + dx;
      float pen = line_x;
      for (INT k = 0; k < n; ++k) {
        const INT ei = order[k];
        UINT32 cp = ei == -2 ? ell_cp : L->items[ei].cp;
        const INT idx = ei == -2 ? -1 : L->items[ei].index;
        const UINT8 hot = ei == -2 ? 0 : L->items[ei].hotkey;
        if (L->rtl && !text_cp_ltr_strong(cp)) cp = text_mirror_cp(cp);
        if (cp == '\t') {
          const float tab = L->em_x * 4.0f;
          const float rel = pen - line_x;
          pen += tab - (rel - gp_floorf(rel / tab) * tab);
          continue;
        }
        const UINT16 glyph = text_map_glyph(font->face, cp);
        float adv;
        if (ei == -2) adv = ell_adv;
        else {
          GpGlyphBox box; memset(&box, 0, sizeof(box)); text_glyph_box(font->face, glyph, &box);
          adv = (float)box.advance * L->em_x / (float)font->info.units_per_em;
        }
        if (!text_layout_add_glyph(L, glyph, pen, base_y, adv, idx, (UINT8)(hot || underline_font), (UINT8)strike_font)) {
          mem_free(order); mem_free(order2); mem_free(runs); text_layout_free(L); return FALSE;
        }
        pen += adv;
      }
    } else {
      const float col_x = L->origin_x + block_dx + (L->rtl ? (float)(L->line_count - 1 - li) : (float)li) * L->line_height;
      float dy = 0.0f;
      if (L->has_h) {
        if (v.align == StringAlignmentCenter_) dy = (L->rect_h - ln->width) * 0.5f;
        else if (v.align == StringAlignmentFar_) dy = L->rect_h - ln->width;
      }
      const float base_x = col_x + L->descent;
      const float start_y = L->origin_y + dy;
      float pen_y = start_y;
      for (INT k = 0; k < n; ++k) {
        const INT ei = order[k];
        const UINT32 cp = ei == -2 ? ell_cp : L->items[ei].cp;
        const INT idx = ei == -2 ? -1 : L->items[ei].index;
        const UINT8 hot = ei == -2 ? 0 : L->items[ei].hotkey;
        if (cp == '\t') {
          const float tab = L->em_x * 4.0f;
          const float rel = pen_y - start_y;
          pen_y += tab - (rel - gp_floorf(rel / tab) * tab);
          continue;
        }
        const UINT16 glyph = text_map_glyph(font->face, cp);
        float adv;
        if (ei == -2) adv = ell_adv;
        else {
          GpGlyphBox box; memset(&box, 0, sizeof(box)); text_glyph_box(font->face, glyph, &box);
          adv = (float)box.advance * L->em_x / (float)font->info.units_per_em;
        }
        if (!text_layout_add_glyph(L, glyph, base_x, pen_y, adv, idx, (UINT8)(hot || underline_font), (UINT8)strike_font)) {
          mem_free(order); mem_free(order2); mem_free(runs); text_layout_free(L); return FALSE;
        }
        pen_y += adv;
      }
    }
  }
  mem_free(order); mem_free(order2); mem_free(runs);
  INT fitted = 0;
  for (int li = 0; li < L->line_count; ++li) {
    TextLine *ln = &L->lines[li];
    for (INT i = ln->start; i < ln->end; ++i) fitted += L->items[i].units;
    if (ln->tail_start >= 0) for (INT i = ln->tail_start; i < ln->tail_end; ++i) fitted += L->items[i].units;
    if (li + 1 < L->line_count && ln->end < L->item_count && L->items[ln->end].cp == '\n') fitted += L->items[ln->end].units;
  }
  if (fitted > len) fitted = len;
  L->chars_fitted = fitted;
  L->lines_filled = L->line_count;
  return TRUE;
}

/* Convert a rectangle in world coordinates to page coordinates (translation and scale). */
static GpRectF text_rect_world_to_page(GpGraphics *g, const GpRectF *r) {
  GpRectF p;
  float x, y;
  mat_apply(&g->world, r->X, r->Y, &x, &y);
  p.X = x; p.Y = y;
  p.Width = r->Width * text_gfx_world_scale_x(g);
  p.Height = r->Height * text_gfx_world_scale_y(g);
  return p;
}

static GpStatus text_brush_color(GpBrush *brush, ARGB *color) {
  if (!brush) return GP_INVALID_PARAMETER;
  if (brush->type != BrushTypeSolidColor) return GP_NOT_IMPLEMENTED;
  *color = brush->color;
  return GP_OK;
}

static void text_target_blend_rgb(Target *t, INT32 x, INT32 y, ARGB src, UINT32 cr, UINT32 cg, UINT32 cb) {
  if (!t->active) return;
  if (x < t->bx || x >= t->bx + t->bw || y < t->by || y >= t->by + t->bh) return;
  UINT32 *p = &t->pixels[(size_t)(y - t->by) * (size_t)t->bw + (size_t)(x - t->bx)];
  const UINT32 srcA = (src >> 24) & 255u, sr = (src >> 16) & 255u, sg = (src >> 8) & 255u, sb = src & 255u;
  const UINT32 car = (srcA * cr + 127u) / 255u, cag = (srcA * cg + 127u) / 255u, cab = (srcA * cb + 127u) / 255u;
  if (t->g->compositing_mode == CompositingModeSourceCopy) {
    const UINT32 a = car > cag ? (car > cab ? car : cab) : (cag > cab ? cag : cab);
    *p = a ? ((a << 24) | (sr << 16) | (sg << 8) | sb) : 0;
    return;
  }
  const UINT32 d = *p, da = d >> 24, dr = (d >> 16) & 255u, dg = (d >> 8) & 255u, db = d & 255u;
  const UINT32 invr = 255u - car, invg = 255u - cag, invb = 255u - cab;
  const UINT32 ar = car + (da * invr + 127u) / 255u, ag = cag + (da * invg + 127u) / 255u, ab = cab + (da * invb + 127u) / 255u;
  UINT32 outa = ar > ag ? (ar > ab ? ar : ab) : (ag > ab ? ag : ab);
  if (!outa) { *p = 0; return; }
  UINT32 r = (sr * car + dr * da * invr / 255u + 127u) / (ar ? ar : 1);
  UINT32 g = (sg * cag + dg * da * invg / 255u + 127u) / (ag ? ag : 1);
  UINT32 b = (sb * cab + db * da * invb / 255u + 127u) / (ab ? ab : 1);
  if (r > 255u) r = 255u;
  if (g > 255u) g = 255u;
  if (b > 255u) b = 255u;
  *p = (outa << 24) | (r << 16) | (g << 8) | b;
}

/* Rasterise one glyph at device baseline (dx,dy) and composite it using the graphics text rendering hint. */
static void text_draw_glyph_device(GpGraphics *g, const GpFont *font, UINT16 glyph, float dx, float dy, float px_em, ARGB color, INT32 hint, BOOL vertical) {
  if (px_em <= 0.0f) return;
  INT32 mode = hint;
  if (mode == TextHintSystemDefault_) mode = TextHintAntiAliasGridFit_;
  const BOOL mono = mode == TextHintSingleBitPerPixelGridFit_ || mode == TextHintSingleBitPerPixel_;
  const BOOL cleartype = mode == TextHintClearTypeGridFit_;
  const BOOL gridfit = mode == TextHintSingleBitPerPixelGridFit_ || mode == TextHintAntiAliasGridFit_ || mode == TextHintClearTypeGridFit_;
  if (gridfit) {
    px_em = gp_floorf(px_em + 0.5f);
    if (px_em < 1.0f) px_em = 1.0f;
    dy = gp_floorf(dy + 0.5f);
    if (mode == TextHintSingleBitPerPixelGridFit_) dx = gp_floorf(dx + 0.5f);
  }
  INT32 size26 = (INT32)(px_em * 64.0f + 0.5f);
  if (size26 <= 0) return;
  if (size26 > 700 * 64) size26 = 700 * 64;
  const INT32 ix = (INT32)gp_floorf(dx);
  const float frac = dx - (float)ix;
  const UINT32 sub = (UINT32)gp_floorf(frac * 4.0f) & 3u;
  BYTE *pixels = NULL;
  INT32 left = 0, top = 0;
  UINT32 w = 0, h = 0;
  if (!text_rasterize(font->face, glyph, sub, size26, &pixels, &left, &top, &w, &h)) return;
  if (!pixels || w == 0 || h == 0) { if (pixels) mem_free(pixels); return; }
  const INT32 base_x = (INT32)gp_floorf(dx + 0.5f), base_y = (INT32)gp_floorf(dy + 0.5f);
  const INT32 x0 = vertical ? base_x + top - (INT32)h : ix + left;
  const INT32 y0 = vertical ? base_y + left : (INT32)(dy + 0.5f) - top;
  const INT32 bw = vertical ? (INT32)h : (INT32)w;
  const INT32 bh = vertical ? (INT32)w : (INT32)h;
  Target t;
  GpStatus st = target_begin(&t, g, x0, y0, x0 + bw, y0 + bh);
  if (st == GP_OK && t.active) {
    for (UINT32 row = 0; row < h; ++row) {
      for (UINT32 col = 0; col < w; ++col) {
        UINT32 cov = pixels[(size_t)row * w + col];
        if (mono) cov = cov >= 128u ? 255u : 0u;
        if (!cov && !cleartype) continue;
        UINT32 cr = cov, cg = cov, cb = cov;
        if (cleartype) {
          const UINT32 lc = col > 0 ? pixels[(size_t)row * w + col - 1] : 0u;
          const UINT32 rc = col + 1 < w ? pixels[(size_t)row * w + col + 1] : 0u;
          cr = (2u * cov + lc) / 3u; cg = cov; cb = (2u * cov + rc) / 3u;
          if (!cr && !cg && !cb) continue;
        }
        const INT32 px = vertical ? base_x + top - (INT32)row - 1 : x0 + (INT32)col;
        const INT32 py = vertical ? base_y + left + (INT32)col : y0 + (INT32)row;
        if (!gfx_pixel_visible(g, px, py)) continue;
        if (cleartype) text_target_blend_rgb(&t, px, py, color, cr, cg, cb);
        else target_blend(&t, px, py, color, cov);
      }
    }
    target_finish(&t);
  }
  mem_free(pixels);
}

static void text_draw_glyph_page(GpGraphics *g, const GpFont *font, UINT16 glyph, float gx, float gy, float em_page_y, ARGB color, INT32 hint, BOOL vertical) {
  GpMatrix page;
  graphics_page_matrix(g, &page);
  float dx, dy;
  mat_apply(&page, gx, gy, &dx, &dy);
  const float pf = text_gfx_page_factor_y(g);
  text_draw_glyph_device(g, font, glyph, dx, dy, em_page_y * pf, color, hint, vertical);
}

static void text_fill_page_rect(GpGraphics *g, float x0, float y0, float x1, float y1, ARGB color) {
  GpMatrix page;
  graphics_page_matrix(g, &page);
  float ax, ay, bx, by;
  mat_apply(&page, x0, y0, &ax, &ay);
  mat_apply(&page, x1, y1, &bx, &by);
  if (ax > bx) { const float t = ax; ax = bx; bx = t; }
  if (ay > by) { const float t = ay; ay = by; by = t; }
  const INT32 ix0 = (INT32)gp_floorf(ax), iy0 = (INT32)gp_floorf(ay);
  const INT32 ix1 = (INT32)gp_ceilf(bx), iy1 = (INT32)gp_ceilf(by);
  if (ix1 <= ix0 || iy1 <= iy0) return;
  Target t;
  if (target_begin(&t, g, ix0, iy0, ix1, iy1) != GP_OK || !t.active) return;
  for (INT32 py = iy0; py < iy1; ++py)
    for (INT32 px = ix0; px < ix1; ++px)
      if (gfx_pixel_visible(g, px, py)) target_blend(&t, px, py, color, 255u);
  target_finish(&t);
}

static void text_draw_glyph_decor(GpGraphics *g, const TextLayout *L, const TextGlyphPos *gl, ARGB color, BOOL strike) {
  float thick = L->em_y / 16.0f;
  if (thick < 1.0f) thick = 1.0f;
  if (!L->vertical) {
    const float y = strike ? gl->y - L->em_y * 0.3f : gl->y + L->descent * 0.5f;
    text_fill_page_rect(g, gl->x, y, gl->x + gl->advance, y + thick, color);
  } else {
    const float x = strike ? gl->x + L->em_y * 0.3f : gl->x - L->descent * 0.5f;
    text_fill_page_rect(g, x, gl->y, x + thick, gl->y + gl->advance, color);
  }
}

EXPORT GpStatus WINAPI GdipMeasureString(GpGraphics *graphics, const WCHAR *text, INT length, const GpFont *font,
                                         const GpRectF *rect, const GpStringFormat *format, GpRectF *bounds,
                                         INT *codepointsfitted, INT *linesfilled) {
  if (!graphics || graphics->kind != 2 || !text || !font || font->kind != 5 || !rect || !bounds) return GP_INVALID_PARAMETER;
  GpStatus st = check_initialized(); if (st != GP_OK) return st;
  if (format && format->kind != 6) return GP_INVALID_PARAMETER;
  if (length < 0) length = (INT)tw_len(text);
  if (length < 0) return GP_INVALID_PARAMETER;
  GpRectF page_rect = text_rect_world_to_page(graphics, rect);
  TextLayout L;
  if (!text_layout_build(font, graphics, format, text, length, &page_rect, TRUE, &L)) return GP_OUT_OF_MEMORY;
  bounds->X = L.origin_x;
  bounds->Y = L.origin_y;
  bounds->Width = L.bounds_w;
  bounds->Height = L.bounds_h;
  if (codepointsfitted) *codepointsfitted = L.chars_fitted;
  if (linesfilled) *linesfilled = L.lines_filled;
  text_layout_free(&L);
  return GP_OK;
}

EXPORT GpStatus WINAPI GdipDrawString(GpGraphics *graphics, const WCHAR *text, INT length, const GpFont *font,
                                      const GpRectF *rect, const GpStringFormat *format, const GpBrush *brush) {
  if (!graphics || graphics->kind != 2 || !text || !font || font->kind != 5 || !rect || !brush) return GP_INVALID_PARAMETER;
  GpStatus st = check_initialized(); if (st != GP_OK) return st;
  if (format && format->kind != 6) return GP_INVALID_PARAMETER;
  ARGB color;
  st = text_brush_color((GpBrush *)brush, &color);
  if (st != GP_OK) return st;
  if (length < 0) length = (INT)tw_len(text);
  if (length <= 0) return GP_OK;
  GpRectF page_rect = text_rect_world_to_page(graphics, rect);
  TextLayout L;
  if (!text_layout_build(font, graphics, format, text, length, &page_rect, TRUE, &L)) return GP_OUT_OF_MEMORY;
  const INT32 hint = graphics->text_rendering_hint;
  for (int i = 0; i < L.glyph_count; ++i) {
    text_draw_glyph_page(graphics, font, L.glyphs[i].glyph, L.glyphs[i].x, L.glyphs[i].y, L.em_y, color, hint, L.vertical);
    if (L.glyphs[i].underline) text_draw_glyph_decor(graphics, &L, &L.glyphs[i], color, FALSE);
    if (L.glyphs[i].strikeout) text_draw_glyph_decor(graphics, &L, &L.glyphs[i], color, TRUE);
  }
  text_layout_free(&L);
  return GP_OK;
}

EXPORT GpStatus WINAPI GdipMeasureCharacterRanges(GpGraphics *graphics, const WCHAR *text, INT length, const GpFont *font,
                                                  const GpRectF *rect, const GpStringFormat *format, INT region_count, GpRegion **regions) {
  if (!graphics || graphics->kind != 2 || !text || !font || font->kind != 5 || !rect || !format || !regions) return GP_INVALID_PARAMETER;
  GpStatus st = check_initialized(); if (st != GP_OK) return st;
  if (format->kind != 6 || region_count < 0) return GP_INVALID_PARAMETER;
  if (format->range_count == 0) return GP_OK;
  if (region_count != format->range_count) return GP_INVALID_PARAMETER;
  for (INT i = 0; i < region_count; ++i) if (!regions[i] || regions[i]->kind < 0) return GP_INVALID_PARAMETER;
  if (length < 0) length = (INT)tw_len(text);
  GpRectF page_rect = text_rect_world_to_page(graphics, rect);
  TextLayout L;
  if (!text_layout_build(font, graphics, format, text, length, &page_rect, TRUE, &L)) return GP_OUT_OF_MEMORY;
  const CharacterRange *ranges = (const CharacterRange *)format->ranges;
  for (INT r = 0; r < format->range_count; ++r) {
    const INT first = ranges[r].First, last = ranges[r].First + ranges[r].Length;
    float x0 = 1.0e30f, y0 = 1.0e30f, x1 = -1.0e30f, y1 = -1.0e30f;
    BOOL any = FALSE;
    float ref_x = 0.0f;
    for (int i = 0; i < L.glyph_count; ++i) {
      const INT idx = L.glyphs[i].index;
      if (idx < first || idx >= last) continue;
      float gx = L.glyphs[i].x, gy = L.glyphs[i].y;
      if (!any) ref_x = gx;
      const float adv = L.glyphs[i].advance;
      if (!L.vertical) {
        if (gx < x0) x0 = gx;
        if (gx + adv > x1) x1 = gx + adv;
        if (gy - L.ascent < y0) y0 = gy - L.ascent;
        if (gy + L.em_y - L.ascent > y1) y1 = gy + L.em_y - L.ascent;
      } else {
        if (gx - L.descent < x0) x0 = gx - L.descent;
        if (gx + L.ascent > x1) x1 = gx + L.ascent;
        if (gy < y0) y0 = gy;
        if (gy + adv > y1) y1 = gy + adv;
      }
      any = TRUE;
    }
    (void)ref_x;
    if (any) {
      GpRectF rr; rr.X = x0; rr.Y = y0; rr.Width = x1 - x0; rr.Height = y1 - y0;
      GdipSetEmpty(regions[r]);
      GdipCombineRegionRect(regions[r], &rr, CombineModeUnion);
    } else {
      GdipSetEmpty(regions[r]);
    }
  }
  text_layout_free(&L);
  return GP_OK;
}

/* ---- text outlines into a GpPath (GdipAddPathString/I) ---- */
static UINT32 text_le32(const BYTE *p) {
  return (UINT32)p[0] | ((UINT32)p[1] << 8) | ((UINT32)p[2] << 16) | ((UINT32)p[3] << 24);
}
static void text_path_close_last(GpPath *path) {
  if (path->count > 0) path->types[path->count - 1] |= PathPointTypeCloseSubpath;
}
static BOOL text_path_quad(GpPath *path, float x0, float y0, float cx, float cy, float x1, float y1) {
  const float c1x = x0 + (cx - x0) * 0.6666667f, c1y = y0 + (cy - y0) * 0.6666667f;
  const float c2x = x1 + (cx - x1) * 0.6666667f, c2y = y1 + (cy - y1) * 0.6666667f;
  if (!path_push(path, PathPointTypeBezier, c1x, c1y)) return FALSE;
  if (!path_push(path, PathPointTypeBezier, c2x, c2y)) return FALSE;
  if (!path_push(path, PathPointTypeBezier, x1, y1)) return FALSE;
  return TRUE;
}
static BOOL text_add_outline_glyph(GpPath *path, UINT32 face, UINT16 glyph, float scale, float base_x, float base_y, BOOL vertical) {
  GpFontRequest r;
  const NTSTATUS query = text_font_call(T_OP_OUTLINE, face, glyph, 0, 0, NULL, NULL, 0, &r);
  if (query != 0 && query != (NTSTATUS)0xC0000023) return TRUE;
  const UINT32 total = r.r0;
  if (total < 8 || total > 16u * 1024u * 1024u) return TRUE;
  BYTE *buf = mem_alloc(total);
  if (!buf) return FALSE;
  if (text_font_call(T_OP_OUTLINE, face, glyph, 0, 0, NULL, buf, total, NULL) != 0) { mem_free(buf); return TRUE; }
  const UINT32 contours = text_le32(buf), points = text_le32(buf + 4);
  if (contours > 65535u || points > 65535u || 8u + contours * 4u + points * 12u > total) { mem_free(buf); return TRUE; }
  const BYTE *ends = buf + 8, *pts = ends + contours * 4u;
  UINT32 start = 0;
  for (UINT32 c = 0; c < contours; ++c) {
    const UINT32 end = text_le32(ends + c * 4u);
    if (end > points || end <= start) { start = end <= points ? end : start; continue; }
    const UINT32 n = end - start;
    #define OPX(i) ((float)(INT32)text_le32(pts + (start + (i)) * 12u) * scale)
    #define OPY(i) ((float)(INT32)text_le32(pts + (start + (i)) * 12u + 4u) * scale)
    #define OX(i) (vertical ? base_x + OPY(i) : base_x + OPX(i))
    #define OY(i) (vertical ? base_y + OPX(i) : base_y - OPY(i))
    #define OON(i) (text_le32(pts + (start + (i)) * 12u + 8u) != 0)
    UINT32 first = 0, last = n - 1;
    float start_x, start_y;
    UINT32 begin_i, end_i, step;
    if (OON(0)) { start_x = OX(0); start_y = OY(0); begin_i = 1; end_i = n; step = 1; }
    else if (OON(n - 1)) { start_x = OX(n - 1); start_y = OY(n - 1); begin_i = 0; end_i = n - 1; step = 1; }
    else { start_x = (OX(0) + OX(n - 1)) * 0.5f; start_y = (OY(0) + OY(n - 1)) * 0.5f; begin_i = 0; end_i = n; step = 1; }
    (void)first; (void)last; (void)step;
    if (!path_push(path, PathPointTypeStart, start_x, start_y)) { mem_free(buf); return FALSE; }
    BOOL have_ctrl = FALSE;
    float ctrl_x = 0.0f, ctrl_y = 0.0f, cur_x = start_x, cur_y = start_y;
    for (UINT32 i = begin_i; i < end_i; ++i) {
      const float px = OX(i), py = OY(i);
      if (OON(i)) {
        if (have_ctrl) {
          if (!text_path_quad(path, cur_x, cur_y, ctrl_x, ctrl_y, px, py)) { mem_free(buf); return FALSE; }
          have_ctrl = FALSE;
        } else if (px != cur_x || py != cur_y) {
          if (!path_push(path, PathPointTypeLine, px, py)) { mem_free(buf); return FALSE; }
        }
        cur_x = px; cur_y = py;
      } else {
        if (have_ctrl) {
          const float mx = (ctrl_x + px) * 0.5f, my = (ctrl_y + py) * 0.5f;
          if (!text_path_quad(path, cur_x, cur_y, ctrl_x, ctrl_y, mx, my)) { mem_free(buf); return FALSE; }
          cur_x = mx; cur_y = my;
        }
        ctrl_x = px; ctrl_y = py;
        have_ctrl = TRUE;
      }
    }
    if (have_ctrl) {
      if (!text_path_quad(path, cur_x, cur_y, ctrl_x, ctrl_y, start_x, start_y)) { mem_free(buf); return FALSE; }
      text_path_close_last(path);
    } else if (cur_x != start_x || cur_y != start_y) {
      if (!path_push(path, PathPointTypeLine, start_x, start_y)) { mem_free(buf); return FALSE; }
      text_path_close_last(path);
    } else {
      text_path_close_last(path);
    }
    #undef OPX
    #undef OPY
    #undef OX
    #undef OY
    #undef OON
    start = end;
  }
  mem_free(buf);
  return TRUE;
}
static GpStatus text_add_path_string(GpPath *path, const WCHAR *text, INT length, const GpFontFamily *family, INT style,
                                     REAL em_size, const GpRect *layout_i, const GpRectF *layout_f, const GpStringFormat *format) {
  if (!path || path->kind != 3 || !text || !family || family->kind != 4 || !(em_size > 0.0f)) return GP_INVALID_PARAMETER;
  if (style < 0 || style > 15) return GP_INVALID_PARAMETER;
  if (format && format->kind != 6) return GP_INVALID_PARAMETER;
  const int idx = text_style_face_index(style);
  INT32 face = family->face[idx] >= 0 ? family->face[idx] : -1;
  if (face < 0) return GP_FONT_STYLE_NOT_FOUND;
  GpFont font;
  memset(&font, 0, sizeof(font));
  font.kind = 5;
  font.family = (GpFontFamily *)family;
  font.size = em_size;
  font.style = style;
  font.unit = UnitWorld;
  font.face = (UINT32)face;
  if (!text_face_info_get(font.face, &font.info) || font.info.units_per_em == 0) return GP_FONT_STYLE_NOT_FOUND;
  GpRectF page_rect;
  if (layout_f) page_rect = *layout_f;
  else if (layout_i) {
    page_rect.X = (REAL)layout_i->X; page_rect.Y = (REAL)layout_i->Y;
    page_rect.Width = (REAL)layout_i->Width; page_rect.Height = (REAL)layout_i->Height;
  } else page_rect = (GpRectF){ 0, 0, 0, 0 };
  if (length < 0) length = (INT)tw_len(text);
  TextLayout L;
  if (!text_layout_build(&font, NULL, format, text, length, &page_rect, layout_f != NULL || layout_i != NULL, &L)) return GP_OUT_OF_MEMORY;
  const float scale = L.em_x / (float)font.info.units_per_em;
  GpStatus st = GP_OK;
  for (int i = 0; i < L.glyph_count; ++i) {
    if (!text_add_outline_glyph(path, font.face, L.glyphs[i].glyph, scale, L.glyphs[i].x, L.glyphs[i].y, L.vertical)) { st = GP_OUT_OF_MEMORY; break; }
  }
  text_layout_free(&L);
  return st;
}
EXPORT GpStatus WINAPI GdipAddPathString(GpPath *path, const WCHAR *text, INT length, const GpFontFamily *family, INT style,
                                         REAL em_size, const GpRectF *layout_rect, const GpStringFormat *format) {
  GpStatus st = check_initialized(); if (st != GP_OK) return st;
  return text_add_path_string(path, text, length, family, style, em_size, NULL, layout_rect, format);
}
EXPORT GpStatus WINAPI GdipAddPathStringI(GpPath *path, const WCHAR *text, INT length, const GpFontFamily *family, INT style,
                                          REAL em_size, const GpRect *layout_rect, const GpStringFormat *format) {
  GpStatus st = check_initialized(); if (st != GP_OK) return st;
  return text_add_path_string(path, text, length, family, style, em_size, layout_rect, NULL, format);
}

/* ---- driver strings ---- */
EXPORT GpStatus WINAPI GdipDrawDriverString(GpGraphics *graphics, const UINT16 *text, INT count, const GpFont *font,
                                            const GpBrush *brush, const GpPointF *positions, INT flags, const GpMatrix *matrix) {
  if (!graphics || graphics->kind != 2 || !text || !font || font->kind != 5 || !brush || !positions) return GP_INVALID_PARAMETER;
  GpStatus st = check_initialized(); if (st != GP_OK) return st;
  ARGB color;
  st = text_brush_color((GpBrush *)brush, &color);
  if (st != GP_OK) return st;
  (void)matrix;
  if (count <= 0) return GP_OK;
  const float px_em = text_font_unit_px(font, graphics->dpi_y);
  for (INT i = 0; i < count; ++i) {
    UINT16 glyph;
    if (flags & 1) glyph = text_map_glyph(font->face, text[i]);
    else glyph = text[i];
    float px, py;
    mat_apply(&graphics->world, positions[i].X, positions[i].Y, &px, &py);
    GpMatrix page; graphics_page_matrix(graphics, &page);
    float dx, dy;
    mat_apply(&page, px, py, &dx, &dy);
    const BOOL vertical = (flags & 2) != 0;
    text_draw_glyph_device(graphics, font, glyph, dx, dy, px_em * text_gfx_world_scale_y(graphics), color, graphics->text_rendering_hint, vertical);
  }
  (void)matrix;
  return GP_OK;
}

EXPORT GpStatus WINAPI GdipMeasureDriverString(GpGraphics *graphics, const UINT16 *text, INT count, const GpFont *font,
                                               const GpPointF *positions, INT flags, const GpMatrix *matrix, GpRectF *bounds) {
  if (!graphics || graphics->kind != 2 || !text || !font || font->kind != 5 || !positions || !bounds) return GP_INVALID_PARAMETER;
  if (count < 0) return GP_INVALID_PARAMETER;
  (void)flags;
  if (count == 0) { bounds->X = bounds->Y = bounds->Width = bounds->Height = 0.0f; return GP_OK; }
  float em = text_font_unit_px(font, 72.0f);       /* font size in points-ish world units (as LOGFONT/World) */
  /* Driver positions and bounds are in world units based on the font's unit. */
  em = font->size;
  const float em_x = em, em_y = em;
  const float ascent = em_y * text_font_ascent_ratio(font);
  const float descent = em_y * ((float)font->info.descent / (float)font->info.units_per_em);
  float minx = 1.0e30f, miny = 1.0e30f, maxx = -1.0e30f, maxy = -1.0e30f;
  float penx = 0.0f, peny = 0.0f;
  BOOL vertical = (flags & 2) != 0;
  for (INT i = 0; i < count; ++i) {
    UINT16 glyph;
    if (flags & 1) glyph = text_map_glyph(font->face, text[i]);
    else glyph = text[i];
    GpGlyphBox box;
    memset(&box, 0, sizeof(box));
    text_glyph_box(font->face, glyph, &box);
    const float adv = (float)box.advance * em_x / (float)font->info.units_per_em;
    if (flags & 4) {
      if (vertical) { /* vertical realized advance uses the line height sideways */ peny += em_y * text_font_line_ratio(font); }
      else penx += adv;
    }
    float px, py;
    if (flags & 4) { px = positions[i].X + (vertical ? 0.0f : (penx - adv)); py = positions[i].Y + (vertical ? (peny - em_y * text_font_line_ratio(font)) : 0.0f); }
    else { px = positions[i].X; py = positions[i].Y; }
    if (matrix) { float tx, ty; mat_apply(matrix, px, py, &tx, &ty); px = tx; py = ty; }
    if (vertical) {
      /* for vertical text the glyph box is rotated: width is the line height, height is the advance */
      const float w = em_y * text_font_line_ratio(font);
      if (px - ascent < minx) minx = px - ascent;
      if (px - ascent + w > maxx) maxx = px - ascent + w;
      if (py < miny) miny = py;
      if (py + adv > maxy) maxy = py + adv;
    } else {
      if (px < minx) minx = px;
      if (px + adv > maxx) maxx = px + adv;
      if (py - ascent < miny) miny = py - ascent;
      if (py + descent > maxy) maxy = py + descent;
    }
    if (!(flags & 4)) { /* positions are explicit, no advance accumulation needed */ }
  }
  bounds->X = minx; bounds->Y = miny;
  bounds->Width = maxx - minx; bounds->Height = maxy - miny;
  return GP_OK;
}

/* ---- text rendering hint on GpGraphics ---- */
EXPORT GpStatus WINAPI GdipSetTextRenderingHint(GpGraphics *graphics, INT hint) {
  if (!graphics || graphics->kind != 2) return GP_INVALID_PARAMETER;
  if (hint < 0 || hint > 5) return GP_INVALID_PARAMETER;
  graphics->text_rendering_hint = hint;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetTextRenderingHint(GpGraphics *graphics, INT *hint) {
  if (!graphics || graphics->kind != 2 || !hint) return GP_INVALID_PARAMETER;
  *hint = graphics->text_rendering_hint;
  return GP_OK;
}
