/* Image scaling and mipmap generation for glu32.dll (included by glu32.c). */

typedef struct GlPixelStorage {
  GLint alignment;
  GLint row_length;
  GLint skip_rows;
  GLint skip_pixels;
  GLint lsb_first;
  GLint swap_bytes;
} GlPixelStorage;

typedef struct GlFormatInfo {
  GLenum format;
  int components;
  int index;
} GlFormatInfo;

static const GlFormatInfo g_gl_formats[] = {
    {GL_COLOR_INDEX, 1, 1}, {GL_STENCIL_INDEX, 1, 1}, {GL_DEPTH_COMPONENT, 1, 0}, {GL_RED, 1, 0},
    {GL_GREEN, 1, 0},       {GL_BLUE, 1, 0},          {GL_ALPHA, 1, 0},           {GL_RGB, 3, 0},
    {GL_RGBA, 4, 0},        {GL_LUMINANCE, 1, 0},     {GL_LUMINANCE_ALPHA, 2, 0}, {GL_BGR_EXT, 3, 0},
    {GL_BGRA_EXT, 4, 0},
};

static const GlFormatInfo *format_info(GLenum format) {
  for (size_t i = 0; i < sizeof(g_gl_formats) / sizeof(g_gl_formats[0]); ++i)
    if (g_gl_formats[i].format == format) return &g_gl_formats[i];
  return NULL;
}

static int legal_type(GLenum type) {
  switch (type) {
    case GL_BITMAP: case GL_UNSIGNED_BYTE: case GL_BYTE: case GL_UNSIGNED_SHORT: case GL_SHORT:
    case GL_UNSIGNED_INT: case GL_INT: case GL_FLOAT: return 1;
    default: return 0;
  }
}

static int type_bytes(GLenum type) {
  switch (type) {
    case GL_BITMAP: case GL_UNSIGNED_BYTE: case GL_BYTE: return 1;
    case GL_UNSIGNED_SHORT: case GL_SHORT: return 2;
    case GL_UNSIGNED_INT: case GL_INT: case GL_FLOAT: return 4;
    default: return 0;
  }
}

static int format_type_ok(const GlFormatInfo *fmt, GLenum type) {
  if (type != GL_BITMAP) return 1;
  return fmt->index;
}

static void get_pixel_storage(int pack, GlPixelStorage *s) {
  memset(s, 0, sizeof(*s));
  s->alignment = 4;
  const GLenum prefix = pack ? 0x0D00u : 0x0CF0u;      /* GL_PACK_* / GL_UNPACK_* (five consecutive enums, alignment at D05 / CF5) */
  glGetIntegerv((GLenum)(prefix + 5), &s->alignment);
  glGetIntegerv((GLenum)(prefix + 1), &s->lsb_first);
  glGetIntegerv((GLenum)(prefix + 2), &s->row_length);
  glGetIntegerv((GLenum)(prefix + 3), &s->skip_rows);
  glGetIntegerv((GLenum)(prefix + 4), &s->skip_pixels);
  glGetIntegerv(prefix, &s->swap_bytes);
  if (s->alignment != 1 && s->alignment != 2 && s->alignment != 4 && s->alignment != 8) s->alignment = 4;
}

static int mul_size(SIZE_T a, SIZE_T b, SIZE_T *out) {
  if (a != 0 && b > (SIZE_T)-1 / a) return 0;
  *out = a * b;
  return 1;
}

static int align_up_size(SIZE_T value, SIZE_T alignment, SIZE_T *out) {
  if (alignment <= 1) { *out = value; return 1; }
  if (value > (SIZE_T)-1 - (alignment - 1)) return 0;
  *out = (value + alignment - 1) / alignment * alignment;
  return 1;
}

static int row_stride_for(int width, int row_length, SIZE_T pixel_bytes, SIZE_T alignment, SIZE_T *stride) {
  const SIZE_T pixels = row_length > 0 ? (SIZE_T)row_length : (SIZE_T)width;
  SIZE_T bytes;
  if (!mul_size(pixels, pixel_bytes, &bytes)) return 0;
  return align_up_size(bytes, alignment, stride);
}

static int bitmap_row_stride(int width, int row_length, SIZE_T alignment, SIZE_T *stride) {
  const SIZE_T bits = row_length > 0 ? (SIZE_T)row_length : (SIZE_T)width;
  SIZE_T bytes;
  if (bits > (SIZE_T)-1 - 7) return 0;
  bytes = (bits + 7) / 8;
  return align_up_size(bytes, alignment, stride);
}

static unsigned int load_u16(const unsigned char *p, int swap) {
  if (swap) return ((unsigned int)p[0] << 8) | p[1];
  return (unsigned int)p[0] | ((unsigned int)p[1] << 8);
}

static unsigned int load_u32(const unsigned char *p, int swap) {
  if (swap)
    return ((unsigned int)p[0] << 24) | ((unsigned int)p[1] << 16) | ((unsigned int)p[2] << 8) | p[3];
  return (unsigned int)p[0] | ((unsigned int)p[1] << 8) | ((unsigned int)p[2] << 16) | ((unsigned int)p[3] << 24);
}

static void store_u16(unsigned char *p, unsigned int v, int swap) {
  if (swap) {
    p[0] = (unsigned char)(v >> 8);
    p[1] = (unsigned char)v;
  } else {
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
  }
}

static void store_u32(unsigned char *p, unsigned int v, int swap) {
  if (swap) {
    p[0] = (unsigned char)(v >> 24);
    p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8);
    p[3] = (unsigned char)v;
  } else {
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
    p[2] = (unsigned char)(v >> 16);
    p[3] = (unsigned char)(v >> 24);
  }
}

static float read_component(const unsigned char *p, GLenum type, int swap) {
  switch (type) {
    case GL_UNSIGNED_BYTE: return p[0] / 255.0f;
    case GL_BYTE: return ((int)(signed char)p[0] + 128) / 255.0f;
    case GL_UNSIGNED_SHORT: return load_u16(p, swap) / 65535.0f;
    case GL_SHORT: return ((int)(short)load_u16(p, swap) + 32768) / 65535.0f;
    case GL_UNSIGNED_INT: return (float)(load_u32(p, swap) / 4294967295.0);
    case GL_INT: return (float)(((double)(int)load_u32(p, swap) + 2147483648.0) / 4294967295.0);
    case GL_FLOAT: {
      const unsigned int bits = load_u32(p, swap);
      float f;
      memcpy(&f, &bits, sizeof(f));
      return f;
    }
    default: return 0.0f;
  }
}

static float clamp_unit(float v) {
  if (!(v > 0.0f)) return 0.0f;
  if (v > 1.0f) return 1.0f;
  return v;
}

static void write_component(unsigned char *p, GLenum type, int swap, float value) {
  switch (type) {
    case GL_UNSIGNED_BYTE: p[0] = (unsigned char)(clamp_unit(value) * 255.0f + 0.5f); break;
    case GL_BYTE: {
      const int v = (int)(clamp_unit(value) * 255.0f + 0.5f) - 128;
      p[0] = (unsigned char)(signed char)v;
      break;
    }
    case GL_UNSIGNED_SHORT: store_u16(p, (unsigned int)(clamp_unit(value) * 65535.0f + 0.5f), swap); break;
    case GL_SHORT: {
      const int v = (int)(clamp_unit(value) * 65535.0f + 0.5f) - 32768;
      store_u16(p, (unsigned int)(short)v, swap);
      break;
    }
    case GL_UNSIGNED_INT: {
      const double scaled = (double)clamp_unit(value) * 4294967295.0 + 0.5;
      store_u32(p, (unsigned int)(uint64_t)scaled, swap);
      break;
    }
    case GL_INT: {
      const double scaled = (double)clamp_unit(value) * 4294967295.0 + 0.5;
      const int v = (int)((int64_t)(uint64_t)scaled - 2147483648LL);
      store_u32(p, (unsigned int)v, swap);
      break;
    }
    case GL_FLOAT: {
      const float f = value;
      unsigned int bits;
      memcpy(&bits, &f, sizeof(bits));
      store_u32(p, bits, swap);
      break;
    }
    default: break;
  }
}

static int read_image_to_float(const void *data, int width, int height, const GlFormatInfo *fmt, GLenum type,
                               const GlPixelStorage *s, float *out) {
  if (!data || !out) return 0;
  const SIZE_T alignment = s->alignment > 0 ? (SIZE_T)s->alignment : 1;
  const SIZE_T skip_rows = s->skip_rows > 0 ? (SIZE_T)s->skip_rows : 0;
  const SIZE_T skip_pixels = s->skip_pixels > 0 ? (SIZE_T)s->skip_pixels : 0;
  const unsigned char *base = (const unsigned char *)data;
  if (type == GL_BITMAP) {
    SIZE_T stride;
    if (!bitmap_row_stride(width, s->row_length, alignment, &stride)) return 0;
    if (skip_rows > (SIZE_T)-1 / stride) return 0;
    const size_t bit_base = (size_t)(skip_rows * stride * 8 + skip_pixels);
    const int lsb = s->lsb_first != 0;
    for (int y = 0; y < height; ++y) {
      for (int x = 0; x < width; ++x) {
        const size_t bit = bit_base + (size_t)y * stride * 8 + (size_t)x;
        const unsigned char byte = base[bit / 8];
        const unsigned int mask = lsb ? (1u << (bit % 8)) : (0x80u >> (bit % 8));
        out[((size_t)y * width + x) * fmt->components] = (byte & mask) ? 1.0f : 0.0f;
      }
    }
    return 1;
  }

  const int eb = type_bytes(type);
  if (eb <= 0) return 0;
  const SIZE_T pixel_bytes = (SIZE_T)fmt->components * (SIZE_T)eb;
  SIZE_T stride;
  if (!row_stride_for(width, s->row_length, pixel_bytes, alignment, &stride)) return 0;
  if (skip_rows > (SIZE_T)-1 / stride) return 0;
  SIZE_T pixel_skip;
  if (!mul_size(skip_pixels, pixel_bytes, &pixel_skip)) return 0;
  if (skip_rows * stride > (SIZE_T)-1 - pixel_skip) return 0;
  base += skip_rows * stride + pixel_skip;
  for (int y = 0; y < height; ++y) {
    const unsigned char *row = base + (size_t)y * stride;
    for (int x = 0; x < width; ++x) {
      const unsigned char *p = row + (size_t)x * pixel_bytes;
      float *d = out + ((size_t)y * width + x) * fmt->components;
      for (int c = 0; c < fmt->components; ++c) d[c] = read_component(p + (size_t)c * eb, type, s->swap_bytes != 0);
    }
  }
  return 1;
}

static void write_float_to_image(const float *in, int width, int height, const GlFormatInfo *fmt, GLenum type,
                                 const GlPixelStorage *s, void *data) {
  if (!in || !data) return;
  const SIZE_T alignment = s->alignment > 0 ? (SIZE_T)s->alignment : 1;
  const SIZE_T skip_rows = s->skip_rows > 0 ? (SIZE_T)s->skip_rows : 0;
  const SIZE_T skip_pixels = s->skip_pixels > 0 ? (SIZE_T)s->skip_pixels : 0;
  unsigned char *base = (unsigned char *)data;
  if (type == GL_BITMAP) {
    SIZE_T stride;
    if (!bitmap_row_stride(width, s->row_length, alignment, &stride)) return;
    const int lsb = s->lsb_first != 0;
    for (int y = 0; y < height; ++y) {
      for (int x = 0; x < width; ++x) {
        const size_t bit = (size_t)y * stride * 8 + skip_pixels + (size_t)x;
        unsigned char *byte = base + skip_rows * stride + bit / 8;
        const unsigned int mask = lsb ? (1u << (bit % 8)) : (0x80u >> (bit % 8));
        if (in[((size_t)y * width + x) * fmt->components] >= 0.5f) *byte |= (unsigned char)mask;
        else *byte &= (unsigned char)~mask;
      }
    }
    return;
  }

  const int eb = type_bytes(type);
  if (eb <= 0) return;
  const SIZE_T pixel_bytes = (SIZE_T)fmt->components * (SIZE_T)eb;
  SIZE_T stride;
  if (!row_stride_for(width, s->row_length, pixel_bytes, alignment, &stride)) return;
  base += skip_rows * stride + skip_pixels * pixel_bytes;
  for (int y = 0; y < height; ++y) {
    unsigned char *row = base + (size_t)y * stride;
    for (int x = 0; x < width; ++x) {
      unsigned char *p = row + (size_t)x * pixel_bytes;
      const float *src = in + ((size_t)y * width + x) * fmt->components;
      for (int c = 0; c < fmt->components; ++c) write_component(p + (size_t)c * eb, type, s->swap_bytes != 0, src[c]);
    }
  }
}

/* Area averaging (the box filter GLU uses): each destination pixel is the weighted average of the source texels its
 * footprint covers. The horizontal pass goes from win x hin to wout x hin; the vertical pass then reaches hout. */
static int scale_float_image(const float *src, int win, int hin, int comps, int wout, int hout, float *dst,
                             float *tmp) {
  if (wout != win) {
    for (int y = 0; y < hin; ++y) {
      const float *srow = src + (size_t)y * win * comps;
      float *drow = tmp + (size_t)y * wout * comps;
      for (int x = 0; x < wout; ++x) {
        const double a = (double)x * win / wout;
        const double b = (double)(x + 1) * win / wout;
        int i0 = (int)a;
        if (i0 < 0) i0 = 0;
        if (i0 > win - 1) i0 = win - 1;
        int i1 = (int)b;
        if (b > (double)i1) ++i1;
        if (i1 < i0 + 1) i1 = i0 + 1;
        if (i1 > win) i1 = win;
        double acc[4] = {0, 0, 0, 0};
        double total = 0.0;
        for (int i = i0; i < i1; ++i) {
          const double lo = i > a ? i : a;
          const double hi = i + 1 < b ? i + 1 : b;
          const double w = hi - lo;
          if (w <= 0.0) continue;
          total += w;
          for (int c = 0; c < comps; ++c) acc[c] += srow[(size_t)i * comps + c] * w;
        }
        if (total <= 0.0) {
          for (int c = 0; c < comps; ++c) drow[(size_t)x * comps + c] = srow[(size_t)i0 * comps + c];
        } else {
          for (int c = 0; c < comps; ++c) drow[(size_t)x * comps + c] = (float)(acc[c] / total);
        }
      }
    }
  } else {
    memcpy(tmp, src, (size_t)wout * hin * comps * sizeof(float));
  }

  if (hout != hin) {
    for (int y = 0; y < hout; ++y) {
      const double a = (double)y * hin / hout;
      const double b = (double)(y + 1) * hin / hout;
      int j0 = (int)a;
      if (j0 < 0) j0 = 0;
      if (j0 > hin - 1) j0 = hin - 1;
      int j1 = (int)b;
      if (b > (double)j1) ++j1;
      if (j1 < j0 + 1) j1 = j0 + 1;
      if (j1 > hin) j1 = hin;
      for (int x = 0; x < wout; ++x) {
        double acc[4] = {0, 0, 0, 0};
        double total = 0.0;
        for (int j = j0; j < j1; ++j) {
          const double lo = j > a ? j : a;
          const double hi = j + 1 < b ? j + 1 : b;
          const double w = hi - lo;
          if (w <= 0.0) continue;
          total += w;
          const float *srow = tmp + ((size_t)j * wout + x) * comps;
          for (int c = 0; c < comps; ++c) acc[c] += srow[c] * w;
        }
        float *d = dst + ((size_t)y * wout + x) * comps;
        if (total <= 0.0) {
          const float *srow = tmp + ((size_t)j0 * wout + x) * comps;
          for (int c = 0; c < comps; ++c) d[c] = srow[c];
        } else {
          for (int c = 0; c < comps; ++c) d[c] = (float)(acc[c] / total);
        }
      }
    }
  } else {
    memcpy(dst, tmp, (size_t)wout * hout * comps * sizeof(float));
  }
  return 1;
}

static float *alloc_floats(size_t count) {
  if (count == 0 || count > (SIZE_T)-1 / sizeof(float)) return NULL;
  return (float *)HeapAlloc(GetProcessHeap(), 0, count * sizeof(float));
}

static int float_pixel_count(int width, int height, int comps, size_t *out) {
  if (width <= 0 || height <= 0 || comps <= 0) return 0;
  if ((size_t)width > (SIZE_T)-1 / (size_t)height) return 0;
  size_t n = (size_t)width * (size_t)height;
  if (n > (SIZE_T)-1 / (size_t)comps) return 0;
  n *= (size_t)comps;
  if (n > (SIZE_T)-1 / sizeof(float)) return 0;
  *out = n;
  return 1;
}

EXPORT GLint WINAPI gluScaleImage(GLenum format, GLint widthin, GLint heightin, GLenum typein, const void *datain,
                                  GLint widthout, GLint heightout, GLenum typeout, void *dataout) {
  if (widthin == 0 || heightin == 0 || widthout == 0 || heightout == 0) return 0;
  if (widthin < 0 || heightin < 0 || widthout < 0 || heightout < 0) return GLU_INVALID_VALUE;
  const GlFormatInfo *fmt = format_info(format);
  if (!fmt || !legal_type(typein) || !legal_type(typeout)) return GLU_INVALID_ENUM;
  if (!format_type_ok(fmt, typein) || !format_type_ok(fmt, typeout)) return GLU_INVALID_ENUM;
  if (!datain || !dataout) return GLU_INVALID_VALUE;
  /* Windows returns GL_OUT_OF_MEMORY when no context is current (the GLU code has no place to get its pixel modes). */
  if (!wglGetCurrentContext()) return GL_OUT_OF_MEMORY;

  const int comps = fmt->components;
  size_t in_count, out_count, tmp_count;
  if (!float_pixel_count(widthin, heightin, comps, &in_count) ||
      !float_pixel_count(widthout, heightout, comps, &out_count) ||
      !float_pixel_count(widthout, heightin, comps, &tmp_count)) return GLU_OUT_OF_MEMORY;
  float *src = alloc_floats(in_count);
  float *dst = alloc_floats(out_count);
  float *tmp = alloc_floats(tmp_count);
  if (!src || !dst || !tmp) {
    if (src) HeapFree(GetProcessHeap(), 0, src);
    if (dst) HeapFree(GetProcessHeap(), 0, dst);
    if (tmp) HeapFree(GetProcessHeap(), 0, tmp);
    return GLU_OUT_OF_MEMORY;
  }

  GlPixelStorage unpack, pack;
  get_pixel_storage(0, &unpack);
  get_pixel_storage(1, &pack);
  if (!read_image_to_float(datain, widthin, heightin, fmt, typein, &unpack, src)) {
    HeapFree(GetProcessHeap(), 0, src);
    HeapFree(GetProcessHeap(), 0, dst);
    HeapFree(GetProcessHeap(), 0, tmp);
    return GLU_OUT_OF_MEMORY;
  }
  scale_float_image(src, widthin, heightin, comps, widthout, heightout, dst, tmp);
  write_float_to_image(dst, widthout, heightout, fmt, typeout, &pack, dataout);

  HeapFree(GetProcessHeap(), 0, src);
  HeapFree(GetProcessHeap(), 0, dst);
  HeapFree(GetProcessHeap(), 0, tmp);
  return 0;
}

/* ---- Mipmaps. */
static int nearest_power_of_two(int n) {
  int lower = 1;
  while (lower <= n / 2) lower *= 2;
  if (lower == n) return n;
  if (lower > 2147483647 / 2) return lower;
  const int upper = lower * 2;
  return (n - lower < upper - n) ? lower : upper;
}

static int max_texture_size(void) {
  GLint max = 0;
  glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max);
  if (max <= 0) max = 4096;
  return (int)max;
}

static int fit_power(int n, int max) {
  int p = nearest_power_of_two(n);
  while (p > max && p > 1) p /= 2;
  return p > 1 ? p : 1;
}

static int check_mipmap_args(GLenum internal_format, GLenum format, GLenum type) {
  if (internal_format <= 0) return GLU_INVALID_VALUE;
  const GlFormatInfo *fmt = format_info(format);
  if (!fmt || !legal_type(type)) return GLU_INVALID_ENUM;
  if (format == GL_STENCIL_INDEX) return GLU_INVALID_ENUM;
  if (!format_type_ok(fmt, type)) return GLU_INVALID_VALUE;
  return 0;
}

static int valid_texture_target_1d(GLenum target) {
  return target == GL_TEXTURE_1D || target == GL_PROXY_TEXTURE_1D;
}

static int valid_texture_target_2d(GLenum target) {
  switch (target) {
    case GL_TEXTURE_2D: case GL_PROXY_TEXTURE_2D:
    case 0x8515: case 0x8516: case 0x8517: case 0x8518: case 0x8519: case 0x851A:      /* cube map faces */
      return 1;
    default: return 0;
  }
}

static void save_unpack_state(GlPixelStorage *s) { get_pixel_storage(0, s); }

static void apply_tight_unpack_state(void) {
  glPixelStorei(GL_UNPACK_SWAP_BYTES, GL_FALSE);
  glPixelStorei(GL_UNPACK_LSB_FIRST, GL_FALSE);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
  glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
  glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
}

static void restore_unpack_state(const GlPixelStorage *s) {
  glPixelStorei(GL_UNPACK_SWAP_BYTES, s->swap_bytes);
  glPixelStorei(GL_UNPACK_LSB_FIRST, s->lsb_first);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, s->row_length);
  glPixelStorei(GL_UNPACK_SKIP_ROWS, s->skip_rows);
  glPixelStorei(GL_UNPACK_SKIP_PIXELS, s->skip_pixels);
  glPixelStorei(GL_UNPACK_ALIGNMENT, s->alignment);
}

static GlPixelStorage tight_storage(void) {
  GlPixelStorage s;
  memset(&s, 0, sizeof(s));
  s.alignment = 1;
  return s;
}

static int image_byte_count(int width, int height, const GlFormatInfo *fmt, GLenum type, SIZE_T *out) {
  SIZE_T stride, total;
  if (type == GL_BITMAP) {
    if (!bitmap_row_stride(width, 0, 1, &stride)) return 0;
  } else {
    const int eb = type_bytes(type);
    if (eb <= 0) return 0;
    if (!row_stride_for(width, 0, (SIZE_T)fmt->components * (SIZE_T)eb, 1, &stride)) return 0;
  }
  if (!mul_size(stride, (SIZE_T)height, &total)) return 0;
  *out = total;
  return 1;
}

static int upload_1d_level(GLenum target, GLint level, GLenum internal_format, int width, const float *pixels,
                           const GlFormatInfo *fmt, GLenum type) {
  SIZE_T bytes;
  if (!image_byte_count(width, 1, fmt, type, &bytes)) return 0;
  unsigned char *packed = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, bytes ? bytes : 1);
  if (!packed) return 0;
  GlPixelStorage s = tight_storage();
  write_float_to_image(pixels, width, 1, fmt, type, &s, packed);
  glTexImage1D(target, level, internal_format, width, 0, fmt->format, type, packed);
  HeapFree(GetProcessHeap(), 0, packed);
  return 1;
}

static int upload_2d_level(GLenum target, GLint level, GLenum internal_format, int width, int height,
                           const float *pixels, const GlFormatInfo *fmt, GLenum type) {
  SIZE_T bytes;
  if (!image_byte_count(width, height, fmt, type, &bytes)) return 0;
  unsigned char *packed = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, bytes ? bytes : 1);
  if (!packed) return 0;
  GlPixelStorage s = tight_storage();
  write_float_to_image(pixels, width, height, fmt, type, &s, packed);
  glTexImage2D(target, level, internal_format, width, height, 0, fmt->format, type, packed);
  HeapFree(GetProcessHeap(), 0, packed);
  return 1;
}

EXPORT GLint WINAPI gluBuild1DMipmaps(GLenum target, GLint internal_format, GLint width, GLenum format, GLenum type,
                                      const void *data) {
  if (!valid_texture_target_1d(target)) return GLU_INVALID_ENUM;
  if (width < 1) return GLU_INVALID_VALUE;
  const int err = check_mipmap_args((GLenum)internal_format, format, type);
  if (err) return err;
  if (!data) return GLU_INVALID_VALUE;
  if (!wglGetCurrentContext()) return GLU_OUT_OF_MEMORY;
  const GlFormatInfo *fmt = format_info(format);
  const int comps = fmt->components;

  GlPixelStorage saved;
  save_unpack_state(&saved);
  size_t source_count;
  if (!float_pixel_count(width, 1, comps, &source_count)) return GLU_OUT_OF_MEMORY;
  float *cur = alloc_floats(source_count);
  if (!cur) return GLU_OUT_OF_MEMORY;
  if (!read_image_to_float(data, width, 1, fmt, type, &saved, cur)) {
    HeapFree(GetProcessHeap(), 0, cur);
    return GLU_OUT_OF_MEMORY;
  }

  const int max = max_texture_size();
  const int base_width = fit_power(width, max);
  float *scaled = NULL;
  if (base_width != width) {
    size_t scaled_count;
    if (!float_pixel_count(base_width, 1, comps, &scaled_count)) {
      HeapFree(GetProcessHeap(), 0, cur);
      return GLU_OUT_OF_MEMORY;
    }
    scaled = alloc_floats(scaled_count);
    float *tmp = alloc_floats(scaled_count);
    if (!scaled || !tmp) {
      if (scaled) HeapFree(GetProcessHeap(), 0, scaled);
      if (tmp) HeapFree(GetProcessHeap(), 0, tmp);
      HeapFree(GetProcessHeap(), 0, cur);
      return GLU_OUT_OF_MEMORY;
    }
    scale_float_image(cur, width, 1, comps, base_width, 1, scaled, tmp);
    HeapFree(GetProcessHeap(), 0, tmp);
    HeapFree(GetProcessHeap(), 0, cur);
    cur = scaled;
  }

  apply_tight_unpack_state();
  int w = base_width;
  GLint level = 0;
  for (;;) {
    if (!upload_1d_level(target, level, (GLenum)internal_format, w, cur, fmt, type)) {
      restore_unpack_state(&saved);
      HeapFree(GetProcessHeap(), 0, cur);
      return GLU_OUT_OF_MEMORY;
    }
    if (w == 1) break;
    const int next = w > 1 ? w / 2 : 1;
    size_t next_count;
    if (!float_pixel_count(next, 1, comps, &next_count)) {
      restore_unpack_state(&saved);
      HeapFree(GetProcessHeap(), 0, cur);
      return GLU_OUT_OF_MEMORY;
    }
    float *next_buf = alloc_floats(next_count);
    float *tmp = alloc_floats(next_count);
    if (!next_buf || !tmp) {
      if (next_buf) HeapFree(GetProcessHeap(), 0, next_buf);
      if (tmp) HeapFree(GetProcessHeap(), 0, tmp);
      restore_unpack_state(&saved);
      HeapFree(GetProcessHeap(), 0, cur);
      return GLU_OUT_OF_MEMORY;
    }
    scale_float_image(cur, w, 1, comps, next, 1, next_buf, tmp);
    HeapFree(GetProcessHeap(), 0, tmp);
    HeapFree(GetProcessHeap(), 0, cur);
    cur = next_buf;
    w = next;
    ++level;
  }
  restore_unpack_state(&saved);
  HeapFree(GetProcessHeap(), 0, cur);
  return 0;
}

EXPORT GLint WINAPI gluBuild2DMipmaps(GLenum target, GLint internal_format, GLint width, GLint height, GLenum format,
                                      GLenum type, const void *data) {
  if (!valid_texture_target_2d(target)) return GLU_INVALID_ENUM;
  if (width < 1 || height < 1) return GLU_INVALID_VALUE;
  const int err = check_mipmap_args((GLenum)internal_format, format, type);
  if (err) return err;
  if (!data) return GLU_INVALID_VALUE;
  if (!wglGetCurrentContext()) return GLU_OUT_OF_MEMORY;
  const GlFormatInfo *fmt = format_info(format);
  const int comps = fmt->components;

  GlPixelStorage saved;
  save_unpack_state(&saved);
  size_t out_count;
  if (!float_pixel_count(width, height, comps, &out_count)) return GLU_OUT_OF_MEMORY;
  float *cur = alloc_floats(out_count);
  if (!cur) return GLU_OUT_OF_MEMORY;
  if (!read_image_to_float(data, width, height, fmt, type, &saved, cur)) {
    HeapFree(GetProcessHeap(), 0, cur);
    return GLU_OUT_OF_MEMORY;
  }

  const int max = max_texture_size();
  const int base_width = fit_power(width, max);
  const int base_height = fit_power(height, max);
  if (base_width != width || base_height != height) {
    size_t scaled_count, tmp_count;
    if (!float_pixel_count(base_width, base_height, comps, &scaled_count) ||
        !float_pixel_count(base_width, height, comps, &tmp_count)) {
      HeapFree(GetProcessHeap(), 0, cur);
      return GLU_OUT_OF_MEMORY;
    }
    float *scaled = alloc_floats(scaled_count);
    float *tmp = alloc_floats(tmp_count);
    if (!scaled || !tmp) {
      if (scaled) HeapFree(GetProcessHeap(), 0, scaled);
      if (tmp) HeapFree(GetProcessHeap(), 0, tmp);
      HeapFree(GetProcessHeap(), 0, cur);
      return GLU_OUT_OF_MEMORY;
    }
    scale_float_image(cur, width, height, comps, base_width, base_height, scaled, tmp);
    HeapFree(GetProcessHeap(), 0, tmp);
    HeapFree(GetProcessHeap(), 0, cur);
    cur = scaled;
  }

  apply_tight_unpack_state();
  int w = base_width, h = base_height;
  GLint level = 0;
  for (;;) {
    if (!upload_2d_level(target, level, (GLenum)internal_format, w, h, cur, fmt, type)) {
      restore_unpack_state(&saved);
      HeapFree(GetProcessHeap(), 0, cur);
      return GLU_OUT_OF_MEMORY;
    }
    if (w == 1 && h == 1) break;
    const int next_w = w > 1 ? w / 2 : 1;
    const int next_h = h > 1 ? h / 2 : 1;
    size_t next_count, tmp_count;
    if (!float_pixel_count(next_w, next_h, comps, &next_count) ||
        !float_pixel_count(next_w, h, comps, &tmp_count)) {
      restore_unpack_state(&saved);
      HeapFree(GetProcessHeap(), 0, cur);
      return GLU_OUT_OF_MEMORY;
    }
    float *next_buf = alloc_floats(next_count);
    float *tmp = alloc_floats(tmp_count);
    if (!next_buf || !tmp) {
      if (next_buf) HeapFree(GetProcessHeap(), 0, next_buf);
      if (tmp) HeapFree(GetProcessHeap(), 0, tmp);
      restore_unpack_state(&saved);
      HeapFree(GetProcessHeap(), 0, cur);
      return GLU_OUT_OF_MEMORY;
    }
    scale_float_image(cur, w, h, comps, next_w, next_h, next_buf, tmp);
    HeapFree(GetProcessHeap(), 0, tmp);
    HeapFree(GetProcessHeap(), 0, cur);
    cur = next_buf;
    w = next_w;
    h = next_h;
    ++level;
  }
  restore_unpack_state(&saved);
  HeapFree(GetProcessHeap(), 0, cur);
  return 0;
}
