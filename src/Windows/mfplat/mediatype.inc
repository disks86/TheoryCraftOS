/* mfplat.dll: media types. Included by mfplat.c.
 *
 * A media type is an attribute store with five methods of its own; the rest of this file is the arithmetic of uncompressed video formats (stride, image size,
 * planes) and the conversions between a media type's attributes and the format structures of DirectShow and the wave API. */

/* ---- The uncompressed video formats ----
 * `bytes` is the bytes of a pixel in a row of the first plane, `align` the mask a row is rounded up with, `bits` the bits of a pixel over the whole picture
 * (BITMAPINFOHEADER's biBitCount). The layout says what follows the first plane's `height` rows of `stride` bytes:
 *   PACKED    nothing;
 *   HALF      half as many rows again: the interleaved chroma rows of NV12, or the two quarter planes of YV12 / I420 (each of stride / 2), or IMC2 / IMC4's
 *             rows with the two chroma halves side by side;
 *   DOUBLE    as many bytes again: IMC1 / IMC3 (two half-height planes of the full stride), P210 / P216 (a full-height interleaved chroma plane);
 *   NINTH     an eighth more: YVU9's two planes, a quarter the width and height. */
enum { LAYOUT_PACKED, LAYOUT_HALF, LAYOUT_DOUBLE, LAYOUT_NINTH };
typedef struct VideoFormat {
  DWORD format;      /* the FOURCC or D3DFORMAT: Data1 of the subtype */
  BYTE bytes, align, bits, layout;
  BYTE bottom_up, yuv, planar_halves;      /* planar_halves: the chroma rows are two planes of half the stride (YV12, I420, IYUV) */
  DWORD compression;      /* biCompression: BI_RGB, BI_BITFIELDS or the FOURCC */
} VideoFormat;
#define FCC_(a, b, c, d) ((DWORD)(a) | ((DWORD)(b) << 8) | ((DWORD)(c) << 16) | ((DWORD)(d) << 24))
static const VideoFormat kVideoFormats[] = {
  /* RGB: rows are multiples of four bytes, and the picture's default orientation is bottom-up */
  {D3DFMT_P8, 1, 3, 8, LAYOUT_PACKED, 1, 0, 0, BI_RGB},
  {D3DFMT_X1R5G5B5, 2, 3, 16, LAYOUT_PACKED, 1, 0, 0, BI_RGB},
  {D3DFMT_R5G6B5, 2, 3, 16, LAYOUT_PACKED, 1, 0, 0, BI_BITFIELDS},
  {D3DFMT_R8G8B8, 3, 3, 24, LAYOUT_PACKED, 1, 0, 0, BI_RGB},
  {D3DFMT_X8R8G8B8, 4, 3, 32, LAYOUT_PACKED, 1, 0, 0, BI_RGB},
  {D3DFMT_A8R8G8B8, 4, 3, 32, LAYOUT_PACKED, 1, 0, 0, BI_RGB},
  {D3DFMT_A8B8G8R8, 4, 3, 32, LAYOUT_PACKED, 1, 0, 0, D3DFMT_A8B8G8R8},
  {D3DFMT_A2B10G10R10, 4, 3, 32, LAYOUT_PACKED, 1, 0, 0, D3DFMT_A2B10G10R10},
  {D3DFMT_A2R10G10B10, 4, 3, 32, LAYOUT_PACKED, 1, 0, 0, D3DFMT_A2R10G10B10},
  {D3DFMT_A16B16G16R16F, 8, 3, 64, LAYOUT_PACKED, 1, 0, 0, D3DFMT_A16B16G16R16F},
  {D3DFMT_L8, 1, 3, 8, LAYOUT_PACKED, 1, 0, 0, D3DFMT_L8},
  {D3DFMT_L16, 2, 3, 16, LAYOUT_PACKED, 0, 0, 0, D3DFMT_L16},
  {D3DFMT_D16, 2, 3, 16, LAYOUT_PACKED, 0, 0, 0, D3DFMT_D16},
  /* packed YUV */
  {FCC_('A', 'Y', 'U', 'V'), 4, 0, 32, LAYOUT_PACKED, 0, 1, 0, FCC_('A', 'Y', 'U', 'V')},
  {FCC_('A', 'I', '4', '4'), 1, 0, 8, LAYOUT_PACKED, 0, 1, 0, FCC_('A', 'I', '4', '4')},
  {FCC_('Y', 'U', 'Y', '2'), 2, 0, 16, LAYOUT_PACKED, 0, 1, 0, FCC_('Y', 'U', 'Y', '2')},
  {FCC_('U', 'Y', 'V', 'Y'), 2, 0, 16, LAYOUT_PACKED, 0, 1, 0, FCC_('U', 'Y', 'V', 'Y')},
  {FCC_('Y', 'V', 'Y', 'U'), 2, 0, 16, LAYOUT_PACKED, 0, 1, 0, FCC_('Y', 'V', 'Y', 'U')},
  {FCC_('Y', '4', '2', 'T'), 2, 0, 16, LAYOUT_PACKED, 0, 1, 0, FCC_('Y', '4', '2', 'T')},
  {FCC_('Y', '2', '1', '0'), 4, 0, 32, LAYOUT_PACKED, 0, 1, 0, FCC_('Y', '2', '1', '0')},
  {FCC_('Y', '2', '1', '6'), 4, 0, 32, LAYOUT_PACKED, 0, 1, 0, FCC_('Y', '2', '1', '6')},
  {FCC_('Y', '4', '1', '0'), 4, 0, 32, LAYOUT_PACKED, 0, 1, 0, FCC_('Y', '4', '1', '0')},
  {FCC_('Y', '4', '1', '6'), 8, 0, 64, LAYOUT_PACKED, 0, 1, 0, FCC_('Y', '4', '1', '6')},
  {FCC_('v', '2', '1', '6'), 4, 0, 32, LAYOUT_PACKED, 0, 1, 0, FCC_('v', '2', '1', '6')},
  {FCC_('v', '4', '1', '0'), 4, 0, 32, LAYOUT_PACKED, 0, 1, 0, FCC_('v', '4', '1', '0')},
  /* (the rows of these two are not a whole number of bytes a pixel: video_stride has their rule) */
  {FCC_('v', '2', '1', '0'), 0, 0, 20, LAYOUT_PACKED, 0, 1, 0, FCC_('v', '2', '1', '0')},
  {FCC_('Y', '4', '1', 'P'), 0, 0, 12, LAYOUT_PACKED, 0, 1, 0, FCC_('Y', '4', '1', 'P')},
  {FCC_('Y', '4', '1', 'T'), 0, 0, 12, LAYOUT_PACKED, 0, 1, 0, FCC_('Y', '4', '1', 'T')},
  /* planar and semi-planar YUV */
  {FCC_('N', 'V', '1', '2'), 1, 0, 12, LAYOUT_HALF, 0, 1, 0, FCC_('N', 'V', '1', '2')},
  {FCC_('N', 'V', '2', '1'), 1, 0, 12, LAYOUT_HALF, 0, 1, 0, FCC_('N', 'V', '2', '1')},
  {FCC_('N', 'V', '1', '1'), 1, 0, 12, LAYOUT_HALF, 0, 1, 0, FCC_('N', 'V', '1', '1')},
  {FCC_('4', '2', '0', 'O'), 1, 0, 12, LAYOUT_HALF, 0, 1, 0, FCC_('4', '2', '0', 'O')},
  {FCC_('Y', 'V', '1', '2'), 1, 0, 12, LAYOUT_HALF, 0, 1, 1, FCC_('Y', 'V', '1', '2')},
  {FCC_('I', '4', '2', '0'), 1, 0, 12, LAYOUT_HALF, 0, 1, 1, FCC_('I', '4', '2', '0')},
  {FCC_('I', 'Y', 'U', 'V'), 1, 0, 12, LAYOUT_HALF, 0, 1, 1, FCC_('I', 'Y', 'U', 'V')},
  {FCC_('I', 'M', 'C', '2'), 1, 0, 12, LAYOUT_HALF, 0, 1, 0, FCC_('I', 'M', 'C', '2')},
  {FCC_('I', 'M', 'C', '4'), 1, 0, 12, LAYOUT_HALF, 0, 1, 0, FCC_('I', 'M', 'C', '4')},
  {FCC_('I', 'M', 'C', '1'), 1, 3, 16, LAYOUT_DOUBLE, 0, 1, 0, FCC_('I', 'M', 'C', '1')},
  {FCC_('I', 'M', 'C', '3'), 1, 3, 16, LAYOUT_DOUBLE, 0, 1, 0, FCC_('I', 'M', 'C', '3')},
  {FCC_('P', '0', '1', '0'), 2, 0, 24, LAYOUT_HALF, 0, 1, 0, FCC_('P', '0', '1', '0')},
  {FCC_('P', '0', '1', '6'), 2, 0, 24, LAYOUT_HALF, 0, 1, 0, FCC_('P', '0', '1', '6')},
  {FCC_('P', '2', '1', '0'), 2, 0, 32, LAYOUT_DOUBLE, 0, 1, 0, FCC_('P', '2', '1', '0')},
  {FCC_('P', '2', '1', '6'), 2, 0, 32, LAYOUT_DOUBLE, 0, 1, 0, FCC_('P', '2', '1', '6')},
  {FCC_('Y', 'V', 'U', '9'), 1, 0, 9, LAYOUT_NINTH, 0, 1, 0, FCC_('Y', 'V', 'U', '9')},
};

/* The table's entry for a FOURCC or D3DFORMAT, or NULL. */
static const VideoFormat *video_format_of(DWORD format) {
  for (SIZE_T i = 0; i < sizeof kVideoFormats / sizeof kVideoFormats[0]; ++i)
    if (kVideoFormats[i].format == format) return &kVideoFormats[i];
  return NULL;
}
/* DirectShow's own identifiers of the RGB formats (MEDIASUBTYPE_RGB*), which are not of the FOURCC family, and Media Foundation's for the same formats. */
static const struct { const GUID *am; DWORD format; } kAmRgbSubtypes[] = {
  {&MEDIASUBTYPE_RGB8, D3DFMT_P8}, {&MEDIASUBTYPE_RGB555, D3DFMT_X1R5G5B5}, {&MEDIASUBTYPE_RGB565, D3DFMT_R5G6B5},
  {&MEDIASUBTYPE_RGB24, D3DFMT_R8G8B8}, {&MEDIASUBTYPE_RGB32, D3DFMT_X8R8G8B8}, {&MEDIASUBTYPE_ARGB32, D3DFMT_A8R8G8B8},
};
static BOOL subtype_is_fourcc_family(const GUID *subtype) {
  return memcmp(&subtype->Data2, &MFVideoFormat_Base.Data2, sizeof(GUID) - sizeof(DWORD)) == 0;
}
static GUID subtype_of_format(DWORD format) {
  GUID subtype = MFVideoFormat_Base;
  subtype.Data1 = format;
  return subtype;
}
/* The uncompressed format a subtype names (Media Foundation's or DirectShow's identifier), or NULL. */
static const VideoFormat *video_format_of_subtype(const GUID *subtype) {
  if (subtype_is_fourcc_family(subtype)) return video_format_of(subtype->Data1);
  for (SIZE_T i = 0; i < sizeof kAmRgbSubtypes / sizeof kAmRgbSubtypes[0]; ++i)
    if (guid_equal(subtype, kAmRgbSubtypes[i].am)) return video_format_of(kAmRgbSubtypes[i].format);
  return NULL;
}
/* The bytes of a row of the first plane, without the format's default direction; 0 when the width is too large for a 32-bit stride. */
static DWORD video_stride(const VideoFormat *f, DWORD width) {
  UINT64 bytes;
  if (f->format == FCC_('v', '2', '1', '0')) bytes = ((UINT64)width + 47) / 48 * 128;      /* (six pixels in four 32-bit words, rows of 128 bytes) */
  else if (f->bits == 12 && !f->bytes) bytes = ((UINT64)width + 7) / 8 * 12;      /* (Y41P: eight pixels in twelve bytes) */
  else bytes = ((UINT64)width * f->bytes + f->align) & ~(UINT64)f->align;
  return bytes && bytes <= 0x7fffffffu ? (DWORD)bytes : 0;
}
/* The bytes of a picture whose first plane has rows of `stride` bytes; 0 when that does not fit 32 bits. */
static DWORD video_picture_bytes(const VideoFormat *f, DWORD stride, DWORD height) {
  UINT64 bytes = (UINT64)stride * height;
  switch (f->layout) {
    case LAYOUT_HALF: bytes = bytes * 3 / 2; break;
    case LAYOUT_DOUBLE: bytes *= 2; break;
    case LAYOUT_NINTH: bytes = bytes * 9 / 8; break;
    default: break;
  }
  return bytes <= 0xffffffffu ? (DWORD)bytes : 0;
}

EXPORT HRESULT WINAPI MFGetStrideForBitmapInfoHeader(DWORD format, DWORD width, LONG *stride) {
  if (!stride) return E_INVALIDARG;
  *stride = 0;
  const VideoFormat *f = video_format_of(format);
  const DWORD bytes = f ? video_stride(f, width) : 0;
  if (!f) return MF_E_INVALIDMEDIATYPE;
  if (!bytes && width) return E_INVALIDARG;
  *stride = f->bottom_up ? -(LONG)bytes : (LONG)bytes;
  return S_OK;
}
/* The size of a picture as it is kept in a contiguous buffer: the rows of the 4:2:0 formats are as wide as the picture rounded up to whole chroma samples,
 * the rows of the others as MFGetStrideForBitmapInfoHeader says (L8, L16 and D16 without the rounding to four bytes). */
EXPORT HRESULT WINAPI MFCalculateImageSize(REFGUID subtype, UINT32 width, UINT32 height, UINT32 *size) {
  if (!subtype || !size) return E_INVALIDARG;
  *size = 0;
  const VideoFormat *f = video_format_of_subtype(subtype);
  if (!f) return E_INVALIDARG;
  UINT64 row;
  if (f->layout == LAYOUT_HALF) row = (((UINT64)width + (f->format == FCC_('N', 'V', '1', '1') ? 3 : 1)) & ~(UINT64)(f->format == FCC_('N', 'V', '1', '1') ? 3 : 1)) * f->bytes;
  else if (f->format == D3DFMT_L8 || f->format == D3DFMT_L16 || f->format == D3DFMT_D16) row = (UINT64)width * f->bytes;
  else row = video_stride(f, width);
  if (row > 0x7fffffffu || (width && !row)) return E_INVALIDARG;
  const DWORD bytes = video_picture_bytes(f, (DWORD)row, height);
  if (!bytes && row && height) return E_INVALIDARG;
  *size = bytes;
  return S_OK;
}
/* The size of a picture whose rows have the format's own stride for that width. */
EXPORT HRESULT WINAPI MFGetPlaneSize(DWORD format, DWORD width, DWORD height, DWORD *size) {
  if (!size) return E_INVALIDARG;
  *size = 0;
  const VideoFormat *f = video_format_of(format);
  if (!f) return MF_E_INVALIDMEDIATYPE;
  const DWORD stride = video_stride(f, width);
  const DWORD bytes = video_picture_bytes(f, stride, height);
  if ((width && !stride) || (stride && height && !bytes)) return E_INVALIDARG;
  *size = bytes;
  return S_OK;
}
/* The size of the picture a BITMAPINFOHEADER describes. `known` says whether the format is one this function can compute; for the others the header's own
 * biSizeImage is the answer. */
EXPORT HRESULT WINAPI MFCalculateBitmapImageSize(const BITMAPINFOHEADER *header, UINT32 header_bytes, UINT32 *size, BOOL *known) {
  if (!header || !size || header_bytes < sizeof *header) return E_INVALIDARG;
  *size = 0;
  if (known) *known = FALSE;
  const DWORD height = header->biHeight < 0 ? 0 - (DWORD)header->biHeight : (DWORD)header->biHeight;
  if (header->biWidth < 0) return E_INVALIDARG;
  if (header->biCompression == BI_RGB || header->biCompression == BI_BITFIELDS) {
    const UINT64 row = (((UINT64)(DWORD)header->biWidth * header->biBitCount + 31) & ~(UINT64)31) / 8, bytes = row * height;
    if (bytes > 0xffffffffu) return E_INVALIDARG;
    *size = (UINT32)bytes;
    if (known) *known = TRUE;
    return S_OK;
  }
  const VideoFormat *f = video_format_of(header->biCompression);
  if (f) {
    const GUID subtype = subtype_of_format(f->format);
    const HRESULT hr = MFCalculateImageSize(&subtype, (UINT32)header->biWidth, height, size);
    if (SUCCEEDED(hr) && known) *known = TRUE;
    return hr;
  }
  *size = header->biSizeImage;
  return S_OK;
}
EXPORT BOOL WINAPI MFIsFormatYUV(DWORD format) {
  const VideoFormat *f = video_format_of(format);
  return f && f->yuv;
}
/* The FOURCC or D3DFORMAT of a video format structure when it is an uncompressed format, else 0 (D3DFMT_UNKNOWN). */
EXPORT DWORD WINAPI MFGetUncompressedVideoFormat(const MFVIDEOFORMAT *format) {
  if (!format) return 0;
  const VideoFormat *f = video_format_of_subtype(&format->guidFormat);
  return f ? f->format : 0;
}
/* Copies `lines` rows of `width_bytes` bytes between two pictures whose strides may differ (and be negative: a picture that is stored bottom-up). */
EXPORT HRESULT WINAPI MFCopyImage(BYTE *dest, LONG dest_stride, const BYTE *source, LONG source_stride, DWORD width_bytes, DWORD lines) {
  if (!dest || !source) return E_INVALIDARG;
  for (DWORD line = 0; line < lines; ++line) {
    memcpy(dest, source, width_bytes);
    dest += dest_stride;
    source += source_stride;
  }
  return S_OK;
}

/* ---- Frame rates: the durations Windows gives the rates of broadcast video, which are not what the division gives ---- */
static const struct { UINT32 numerator, denominator; UINT64 duration; } kFrameRates[] = {
  {24000, 1001, 417188}, {24, 1, 416667}, {25, 1, 400000}, {30000, 1001, 333667}, {30, 1, 333333}, {50, 1, 200000}, {60000, 1001, 166833}, {60, 1, 166667},
};
/* The average duration of a frame (100 ns units) at numerator/denominator frames a second. */
EXPORT HRESULT WINAPI MFFrameRateToAverageTimePerFrame(UINT32 numerator, UINT32 denominator, UINT64 *average) {
  if (!average) return E_POINTER;
  *average = 0;
  for (SIZE_T i = 0; i < sizeof kFrameRates / sizeof kFrameRates[0]; ++i)
    if (kFrameRates[i].numerator == numerator && kFrameRates[i].denominator == denominator) { *average = kFrameRates[i].duration; return S_OK; }
  if (numerator) *average = (UINT64)denominator * 10000000ull / numerator;
  return S_OK;
}
static UINT64 gcd64(UINT64 a, UINT64 b) {
  while (b) { const UINT64 r = a % b; a = b; b = r; }
  return a;
}
EXPORT HRESULT WINAPI MFAverageTimePerFrameToFrameRate(UINT64 average, UINT32 *numerator, UINT32 *denominator) {
  if (!numerator || !denominator) return E_POINTER;
  *numerator = *denominator = 0;
  for (SIZE_T i = 0; i < sizeof kFrameRates / sizeof kFrameRates[0]; ++i)
    if (kFrameRates[i].duration == average) { *numerator = kFrameRates[i].numerator; *denominator = kFrameRates[i].denominator; return S_OK; }
  if (average) {
    const UINT64 divisor = gcd64(10000000ull, average);
    if (average / divisor <= 0xffffffffu) { *numerator = (UINT32)(10000000ull / divisor); *denominator = (UINT32)(average / divisor); }
  }
  return S_OK;
}

/* ---- The format maps between Direct3D 9 (D3DFORMAT or FOURCC) and DXGI ---- */
static const struct { DWORD d3d9; DXGI_FORMAT dxgi; } kDxgiFormats[] = {
  {D3DFMT_A32B32G32R32F, DXGI_FORMAT_R32G32B32A32_FLOAT}, {D3DFMT_A16B16G16R16F, DXGI_FORMAT_R16G16B16A16_FLOAT}, {D3DFMT_A16B16G16R16, DXGI_FORMAT_R16G16B16A16_UNORM},
  {D3DFMT_Q16W16V16U16, DXGI_FORMAT_R16G16B16A16_SNORM}, {D3DFMT_G32R32F, DXGI_FORMAT_R32G32_FLOAT}, {D3DFMT_A2B10G10R10, DXGI_FORMAT_R10G10B10A2_UNORM},
  {D3DFMT_Q8W8V8U8, DXGI_FORMAT_R8G8B8A8_SNORM}, {D3DFMT_G16R16F, DXGI_FORMAT_R16G16_FLOAT}, {D3DFMT_G16R16, DXGI_FORMAT_R16G16_UNORM},
  {D3DFMT_V16U16, DXGI_FORMAT_R16G16_SNORM}, {D3DFMT_D32F_LOCKABLE, DXGI_FORMAT_D32_FLOAT}, {D3DFMT_R32F, DXGI_FORMAT_R32_FLOAT},
  {D3DFMT_D24S8, DXGI_FORMAT_D24_UNORM_S8_UINT}, {D3DFMT_A8L8, DXGI_FORMAT_R8G8_UNORM}, {D3DFMT_V8U8, DXGI_FORMAT_R8G8_SNORM}, {D3DFMT_R16F, DXGI_FORMAT_R16_FLOAT},
  {D3DFMT_L16, DXGI_FORMAT_R16_UNORM}, {D3DFMT_L8, DXGI_FORMAT_R8_UNORM}, {D3DFMT_A8, DXGI_FORMAT_A8_UNORM}, {D3DFMT_DXT1, DXGI_FORMAT_BC1_UNORM},
  {D3DFMT_DXT2, DXGI_FORMAT_BC2_UNORM}, {D3DFMT_DXT4, DXGI_FORMAT_BC3_UNORM}, {D3DFMT_A8R8G8B8, DXGI_FORMAT_B8G8R8A8_UNORM}, {D3DFMT_X8R8G8B8, DXGI_FORMAT_B8G8R8X8_UNORM},
  {D3DFMT_A8B8G8R8, DXGI_FORMAT_R8G8B8A8_UNORM}, {D3DFMT_R5G6B5, DXGI_FORMAT_B5G6R5_UNORM}, {D3DFMT_A1R5G5B5, DXGI_FORMAT_B5G5R5A1_UNORM},
  {D3DFMT_A4R4G4B4, DXGI_FORMAT_B4G4R4A4_UNORM}, {D3DFMT_A8P8, DXGI_FORMAT_A8P8}, {D3DFMT_P8, DXGI_FORMAT_P8},
  {FCC_('A', 'Y', 'U', 'V'), DXGI_FORMAT_AYUV}, {FCC_('Y', '4', '1', '0'), DXGI_FORMAT_Y410}, {FCC_('Y', '4', '1', '6'), DXGI_FORMAT_Y416},
  {FCC_('N', 'V', '1', '2'), DXGI_FORMAT_NV12}, {FCC_('P', '0', '1', '0'), DXGI_FORMAT_P010}, {FCC_('P', '0', '1', '6'), DXGI_FORMAT_P016},
  {FCC_('4', '2', '0', 'O'), DXGI_FORMAT_420_OPAQUE}, {FCC_('Y', 'U', 'Y', '2'), DXGI_FORMAT_YUY2}, {FCC_('Y', '2', '1', '0'), DXGI_FORMAT_Y210},
  {FCC_('Y', '2', '1', '6'), DXGI_FORMAT_Y216}, {FCC_('N', 'V', '1', '1'), DXGI_FORMAT_NV11}, {FCC_('A', 'I', '4', '4'), DXGI_FORMAT_AI44},
  {FCC_('I', 'A', '4', '4'), DXGI_FORMAT_IA44}, {FCC_('P', '2', '0', '8'), DXGI_FORMAT_P208}, {FCC_('V', '2', '0', '8'), DXGI_FORMAT_V208},
  {FCC_('V', '4', '0', '8'), DXGI_FORMAT_V408},
};
EXPORT DXGI_FORMAT WINAPI MFMapDX9FormatToDXGIFormat(DWORD format) {
  for (SIZE_T i = 0; i < sizeof kDxgiFormats / sizeof kDxgiFormats[0]; ++i)
    if (kDxgiFormats[i].d3d9 == format) return kDxgiFormats[i].dxgi;
  return DXGI_FORMAT_UNKNOWN;
}
/* (the typeless and sRGB forms of a DXGI format are the same Direct3D 9 format) */
EXPORT DWORD WINAPI MFMapDXGIFormatToDX9Format(DXGI_FORMAT format) {
  switch (format) {
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: case DXGI_FORMAT_B8G8R8A8_TYPELESS: format = DXGI_FORMAT_B8G8R8A8_UNORM; break;
    case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB: case DXGI_FORMAT_B8G8R8X8_TYPELESS: format = DXGI_FORMAT_B8G8R8X8_UNORM; break;
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: case DXGI_FORMAT_R8G8B8A8_TYPELESS: format = DXGI_FORMAT_R8G8B8A8_UNORM; break;
    case DXGI_FORMAT_BC1_UNORM_SRGB: format = DXGI_FORMAT_BC1_UNORM; break;
    case DXGI_FORMAT_BC2_UNORM_SRGB: format = DXGI_FORMAT_BC2_UNORM; break;
    case DXGI_FORMAT_BC3_UNORM_SRGB: format = DXGI_FORMAT_BC3_UNORM; break;
    default: break;
  }
  for (SIZE_T i = 0; i < sizeof kDxgiFormats / sizeof kDxgiFormats[0]; ++i)
    if (kDxgiFormats[i].dxgi == format) return kDxgiFormats[i].d3d9;
  return 0;
}

/* ---- The colour description of DXVA (DXVA2_ExtendedFormat as a number): the sample format in bits 0-7, then chroma siting (4 bits), nominal range (3),
 * transfer matrix (3), lighting (4), primaries (5) and transfer function (5) ---- */
EXPORT HRESULT WINAPI MFConvertColorInfoToDXVA(DWORD *dxva, const MFVIDEOFORMAT *format) {
  if (!dxva || !format) return E_INVALIDARG;
  const MFVideoInfo *v = &format->videoInfo;
  DWORD sample = 0;      /* DXVA2_SampleUnknown */
  switch (v->InterlaceMode) {
    case MFVideoInterlace_Progressive: sample = 2; break;
    case MFVideoInterlace_FieldInterleavedUpperFirst: sample = 3; break;
    case MFVideoInterlace_FieldInterleavedLowerFirst: sample = 4; break;
    case MFVideoInterlace_FieldSingleUpper: sample = 5; break;
    case MFVideoInterlace_FieldSingleLower: sample = 6; break;
    default: break;
  }
  *dxva = sample | ((DWORD)v->SourceChromaSubsampling & 15) << 8 | ((DWORD)v->NominalRange & 7) << 12 | ((DWORD)v->TransferMatrix & 7) << 15 |
          ((DWORD)v->SourceLighting & 15) << 18 | ((DWORD)v->ColorPrimaries & 31) << 22 | ((DWORD)v->TransferFunction & 31) << 27;
  return S_OK;
}
EXPORT HRESULT WINAPI MFConvertColorInfoFromDXVA(MFVIDEOFORMAT *format, DWORD dxva) {
  if (!format) return E_INVALIDARG;
  MFVideoInfo *v = &format->videoInfo;
  static const MFVideoInterlaceMode kModes[] = {MFVideoInterlace_Unknown, MFVideoInterlace_Unknown, MFVideoInterlace_Progressive, MFVideoInterlace_FieldInterleavedUpperFirst,
                                                MFVideoInterlace_FieldInterleavedLowerFirst, MFVideoInterlace_FieldSingleUpper, MFVideoInterlace_FieldSingleLower};
  const DWORD sample = dxva & 255;
  if (sample < sizeof kModes / sizeof kModes[0] && kModes[sample] != MFVideoInterlace_Unknown) v->InterlaceMode = kModes[sample];
  v->SourceChromaSubsampling = (dxva >> 8) & 15;
  v->NominalRange = (dxva >> 12) & 7;
  v->TransferMatrix = (dxva >> 15) & 7;
  v->SourceLighting = (dxva >> 18) & 15;
  v->ColorPrimaries = (dxva >> 22) & 31;
  v->TransferFunction = (dxva >> 27) & 31;
  return S_OK;
}

/* ---- The media type object ---- */

typedef struct MediaType {
  Face type, video, audio;      /* IMFMediaType, IMFVideoMediaType, IMFAudioMediaType */
  LONG ref;
  AttrStore store;
  /* What GetVideoFormat and GetAudioFormat handed out: theirs until the next call or the type's end (under the store's lock). */
  MFVIDEOFORMAT *video_format;
  WAVEFORMATEX *audio_format;
} MediaType;

EXPORT HRESULT WINAPI MFCreateAMMediaTypeFromMFMediaType(IMFMediaType *type, GUID format_type, AM_MEDIA_TYPE **am_type);
EXPORT HRESULT WINAPI MFCreateMFVideoFormatFromMFMediaType(IMFMediaType *type, MFVIDEOFORMAT **format, UINT32 *size);
EXPORT HRESULT WINAPI MFCreateWaveFormatExFromMFMediaType(IMFMediaType *type, WAVEFORMATEX **format, UINT32 *size, UINT32 flags);
static HRESULT am_type_from_media_type(IMFMediaType *type, const GUID *format_type, const LONG *stride, AM_MEDIA_TYPE *am);

static MediaType *mediatype_of(void *iface) { return ((Face *)iface)->owner; }

/* IMFVideoMediaType and IMFAudioMediaType are there for a type whose major type says so at the time of asking, as in Windows. */
static HRESULT WINAPI mediatype_QueryInterface(IMFMediaType *iface, REFIID riid, void **out) {
  MediaType *me = mediatype_of(iface);
  GUID major;
  if (!out) return E_POINTER;
  *out = NULL;
  if (guid_equal(riid, &IID_IMFMediaType) || guid_equal(riid, &IID_IMFAttributes) || guid_equal(riid, &IID_IUnknown)) *out = &me->type;
  else if (guid_equal(riid, &IID_IMFVideoMediaType) || guid_equal(riid, &IID_IMFAudioMediaType)) {
    memset(&major, 0, sizeof major);
    attr_GetGUID((IMFAttributes *)&me->type, &MF_MT_MAJOR_TYPE, &major);
    if (guid_equal(riid, &IID_IMFVideoMediaType) && guid_equal(&major, &MFMediaType_Video)) *out = &me->video;
    else if (guid_equal(riid, &IID_IMFAudioMediaType) && guid_equal(&major, &MFMediaType_Audio)) *out = &me->audio;
  }
  if (!*out) return E_NOINTERFACE;
  InterlockedIncrement(&me->ref);
  return S_OK;
}
static ULONG WINAPI mediatype_AddRef(IMFMediaType *iface) { return (ULONG)InterlockedIncrement(&mediatype_of(iface)->ref); }
static ULONG WINAPI mediatype_Release(IMFMediaType *iface) {
  MediaType *me = mediatype_of(iface);
  const LONG ref = InterlockedDecrement(&me->ref);
  if (!ref) {
    CoTaskMemFree(me->video_format);
    CoTaskMemFree(me->audio_format);
    store_destroy(&me->store);
    mf_free(me);
  }
  return (ULONG)ref;
}
static HRESULT WINAPI mediatype_GetMajorType(IMFMediaType *iface, GUID *major) {
  return attr_GetGUID((IMFAttributes *)&mediatype_of(iface)->type, &MF_MT_MAJOR_TYPE, major);
}
/* A format is compressed unless the type says that every sample stands by itself. */
static HRESULT WINAPI mediatype_IsCompressedFormat(IMFMediaType *iface, BOOL *compressed) {
  UINT32 independent = 0;
  if (!compressed) return E_INVALIDARG;
  if (FAILED(attr_GetUINT32((IMFAttributes *)&mediatype_of(iface)->type, &MF_MT_ALL_SAMPLES_INDEPENDENT, &independent))) independent = 0;
  *compressed = !independent;
  return S_OK;
}
/* S_OK when the two types are the same in all four respects the flags name, else S_FALSE with the respects that match. The format data are every attribute
 * of the type with fewer of them but the user data and the frame rate range. */
static HRESULT WINAPI mediatype_IsEqual(IMFMediaType *iface, IMFMediaType *other, DWORD *flags) {
  IMFAttributes *left = (IMFAttributes *)&mediatype_of(iface)->type, *right = (IMFAttributes *)other;
  GUID left_guid, right_guid;
  UINT32 left_count = 0, right_count = 0;
  if (flags) *flags = 0;
  if (!other || !flags) return E_INVALIDARG;
  if (FAILED(IMFAttributes_GetGUID(left, &MF_MT_MAJOR_TYPE, &left_guid)) || FAILED(IMFAttributes_GetGUID(right, &MF_MT_MAJOR_TYPE, &right_guid))) return E_INVALIDARG;
  if (guid_equal(&left_guid, &right_guid)) *flags |= MF_MEDIATYPE_EQUAL_MAJOR_TYPES;
  /* (the subtypes are equal, or neither type has one) */
  const HRESULT left_hr = IMFAttributes_GetGUID(left, &MF_MT_SUBTYPE, &left_guid), right_hr = IMFAttributes_GetGUID(right, &MF_MT_SUBTYPE, &right_guid);
  if ((SUCCEEDED(left_hr) && SUCCEEDED(right_hr) && guid_equal(&left_guid, &right_guid)) || (FAILED(left_hr) && FAILED(right_hr))) *flags |= MF_MEDIATYPE_EQUAL_FORMAT_TYPES;
  IMFAttributes_GetCount(left, &left_count);
  IMFAttributes_GetCount(right, &right_count);
  if (right_count < left_count) {
    IMFAttributes *swap = left;
    left = right;
    right = swap;
    left_count = right_count;
  }
  *flags |= MF_MEDIATYPE_EQUAL_FORMAT_DATA;
  for (UINT32 i = 0; i < left_count; ++i) {
    PROPVARIANT value;
    GUID key;
    BOOL same = FALSE;
    memset(&value, 0, sizeof value);
    if (FAILED(IMFAttributes_GetItemByIndex(left, i, &key, &value))) continue;
    if (!guid_equal(&key, &MF_MT_USER_DATA) && !guid_equal(&key, &MF_MT_FRAME_RATE_RANGE_MIN) && !guid_equal(&key, &MF_MT_FRAME_RATE_RANGE_MAX)) {
      IMFAttributes_CompareItem(right, &key, &value, &same);
      if (!same) *flags &= ~(DWORD)MF_MEDIATYPE_EQUAL_FORMAT_DATA;
    }
    PropVariantClear(&value);
    if (!(*flags & MF_MEDIATYPE_EQUAL_FORMAT_DATA)) break;
  }
  /* (the user data are equal, or neither type has any) */
  PROPVARIANT left_data;
  memset(&left_data, 0, sizeof left_data);
  const HRESULT left_user = IMFAttributes_GetItem(left, &MF_MT_USER_DATA, &left_data), right_user = IMFAttributes_GetItem(right, &MF_MT_USER_DATA, NULL);
  BOOL same_user = FAILED(left_user) && FAILED(right_user);
  if (SUCCEEDED(left_user) && SUCCEEDED(right_user)) IMFAttributes_CompareItem(right, &MF_MT_USER_DATA, &left_data, &same_user);
  if (SUCCEEDED(left_user)) PropVariantClear(&left_data);
  if (same_user) *flags |= MF_MEDIATYPE_EQUAL_FORMAT_USER_DATA;
  const DWORD all = MF_MEDIATYPE_EQUAL_MAJOR_TYPES | MF_MEDIATYPE_EQUAL_FORMAT_TYPES | MF_MEDIATYPE_EQUAL_FORMAT_DATA | MF_MEDIATYPE_EQUAL_FORMAT_USER_DATA;
  return *flags == all ? S_OK : S_FALSE;
}
static BOOL representation_known(const GUID *representation) {
  return guid_equal(representation, &AM_MEDIA_TYPE_REPRESENTATION) || guid_equal(representation, &FORMAT_WaveFormatEx) || guid_equal(representation, &FORMAT_VideoInfo) ||
         guid_equal(representation, &FORMAT_VideoInfo2) || guid_equal(representation, &FORMAT_MFVideoFormat);
}
/* Every representation is an AM_MEDIA_TYPE of the task allocator's, with the format block the GUID names (AM_MEDIA_TYPE_REPRESENTATION: the one that fits the
 * major type). */
static HRESULT WINAPI mediatype_GetRepresentation(IMFMediaType *iface, GUID representation, void **data) {
  if (!data) return E_INVALIDARG;
  *data = NULL;
  if (!representation_known(&representation)) return MF_E_UNSUPPORTED_REPRESENTATION;
  return MFCreateAMMediaTypeFromMFMediaType(iface, representation, (AM_MEDIA_TYPE **)data);
}
static HRESULT WINAPI mediatype_FreeRepresentation(IMFMediaType *iface, GUID representation, void *data) {
  AM_MEDIA_TYPE *am = data;
  if (!representation_known(&representation)) return MF_E_UNSUPPORTED_REPRESENTATION;
  if (am) {
    CoTaskMemFree(am->pbFormat);
    CoTaskMemFree(am);
  }
  return S_OK;
}
static const IMFMediaTypeVtbl mediatype_vtbl = {
  mediatype_QueryInterface, mediatype_AddRef, mediatype_Release, ATTR_METHODS(IMFMediaType),
  mediatype_GetMajorType, mediatype_IsCompressedFormat, mediatype_IsEqual, mediatype_GetRepresentation, mediatype_FreeRepresentation,
};

/* The video type's own two methods. The structure GetVideoFormat returns is the type's: it stays until the next call. */
static const MFVIDEOFORMAT *WINAPI videotype_GetVideoFormat(IMFVideoMediaType *iface) {
  MediaType *me = mediatype_of(iface);
  MFVIDEOFORMAT *format = NULL;
  UINT32 size = 0;
  if (FAILED(MFCreateMFVideoFormatFromMFMediaType((IMFMediaType *)&me->type, &format, &size))) format = NULL;
  EnterCriticalSection(&me->store.cs);
  CoTaskMemFree(me->video_format);
  me->video_format = format;
  LeaveCriticalSection(&me->store.cs);
  return format;
}
/* As GetRepresentation, with the stride of the picture given (its sign is the direction of the rows in a VIDEOINFOHEADER's bitmap). */
static HRESULT WINAPI videotype_GetVideoRepresentation(IMFVideoMediaType *iface, GUID representation, void **data, LONG stride) {
  MediaType *me = mediatype_of(iface);
  AM_MEDIA_TYPE *am;
  HRESULT hr;
  if (!data) return E_INVALIDARG;
  *data = NULL;
  if (!representation_known(&representation)) return MF_E_UNSUPPORTED_REPRESENTATION;
  if (!(am = CoTaskMemAlloc(sizeof *am))) return E_OUTOFMEMORY;
  if (FAILED(hr = am_type_from_media_type((IMFMediaType *)&me->type, &representation, &stride, am))) {
    CoTaskMemFree(am);
    return hr;
  }
  *data = am;
  return S_OK;
}
static const IMFVideoMediaTypeVtbl videotype_vtbl = {
  (__typeof__(((IMFVideoMediaTypeVtbl *)0)->QueryInterface))(void (*)(void))mediatype_QueryInterface,
  (__typeof__(((IMFVideoMediaTypeVtbl *)0)->AddRef))(void (*)(void))mediatype_AddRef,
  (__typeof__(((IMFVideoMediaTypeVtbl *)0)->Release))(void (*)(void))mediatype_Release,
  ATTR_METHODS(IMFVideoMediaType),
  (__typeof__(((IMFVideoMediaTypeVtbl *)0)->GetMajorType))(void (*)(void))mediatype_GetMajorType,
  (__typeof__(((IMFVideoMediaTypeVtbl *)0)->IsCompressedFormat))(void (*)(void))mediatype_IsCompressedFormat,
  (__typeof__(((IMFVideoMediaTypeVtbl *)0)->IsEqual))(void (*)(void))mediatype_IsEqual,
  (__typeof__(((IMFVideoMediaTypeVtbl *)0)->GetRepresentation))(void (*)(void))mediatype_GetRepresentation,
  (__typeof__(((IMFVideoMediaTypeVtbl *)0)->FreeRepresentation))(void (*)(void))mediatype_FreeRepresentation,
  videotype_GetVideoFormat, videotype_GetVideoRepresentation,
};
static const WAVEFORMATEX *WINAPI audiotype_GetAudioFormat(IMFAudioMediaType *iface) {
  MediaType *me = mediatype_of(iface);
  WAVEFORMATEX *format = NULL;
  UINT32 size = 0;
  if (FAILED(MFCreateWaveFormatExFromMFMediaType((IMFMediaType *)&me->type, &format, &size, MFWaveFormatExConvertFlag_Normal))) format = NULL;
  EnterCriticalSection(&me->store.cs);
  CoTaskMemFree(me->audio_format);
  me->audio_format = format;
  LeaveCriticalSection(&me->store.cs);
  return format;
}
static const IMFAudioMediaTypeVtbl audiotype_vtbl = {
  (__typeof__(((IMFAudioMediaTypeVtbl *)0)->QueryInterface))(void (*)(void))mediatype_QueryInterface,
  (__typeof__(((IMFAudioMediaTypeVtbl *)0)->AddRef))(void (*)(void))mediatype_AddRef,
  (__typeof__(((IMFAudioMediaTypeVtbl *)0)->Release))(void (*)(void))mediatype_Release,
  ATTR_METHODS(IMFAudioMediaType),
  (__typeof__(((IMFAudioMediaTypeVtbl *)0)->GetMajorType))(void (*)(void))mediatype_GetMajorType,
  (__typeof__(((IMFAudioMediaTypeVtbl *)0)->IsCompressedFormat))(void (*)(void))mediatype_IsCompressedFormat,
  (__typeof__(((IMFAudioMediaTypeVtbl *)0)->IsEqual))(void (*)(void))mediatype_IsEqual,
  (__typeof__(((IMFAudioMediaTypeVtbl *)0)->GetRepresentation))(void (*)(void))mediatype_GetRepresentation,
  (__typeof__(((IMFAudioMediaTypeVtbl *)0)->FreeRepresentation))(void (*)(void))mediatype_FreeRepresentation,
  audiotype_GetAudioFormat,
};

EXPORT HRESULT WINAPI MFCreateMediaType(IMFMediaType **type) {
  if (!type) return E_INVALIDARG;
  *type = NULL;
  MediaType *me = mf_calloc(sizeof *me);
  if (!me) return E_OUTOFMEMORY;
  me->ref = 1;
  store_init(&me->store);
  me->type = (Face){&mediatype_vtbl, &me->store, me};
  me->video = (Face){&videotype_vtbl, &me->store, me};
  me->audio = (Face){&audiotype_vtbl, &me->store, me};
  *type = (IMFMediaType *)&me->type;
  return S_OK;
}

/* ---- Small readers of a media type that may be the program's own object ---- */
static UINT32 type_u32(IMFMediaType *type, REFGUID key, UINT32 fallback) {
  UINT32 value;
  return SUCCEEDED(IMFMediaType_GetUINT32(type, key, &value)) ? value : fallback;
}
static UINT64 type_u64(IMFMediaType *type, REFGUID key, UINT64 fallback) {
  UINT64 value;
  return SUCCEEDED(IMFMediaType_GetUINT64(type, key, &value)) ? value : fallback;
}
static BOOL type_area(IMFMediaType *type, REFGUID key, MFVideoArea *area) {
  UINT32 size = 0;
  memset(area, 0, sizeof *area);
  return SUCCEEDED(IMFMediaType_GetBlob(type, key, (UINT8 *)area, sizeof *area, &size)) && size == sizeof *area;
}

/* A full type matches a partial one when it has every attribute of the partial one with the same value. */
EXPORT BOOL WINAPI MFCompareFullToPartialMediaType(IMFMediaType *full, IMFMediaType *partial) {
  GUID major;
  BOOL result = FALSE;
  if (!full || !partial) return FALSE;
  if (FAILED(IMFMediaType_GetMajorType(partial, &major))) return FALSE;
  if (FAILED(IMFMediaType_Compare(partial, (IMFAttributes *)full, MF_ATTRIBUTES_MATCH_OUR_ITEMS, &result))) return FALSE;
  return result;
}
/* A type of another major type and subtype that carries the original one (MF_MT_WRAPPED_TYPE): how a protected stream's type travels. */
EXPORT HRESULT WINAPI MFWrapMediaType(IMFMediaType *original, REFGUID major, REFGUID subtype, IMFMediaType **wrapper) {
  IMFMediaType *type;
  HRESULT hr;
  if (!original || !major || !subtype || !wrapper) return E_INVALIDARG;
  *wrapper = NULL;
  if (FAILED(hr = MFCreateMediaType(&type))) return hr;
  if (SUCCEEDED(hr = IMFMediaType_SetGUID(type, &MF_MT_MAJOR_TYPE, major)) && SUCCEEDED(hr = IMFMediaType_SetGUID(type, &MF_MT_SUBTYPE, subtype)) &&
      SUCCEEDED(hr = IMFMediaType_SetUnknown(type, &MF_MT_WRAPPED_TYPE, (IUnknown *)original))) {
    *wrapper = type;
    return S_OK;
  }
  IMFMediaType_Release(type);
  return hr;
}
EXPORT HRESULT WINAPI MFUnwrapMediaType(IMFMediaType *wrapper, IMFMediaType **original) {
  if (!wrapper || !original) return E_INVALIDARG;
  *original = NULL;
  return IMFMediaType_GetUnknown(wrapper, &MF_MT_WRAPPED_TYPE, &IID_IMFMediaType, (void **)original);
}

/* ---- Audio: WAVEFORMATEX ---- */

static BOOL audio_subtype_is_tag(const GUID *subtype) {
  return memcmp(&subtype->Data2, &MFAudioFormat_Base.Data2, sizeof(GUID) - sizeof(DWORD)) == 0 && subtype->Data1 <= 0xffff && subtype->Data1 != WAVE_FORMAT_EXTENSIBLE;
}
/* The speakers of a stream of `channels` channels when nothing says otherwise: what Windows assumes. */
static DWORD default_channel_mask(UINT32 channels) {
  static const DWORD kMasks[] = {0, SPEAKER_FRONT_CENTER, SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT, SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER,
                                 KSAUDIO_SPEAKER_QUAD, KSAUDIO_SPEAKER_QUAD | SPEAKER_FRONT_CENTER, KSAUDIO_SPEAKER_5POINT1, KSAUDIO_SPEAKER_5POINT1 | SPEAKER_BACK_CENTER,
                                 KSAUDIO_SPEAKER_7POINT1};
  return channels < sizeof kMasks / sizeof kMasks[0] ? kMasks[channels] : 0;
}

/* The type gets the attributes of the wave format in place of its own. `size` is the bytes the caller has at `format`: the structure and the cbSize bytes
 * after it must be inside (a PCM format may be the 16 bytes of a PCMWAVEFORMAT, which has no cbSize). */
EXPORT HRESULT WINAPI MFInitMediaTypeFromWaveFormatEx(IMFMediaType *type, const WAVEFORMATEX *format, UINT32 size) {
  const WAVEFORMATEXTENSIBLE *extensible = (const WAVEFORMATEXTENSIBLE *)format;
  GUID subtype;
  UINT32 extra = 0;
  HRESULT hr;
  if (!type || !format) return E_INVALIDARG;
  if (size < sizeof(PCMWAVEFORMAT)) return E_INVALIDARG;
  if (size >= sizeof(WAVEFORMATEX)) {
    extra = format->cbSize;
    if (extra > size - sizeof(WAVEFORMATEX)) return E_INVALIDARG;
  } else if (format->wFormatTag != WAVE_FORMAT_PCM) return E_INVALIDARG;
  const BOOL is_extensible = format->wFormatTag == WAVE_FORMAT_EXTENSIBLE && extra >= sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
  if (format->wFormatTag == WAVE_FORMAT_EXTENSIBLE && !is_extensible) return E_INVALIDARG;
  if (is_extensible) subtype = extensible->SubFormat;
  else {
    subtype = MFAudioFormat_Base;
    subtype.Data1 = format->wFormatTag;
  }
  if (FAILED(hr = IMFMediaType_DeleteAllItems(type))) return hr;
  hr = IMFMediaType_SetGUID(type, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
  if (SUCCEEDED(hr)) hr = IMFMediaType_SetGUID(type, &MF_MT_SUBTYPE, &subtype);
  if (SUCCEEDED(hr) && format->nChannels) hr = IMFMediaType_SetUINT32(type, &MF_MT_AUDIO_NUM_CHANNELS, format->nChannels);
  if (SUCCEEDED(hr) && format->nSamplesPerSec) hr = IMFMediaType_SetUINT32(type, &MF_MT_AUDIO_SAMPLES_PER_SECOND, format->nSamplesPerSec);
  if (SUCCEEDED(hr) && format->nAvgBytesPerSec) hr = IMFMediaType_SetUINT32(type, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND, format->nAvgBytesPerSec);
  if (SUCCEEDED(hr) && format->nBlockAlign) hr = IMFMediaType_SetUINT32(type, &MF_MT_AUDIO_BLOCK_ALIGNMENT, format->nBlockAlign);
  if (SUCCEEDED(hr) && format->wBitsPerSample) hr = IMFMediaType_SetUINT32(type, &MF_MT_AUDIO_BITS_PER_SAMPLE, format->wBitsPerSample);
  if (SUCCEEDED(hr) && is_extensible) {
    if (extensible->dwChannelMask) hr = IMFMediaType_SetUINT32(type, &MF_MT_AUDIO_CHANNEL_MASK, extensible->dwChannelMask);
    /* (the union is the valid bits of a sample for the formats that have bits, the samples of a block for the compressed ones) */
    if (SUCCEEDED(hr) && extensible->Samples.wValidBitsPerSample) {
      hr = IMFMediaType_SetUINT32(type, format->wBitsPerSample ? &MF_MT_AUDIO_VALID_BITS_PER_SAMPLE : &MF_MT_AUDIO_SAMPLES_PER_BLOCK, extensible->Samples.wValidBitsPerSample);
    }
  } else if (SUCCEEDED(hr)) {
    hr = IMFMediaType_SetUINT32(type, &MF_MT_AUDIO_PREFER_WAVEFORMATEX, 1);
  }
  if (SUCCEEDED(hr) && (guid_equal(&subtype, &MFAudioFormat_PCM) || guid_equal(&subtype, &MFAudioFormat_Float))) hr = IMFMediaType_SetUINT32(type, &MF_MT_ALL_SAMPLES_INDEPENDENT, 1);
  /* The bytes after the structure are the codec's own (for an extensible format, what follows the extension). AAC's begin with the fields of HEAACWAVEINFO. */
  const UINT32 skip = is_extensible ? sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX) : 0;
  if (SUCCEEDED(hr) && extra > skip) hr = IMFMediaType_SetBlob(type, &MF_MT_USER_DATA, (const UINT8 *)(format + 1) + skip, extra - skip);
  if (SUCCEEDED(hr) && guid_equal(&subtype, &MFAudioFormat_AAC) && !is_extensible && extra >= sizeof(HEAACWAVEINFO) - sizeof(WAVEFORMATEX)) {
    const HEAACWAVEINFO *aac = (const HEAACWAVEINFO *)format;
    hr = IMFMediaType_SetUINT32(type, &MF_MT_AAC_PAYLOAD_TYPE, aac->wPayloadType);
    if (SUCCEEDED(hr)) hr = IMFMediaType_SetUINT32(type, &MF_MT_AAC_AUDIO_PROFILE_LEVEL_INDICATION, aac->wAudioProfileLevelIndication);
  }
  return hr;
}

/* A wave format of the task allocator's for an audio type. MFWaveFormatExConvertFlag_Normal gives a WAVEFORMATEX when the type fits one (its subtype is a
 * format tag, at most two channels in the default places, every bit of a sample valid) or says it prefers one, else a WAVEFORMATEXTENSIBLE;
 * MFWaveFormatExConvertFlag_ForceExtensible always the latter. */
EXPORT HRESULT WINAPI MFCreateWaveFormatExFromMFMediaType(IMFMediaType *type, WAVEFORMATEX **format, UINT32 *size, UINT32 flags) {
  GUID major, subtype;
  UINT32 user_bytes = 0;
  HRESULT hr;
  if (!type || !format) return E_INVALIDARG;
  *format = NULL;
  if (size) *size = 0;
  if (flags != MFWaveFormatExConvertFlag_Normal && flags != MFWaveFormatExConvertFlag_ForceExtensible) return E_INVALIDARG;
  if (FAILED(hr = IMFMediaType_GetGUID(type, &MF_MT_MAJOR_TYPE, &major))) return hr;
  if (!guid_equal(&major, &MFMediaType_Audio)) return E_INVALIDARG;
  if (FAILED(hr = IMFMediaType_GetGUID(type, &MF_MT_SUBTYPE, &subtype))) return hr;
  if (FAILED(hr = IMFMediaType_GetBlobSize(type, &MF_MT_USER_DATA, &user_bytes))) {
    if (hr != MF_E_ATTRIBUTENOTFOUND) return hr;
    user_bytes = 0;
  }
  const UINT32 channels = type_u32(type, &MF_MT_AUDIO_NUM_CHANNELS, 0), bits = type_u32(type, &MF_MT_AUDIO_BITS_PER_SAMPLE, 0);
  const UINT32 valid_bits = type_u32(type, &MF_MT_AUDIO_VALID_BITS_PER_SAMPLE, bits), mask = type_u32(type, &MF_MT_AUDIO_CHANNEL_MASK, 0);
  BOOL extensible = flags == MFWaveFormatExConvertFlag_ForceExtensible || !audio_subtype_is_tag(&subtype);
  if (!extensible && !type_u32(type, &MF_MT_AUDIO_PREFER_WAVEFORMATEX, 0))
    extensible = channels > 2 || valid_bits != bits || (mask && mask != default_channel_mask(channels));
  const UINT32 extension = extensible ? sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX) : 0;
  if (user_bytes > 0xffffu - extension) return E_INVALIDARG;      /* (cbSize is 16 bits) */
  const UINT32 total = sizeof(WAVEFORMATEX) + extension + user_bytes;
  WAVEFORMATEXTENSIBLE *out = CoTaskMemAlloc(total);
  if (!out) return E_OUTOFMEMORY;
  memset(out, 0, total);
  out->Format.wFormatTag = extensible ? WAVE_FORMAT_EXTENSIBLE : (WORD)subtype.Data1;
  out->Format.nChannels = (WORD)channels;
  out->Format.nSamplesPerSec = type_u32(type, &MF_MT_AUDIO_SAMPLES_PER_SECOND, 0);
  out->Format.nAvgBytesPerSec = type_u32(type, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 0);
  out->Format.nBlockAlign = (WORD)type_u32(type, &MF_MT_AUDIO_BLOCK_ALIGNMENT, 0);
  out->Format.wBitsPerSample = (WORD)bits;
  out->Format.cbSize = (WORD)(extension + user_bytes);
  if (extensible) {
    out->SubFormat = subtype;
    out->Samples.wValidBitsPerSample = (WORD)(bits ? valid_bits : type_u32(type, &MF_MT_AUDIO_SAMPLES_PER_BLOCK, 0));
    out->dwChannelMask = mask ? mask : default_channel_mask(channels);
  }
  if (user_bytes && FAILED(hr = IMFMediaType_GetBlob(type, &MF_MT_USER_DATA, (UINT8 *)out + sizeof(WAVEFORMATEX) + extension, user_bytes, NULL))) {
    CoTaskMemFree(out);
    return hr;
  }
  *format = &out->Format;
  if (size) *size = total;
  return S_OK;
}

EXPORT HRESULT WINAPI MFCreateAudioMediaType(const WAVEFORMATEX *format, IMFAudioMediaType **type) {
  IMFMediaType *created;
  HRESULT hr;
  if (!type) return E_INVALIDARG;
  *type = NULL;
  if (!format) return E_INVALIDARG;
  if (FAILED(hr = MFCreateMediaType(&created))) return hr;
  /* (the caller's structure is as long as its tag and cbSize say: there is no size to check it against) */
  const UINT32 size = format->wFormatTag == WAVE_FORMAT_PCM ? sizeof(PCMWAVEFORMAT) : sizeof(WAVEFORMATEX) + format->cbSize;
  if (SUCCEEDED(hr = MFInitMediaTypeFromWaveFormatEx(created, format, size))) hr = IMFMediaType_QueryInterface(created, &IID_IMFAudioMediaType, (void **)type);
  IMFMediaType_Release(created);
  return hr;
}

/* ---- Video: one description that every format structure is read into and written from ---- */

typedef struct VideoDescription {
  GUID subtype;
  DWORD width, height;
  BOOL top_down;      /* the rows of an RGB picture run from the top (a negative biHeight) */
  RECT source;
  DWORD bit_rate, bit_error_rate;
  UINT64 frame_duration;
  DWORD interlace_flags, copy_protect, aspect_x, aspect_y, control_flags;      /* VIDEOINFOHEADER2's */
  BOOL has_header2;
  WORD bit_count;
  DWORD compression, image_bytes;
  const BYTE *extra;      /* what follows the BITMAPINFOHEADER: colour masks, a palette, the codec's data */
  SIZE_T extra_bytes;
} VideoDescription;

static HRESULT set_area(IMFMediaType *type, REFGUID key, const RECT *rect) {
  MFVideoArea area;
  memset(&area, 0, sizeof area);
  area.OffsetX.value = (short)rect->left;
  area.OffsetY.value = (short)rect->top;
  area.Area.cx = rect->right - rect->left;
  area.Area.cy = rect->bottom - rect->top;
  return IMFMediaType_SetBlob(type, key, (const UINT8 *)&area, sizeof area);
}
/* What every uncompressed video type says about its samples: the default stride (negative for rows that run from the bottom), that each sample is a whole
 * picture of one size, and that size. */
static HRESULT set_uncompressed_attributes(IMFMediaType *type, const GUID *subtype, DWORD width, DWORD height, BOOL top_down) {
  const VideoFormat *f = video_format_of_subtype(subtype);
  UINT32 bytes = 0;
  HRESULT hr = S_OK;
  if (!f) return S_OK;
  const DWORD stride = video_stride(f, width);
  if (stride) hr = IMFMediaType_SetUINT32(type, &MF_MT_DEFAULT_STRIDE, (UINT32)(f->bottom_up && !top_down ? -(LONG)stride : (LONG)stride));
  if (SUCCEEDED(hr)) hr = IMFMediaType_SetUINT32(type, &MF_MT_ALL_SAMPLES_INDEPENDENT, 1);
  if (SUCCEEDED(hr)) hr = IMFMediaType_SetUINT32(type, &MF_MT_FIXED_SIZE_SAMPLES, 1);
  if (SUCCEEDED(hr) && SUCCEEDED(MFCalculateImageSize(subtype, width, height, &bytes)) && bytes) hr = IMFMediaType_SetUINT32(type, &MF_MT_SAMPLE_SIZE, bytes);
  return hr;
}
/* The subtype a bitmap header names when the caller gave none. */
static BOOL subtype_of_bitmap(const BITMAPINFOHEADER *header, GUID *subtype) {
  DWORD format = 0;
  if (header->biCompression == BI_RGB) {
    switch (header->biBitCount) {
      case 8: format = D3DFMT_P8; break;
      case 16: format = D3DFMT_X1R5G5B5; break;
      case 24: format = D3DFMT_R8G8B8; break;
      case 32: format = D3DFMT_X8R8G8B8; break;
      default: return FALSE;
    }
  } else if (header->biCompression == BI_BITFIELDS) {
    switch (header->biBitCount) {
      case 16: format = D3DFMT_R5G6B5; break;
      case 32: format = D3DFMT_X8R8G8B8; break;
      default: return FALSE;
    }
  } else format = header->biCompression;
  *subtype = subtype_of_format(format);
  return TRUE;
}
/* The fields of a description that a bitmap header gives. `available` is the bytes the caller has from the header on. */
static HRESULT describe_bitmap(VideoDescription *d, const BITMAPINFOHEADER *header, SIZE_T available, const GUID *subtype) {
  if (available < sizeof *header || header->biSize < sizeof *header || header->biWidth < 0) return E_INVALIDARG;
  d->width = (DWORD)header->biWidth;
  d->height = header->biHeight < 0 ? 0 - (DWORD)header->biHeight : (DWORD)header->biHeight;
  d->top_down = header->biHeight < 0;
  d->bit_count = header->biBitCount;
  d->compression = header->biCompression;
  d->image_bytes = header->biSizeImage;
  d->extra = (const BYTE *)(header + 1);
  d->extra_bytes = available - sizeof *header;
  if (subtype) d->subtype = *subtype;
  else if (!subtype_of_bitmap(header, &d->subtype)) return MF_E_INVALIDMEDIATYPE;
  /* (DirectShow's identifiers of the RGB formats become Media Foundation's) */
  const VideoFormat *f = video_format_of_subtype(&d->subtype);
  if (f && !subtype_is_fourcc_family(&d->subtype)) d->subtype = subtype_of_format(f->format);
  return S_OK;
}
static MFVideoInterlaceMode interlace_mode_of_flags(DWORD flags) {
  if (!(flags & AMINTERLACE_IsInterlaced)) return MFVideoInterlace_Progressive;
  if (flags & AMINTERLACE_1FieldPerSample) return flags & AMINTERLACE_Field1First ? MFVideoInterlace_FieldSingleUpper : MFVideoInterlace_FieldSingleLower;
  if ((flags & AMINTERLACE_DisplayModeMask) == AMINTERLACE_DisplayModeBobOrWeave) return MFVideoInterlace_MixedInterlaceOrProgressive;
  return flags & AMINTERLACE_Field1First ? MFVideoInterlace_FieldInterleavedUpperFirst : MFVideoInterlace_FieldInterleavedLowerFirst;
}
static DWORD interlace_flags_of_mode(UINT32 mode) {
  switch (mode) {
    case MFVideoInterlace_FieldInterleavedUpperFirst: return AMINTERLACE_IsInterlaced | AMINTERLACE_Field1First | AMINTERLACE_FieldPatBothRegular | AMINTERLACE_DisplayModeBobOnly;
    case MFVideoInterlace_FieldInterleavedLowerFirst: return AMINTERLACE_IsInterlaced | AMINTERLACE_FieldPatBothRegular | AMINTERLACE_DisplayModeBobOnly;
    case MFVideoInterlace_FieldSingleUpper: return AMINTERLACE_IsInterlaced | AMINTERLACE_1FieldPerSample | AMINTERLACE_Field1First;
    case MFVideoInterlace_FieldSingleLower: return AMINTERLACE_IsInterlaced | AMINTERLACE_1FieldPerSample;
    case MFVideoInterlace_MixedInterlaceOrProgressive: return AMINTERLACE_IsInterlaced | AMINTERLACE_FieldPatBothRegular | AMINTERLACE_DisplayModeBobOrWeave;
    default: return 0;
  }
}
/* The type gets the attributes of the description in place of its own. */
static HRESULT media_type_from_description(IMFMediaType *type, const VideoDescription *d) {
  UINT32 numerator = 0, denominator = 0;
  HRESULT hr;
  if (FAILED(hr = IMFMediaType_DeleteAllItems(type))) return hr;
  hr = IMFMediaType_SetGUID(type, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
  if (SUCCEEDED(hr)) hr = IMFMediaType_SetGUID(type, &MF_MT_SUBTYPE, &d->subtype);
  if (SUCCEEDED(hr)) hr = IMFMediaType_SetUINT64(type, &MF_MT_FRAME_SIZE, (UINT64)d->width << 32 | d->height);
  /* The shape of a pixel: square unless the second header gives the shape of the picture, in which case it is that over the picture's size in pixels. */
  UINT64 par_x = 1, par_y = 1;
  if (d->has_header2 && d->aspect_x && d->aspect_y && d->width && d->height) {
    par_x = (UINT64)d->aspect_x * d->height;
    par_y = (UINT64)d->aspect_y * d->width;
    const UINT64 divisor = gcd64(par_x, par_y);
    par_x /= divisor;
    par_y /= divisor;
    if (par_x > 0xffffffffu || par_y > 0xffffffffu) par_x = par_y = 1;
  }
  if (SUCCEEDED(hr)) hr = IMFMediaType_SetUINT64(type, &MF_MT_PIXEL_ASPECT_RATIO, par_x << 32 | par_y);
  if (SUCCEEDED(hr)) hr = IMFMediaType_SetUINT32(type, &MF_MT_INTERLACE_MODE, d->has_header2 ? interlace_mode_of_flags(d->interlace_flags) : MFVideoInterlace_Progressive);
  if (SUCCEEDED(hr) && d->frame_duration) {
    MFAverageTimePerFrameToFrameRate(d->frame_duration, &numerator, &denominator);
    if (numerator && denominator) hr = IMFMediaType_SetUINT64(type, &MF_MT_FRAME_RATE, (UINT64)numerator << 32 | denominator);
  }
  if (SUCCEEDED(hr) && d->bit_rate) hr = IMFMediaType_SetUINT32(type, &MF_MT_AVG_BITRATE, d->bit_rate);
  if (SUCCEEDED(hr) && d->bit_error_rate) hr = IMFMediaType_SetUINT32(type, &MF_MT_AVG_BIT_ERROR_RATE, d->bit_error_rate);
  if (SUCCEEDED(hr)) hr = set_uncompressed_attributes(type, &d->subtype, d->width, d->height, d->top_down);
  /* (a source rectangle that is not the whole picture is the part to show) */
  const RECT *s = &d->source;
  if (SUCCEEDED(hr) && s->right > s->left && s->bottom > s->top && (s->left || s->top || (DWORD)s->right != d->width || (DWORD)s->bottom != d->height))
    hr = set_area(type, &MF_MT_MINIMUM_DISPLAY_APERTURE, s);
  if (SUCCEEDED(hr) && d->has_header2) {
    if (d->copy_protect & AMCOPYPROTECT_RestrictDuplication) hr = IMFMediaType_SetUINT32(type, &MF_MT_DRM_FLAGS, MFVideoDRMFlag_AnalogProtected);
    if (SUCCEEDED(hr) && (d->control_flags & AMCONTROL_USED)) {
      if (d->control_flags & (AMCONTROL_PAD_TO_4x3 | AMCONTROL_PAD_TO_16x9))
        hr = IMFMediaType_SetUINT32(type, &MF_MT_PAD_CONTROL_FLAGS, d->control_flags & AMCONTROL_PAD_TO_4x3 ? MFVideoPadFlag_PAD_TO_4x3 : MFVideoPadFlag_PAD_TO_16x9);
      if (SUCCEEDED(hr) && (d->control_flags & AMCONTROL_COLORINFO_PRESENT)) {
        /* (the colour description is the DXVA one in the flags' upper bits) */
        static const GUID *const kKeys[] = {&MF_MT_VIDEO_CHROMA_SITING, &MF_MT_VIDEO_NOMINAL_RANGE, &MF_MT_YUV_MATRIX, &MF_MT_VIDEO_LIGHTING, &MF_MT_VIDEO_PRIMARIES,
                                            &MF_MT_TRANSFER_FUNCTION};
        static const BYTE kShifts[] = {8, 12, 15, 18, 22, 27}, kMasks[] = {15, 7, 7, 15, 31, 31};
        for (int i = 0; i < 6 && SUCCEEDED(hr); ++i) {
          const DWORD value = (d->control_flags >> kShifts[i]) & kMasks[i];
          if (value) hr = IMFMediaType_SetUINT32(type, kKeys[i], value);
        }
      }
    }
  }
  /* What follows the bitmap header: the palette of a format with at most 256 colours, else data only the codec understands. */
  if (SUCCEEDED(hr) && d->extra_bytes && d->extra_bytes <= 0xffffffffu) {
    const BOOL palette = (d->compression == BI_RGB || d->compression == BI_BITFIELDS) && d->bit_count <= 8;
    hr = IMFMediaType_SetBlob(type, palette ? &MF_MT_PALETTE : &MF_MT_USER_DATA, d->extra, (UINT32)d->extra_bytes);
  }
  return hr;
}

EXPORT HRESULT WINAPI MFInitMediaTypeFromVideoInfoHeader(IMFMediaType *type, const VIDEOINFOHEADER *header, UINT32 size, const GUID *subtype) {
  VideoDescription d;
  HRESULT hr;
  if (!type || !header || size < sizeof *header) return E_INVALIDARG;
  memset(&d, 0, sizeof d);
  if (FAILED(hr = describe_bitmap(&d, &header->bmiHeader, size - FIELD_OFFSET(VIDEOINFOHEADER, bmiHeader), subtype))) return hr;
  d.source = header->rcSource;
  d.bit_rate = header->dwBitRate;
  d.bit_error_rate = header->dwBitErrorRate;
  d.frame_duration = header->AvgTimePerFrame > 0 ? (UINT64)header->AvgTimePerFrame : 0;
  return media_type_from_description(type, &d);
}
static void describe_header2(VideoDescription *d, const VIDEOINFOHEADER2 *header) {
  d->source = header->rcSource;
  d->bit_rate = header->dwBitRate;
  d->bit_error_rate = header->dwBitErrorRate;
  d->frame_duration = header->AvgTimePerFrame > 0 ? (UINT64)header->AvgTimePerFrame : 0;
  d->has_header2 = TRUE;
  d->interlace_flags = header->dwInterlaceFlags;
  d->copy_protect = header->dwCopyProtectFlags;
  d->aspect_x = header->dwPictAspectRatioX;
  d->aspect_y = header->dwPictAspectRatioY;
  d->control_flags = header->dwControlFlags;
}
EXPORT HRESULT WINAPI MFInitMediaTypeFromVideoInfoHeader2(IMFMediaType *type, const VIDEOINFOHEADER2 *header, UINT32 size, const GUID *subtype) {
  VideoDescription d;
  HRESULT hr;
  if (!type || !header || size < sizeof *header) return E_INVALIDARG;
  memset(&d, 0, sizeof d);
  if (FAILED(hr = describe_bitmap(&d, &header->bmiHeader, size - FIELD_OFFSET(VIDEOINFOHEADER2, bmiHeader), subtype))) return hr;
  describe_header2(&d, header);
  return media_type_from_description(type, &d);
}
/* MPEG-1 video: a VIDEOINFOHEADER, the time code of the first picture and the sequence header. */
EXPORT HRESULT WINAPI MFInitMediaTypeFromMPEG1VideoInfo(IMFMediaType *type, const MPEG1VIDEOINFO *info, UINT32 size, const GUID *subtype) {
  VideoDescription d;
  HRESULT hr;
  if (!type || !info || size < FIELD_OFFSET(MPEG1VIDEOINFO, bSequenceHeader)) return E_INVALIDARG;
  if (info->cbSequenceHeader > size - FIELD_OFFSET(MPEG1VIDEOINFO, bSequenceHeader)) return E_INVALIDARG;
  memset(&d, 0, sizeof d);
  if (FAILED(hr = describe_bitmap(&d, &info->hdr.bmiHeader, sizeof info->hdr.bmiHeader, subtype ? subtype : &MFVideoFormat_MPG1))) return hr;
  d.source = info->hdr.rcSource;
  d.bit_rate = info->hdr.dwBitRate;
  d.bit_error_rate = info->hdr.dwBitErrorRate;
  d.frame_duration = info->hdr.AvgTimePerFrame > 0 ? (UINT64)info->hdr.AvgTimePerFrame : 0;
  if (FAILED(hr = media_type_from_description(type, &d))) return hr;
  if (info->dwStartTimeCode) hr = IMFMediaType_SetUINT32(type, &MF_MT_MPEG_START_TIME_CODE, info->dwStartTimeCode);
  if (SUCCEEDED(hr) && info->cbSequenceHeader) hr = IMFMediaType_SetBlob(type, &MF_MT_MPEG_SEQUENCE_HEADER, info->bSequenceHeader, info->cbSequenceHeader);
  return hr;
}
/* MPEG-2 video (and the formats that borrowed its structure): a VIDEOINFOHEADER2, the time code, profile, level and flags, and the sequence header. */
EXPORT HRESULT WINAPI MFInitMediaTypeFromMPEG2VideoInfo(IMFMediaType *type, const MPEG2VIDEOINFO *info, UINT32 size, const GUID *subtype) {
  VideoDescription d;
  HRESULT hr;
  if (!type || !info || size < FIELD_OFFSET(MPEG2VIDEOINFO, dwSequenceHeader)) return E_INVALIDARG;
  if (info->cbSequenceHeader > size - FIELD_OFFSET(MPEG2VIDEOINFO, dwSequenceHeader)) return E_INVALIDARG;
  memset(&d, 0, sizeof d);
  if (FAILED(hr = describe_bitmap(&d, &info->hdr.bmiHeader, sizeof info->hdr.bmiHeader, subtype ? subtype : &MFVideoFormat_MPEG2))) return hr;
  describe_header2(&d, &info->hdr);
  if (FAILED(hr = media_type_from_description(type, &d))) return hr;
  if (info->dwStartTimeCode) hr = IMFMediaType_SetUINT32(type, &MF_MT_MPEG_START_TIME_CODE, info->dwStartTimeCode);
  if (SUCCEEDED(hr) && info->dwProfile) hr = IMFMediaType_SetUINT32(type, &MF_MT_MPEG2_PROFILE, info->dwProfile);
  if (SUCCEEDED(hr) && info->dwLevel) hr = IMFMediaType_SetUINT32(type, &MF_MT_MPEG2_LEVEL, info->dwLevel);
  if (SUCCEEDED(hr) && info->dwFlags) hr = IMFMediaType_SetUINT32(type, &MF_MT_MPEG2_FLAGS, info->dwFlags);
  if (SUCCEEDED(hr) && info->cbSequenceHeader) hr = IMFMediaType_SetBlob(type, &MF_MT_MPEG_SEQUENCE_HEADER, (const UINT8 *)info->dwSequenceHeader, info->cbSequenceHeader);
  return hr;
}

/* ---- MFVIDEOFORMAT ---- */

static BOOL area_is_set(const MFVideoArea *area) { return area->Area.cx > 0 && area->Area.cy > 0; }

EXPORT HRESULT WINAPI MFInitMediaTypeFromMFVideoFormat(IMFMediaType *type, const MFVIDEOFORMAT *format, UINT32 size) {
  HRESULT hr;
  if (!type || !format || size < sizeof *format || format->dwSize < sizeof *format || format->dwSize > size) return E_INVALIDARG;
  const MFVideoInfo *v = &format->videoInfo;
  /* (the palette's entries beyond the one in the structure, then the codec's data, all inside dwSize) */
  const SIZE_T palette_bytes = (SIZE_T)format->surfaceInfo.PaletteEntries * sizeof(MFPaletteEntry);
  const SIZE_T palette_at = FIELD_OFFSET(MFVIDEOFORMAT, surfaceInfo.Palette);
  if (format->surfaceInfo.PaletteEntries > 0x10000 || palette_bytes > format->dwSize - palette_at) return E_INVALIDARG;
  const SIZE_T user_at = palette_at + palette_bytes > sizeof *format ? palette_at + palette_bytes : sizeof *format;
  if (FAILED(hr = IMFMediaType_DeleteAllItems(type))) return hr;
  hr = IMFMediaType_SetGUID(type, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
  if (SUCCEEDED(hr)) hr = IMFMediaType_SetGUID(type, &MF_MT_SUBTYPE, &format->guidFormat);
  if (SUCCEEDED(hr)) hr = IMFMediaType_SetUINT64(type, &MF_MT_FRAME_SIZE, (UINT64)v->dwWidth << 32 | v->dwHeight);
  if (SUCCEEDED(hr) && v->PixelAspectRatio.Numerator && v->PixelAspectRatio.Denominator)
    hr = IMFMediaType_SetUINT64(type, &MF_MT_PIXEL_ASPECT_RATIO, (UINT64)v->PixelAspectRatio.Numerator << 32 | v->PixelAspectRatio.Denominator);
  if (SUCCEEDED(hr) && v->FramesPerSecond.Numerator && v->FramesPerSecond.Denominator)
    hr = IMFMediaType_SetUINT64(type, &MF_MT_FRAME_RATE, (UINT64)v->FramesPerSecond.Numerator << 32 | v->FramesPerSecond.Denominator);
  const struct { const GUID *key; UINT32 value; } numbers[] = {
    {&MF_MT_VIDEO_CHROMA_SITING, v->SourceChromaSubsampling}, {&MF_MT_INTERLACE_MODE, v->InterlaceMode}, {&MF_MT_TRANSFER_FUNCTION, v->TransferFunction},
    {&MF_MT_VIDEO_PRIMARIES, v->ColorPrimaries}, {&MF_MT_YUV_MATRIX, v->TransferMatrix}, {&MF_MT_VIDEO_LIGHTING, v->SourceLighting},
    {&MF_MT_VIDEO_NOMINAL_RANGE, v->NominalRange}, {&MF_MT_PAD_CONTROL_FLAGS, (UINT32)(v->VideoFlags & MFVideoFlag_PAD_TO_Mask)},
    {&MF_MT_SOURCE_CONTENT_HINT, (UINT32)((v->VideoFlags & MFVideoFlag_SrcContentHintMask) >> 2)},
    {&MF_MT_DRM_FLAGS, (UINT32)((v->VideoFlags & (MFVideoFlag_AnalogProtected | MFVideoFlag_DigitallyProtected)) >> 5)},
    {&MF_MT_PAN_SCAN_ENABLED, (v->VideoFlags & MFVideoFlag_PanScanEnabled) != 0},
    {&MF_MT_AVG_BITRATE, (UINT32)format->compressedInfo.AvgBitrate}, {&MF_MT_AVG_BIT_ERROR_RATE, (UINT32)format->compressedInfo.AvgBitErrorRate},
    {&MF_MT_MAX_KEYFRAME_SPACING, format->compressedInfo.MaxKeyFrameSpacing},
  };
  for (SIZE_T i = 0; i < sizeof numbers / sizeof numbers[0] && SUCCEEDED(hr); ++i)
    if (numbers[i].value) hr = IMFMediaType_SetUINT32(type, numbers[i].key, numbers[i].value);
  const struct { const GUID *key; const MFVideoArea *area; } areas[] = {
    {&MF_MT_GEOMETRIC_APERTURE, &v->GeometricAperture}, {&MF_MT_MINIMUM_DISPLAY_APERTURE, &v->MinimumDisplayAperture}, {&MF_MT_PAN_SCAN_APERTURE, &v->PanScanAperture}};
  for (SIZE_T i = 0; i < sizeof areas / sizeof areas[0] && SUCCEEDED(hr); ++i)
    if (area_is_set(areas[i].area)) hr = IMFMediaType_SetBlob(type, areas[i].key, (const UINT8 *)areas[i].area, sizeof(MFVideoArea));
  if (SUCCEEDED(hr)) hr = set_uncompressed_attributes(type, &format->guidFormat, v->dwWidth, v->dwHeight, !(v->VideoFlags & MFVideoFlag_BottomUpLinearRep));
  if (SUCCEEDED(hr) && palette_bytes) hr = IMFMediaType_SetBlob(type, &MF_MT_PALETTE, (const UINT8 *)format + palette_at, (UINT32)palette_bytes);
  if (SUCCEEDED(hr) && format->dwSize > user_at) hr = IMFMediaType_SetBlob(type, &MF_MT_USER_DATA, (const UINT8 *)format + user_at, (UINT32)(format->dwSize - user_at));
  return hr;
}

/* A video format structure of the task allocator's for a video type: the structure, the palette's entries after the first, then the type's user data. */
EXPORT HRESULT WINAPI MFCreateMFVideoFormatFromMFMediaType(IMFMediaType *type, MFVIDEOFORMAT **format, UINT32 *size) {
  GUID major, subtype;
  UINT32 user_bytes = 0, palette_bytes = 0;
  HRESULT hr;
  if (!type || !format) return E_INVALIDARG;
  *format = NULL;
  if (size) *size = 0;
  if (FAILED(hr = IMFMediaType_GetGUID(type, &MF_MT_MAJOR_TYPE, &major))) return hr;
  if (!guid_equal(&major, &MFMediaType_Video)) return E_INVALIDARG;
  if (FAILED(hr = IMFMediaType_GetGUID(type, &MF_MT_SUBTYPE, &subtype))) return hr;
  if (FAILED(IMFMediaType_GetBlobSize(type, &MF_MT_USER_DATA, &user_bytes))) user_bytes = 0;
  if (FAILED(IMFMediaType_GetBlobSize(type, &MF_MT_PALETTE, &palette_bytes))) palette_bytes = 0;
  palette_bytes -= palette_bytes % sizeof(MFPaletteEntry);
  const SIZE_T palette_at = FIELD_OFFSET(MFVIDEOFORMAT, surfaceInfo.Palette);
  const UINT64 user_at = palette_at + (UINT64)palette_bytes > sizeof(MFVIDEOFORMAT) ? palette_at + (UINT64)palette_bytes : sizeof(MFVIDEOFORMAT);
  const UINT64 total = user_at + user_bytes;
  if (total > 0x7fffffffu) return E_INVALIDARG;
  MFVIDEOFORMAT *out = CoTaskMemAlloc((SIZE_T)total);
  if (!out) return E_OUTOFMEMORY;
  memset(out, 0, (SIZE_T)total);
  MFVideoInfo *v = &out->videoInfo;
  const UINT64 frame = type_u64(type, &MF_MT_FRAME_SIZE, 0), par = type_u64(type, &MF_MT_PIXEL_ASPECT_RATIO, 0), rate = type_u64(type, &MF_MT_FRAME_RATE, 0);
  out->dwSize = (DWORD)total;
  out->guidFormat = subtype;
  v->dwWidth = (DWORD)(frame >> 32);
  v->dwHeight = (DWORD)frame;
  v->PixelAspectRatio.Numerator = (DWORD)(par >> 32);
  v->PixelAspectRatio.Denominator = (DWORD)par;
  v->FramesPerSecond.Numerator = (DWORD)(rate >> 32);
  v->FramesPerSecond.Denominator = (DWORD)rate;
  v->SourceChromaSubsampling = type_u32(type, &MF_MT_VIDEO_CHROMA_SITING, 0);
  v->InterlaceMode = type_u32(type, &MF_MT_INTERLACE_MODE, 0);
  v->TransferFunction = type_u32(type, &MF_MT_TRANSFER_FUNCTION, 0);
  v->ColorPrimaries = type_u32(type, &MF_MT_VIDEO_PRIMARIES, 0);
  v->TransferMatrix = type_u32(type, &MF_MT_YUV_MATRIX, 0);
  v->SourceLighting = type_u32(type, &MF_MT_VIDEO_LIGHTING, 0);
  v->NominalRange = type_u32(type, &MF_MT_VIDEO_NOMINAL_RANGE, 0);
  type_area(type, &MF_MT_GEOMETRIC_APERTURE, &v->GeometricAperture);
  type_area(type, &MF_MT_MINIMUM_DISPLAY_APERTURE, &v->MinimumDisplayAperture);
  type_area(type, &MF_MT_PAN_SCAN_APERTURE, &v->PanScanAperture);
  v->VideoFlags = (type_u32(type, &MF_MT_PAD_CONTROL_FLAGS, 0) & MFVideoFlag_PAD_TO_Mask) | ((type_u32(type, &MF_MT_SOURCE_CONTENT_HINT, 0) << 2) & MFVideoFlag_SrcContentHintMask) |
                  ((type_u32(type, &MF_MT_DRM_FLAGS, 0) << 5) & (MFVideoFlag_AnalogProtected | MFVideoFlag_DigitallyProtected)) |
                  (type_u32(type, &MF_MT_PAN_SCAN_ENABLED, 0) ? MFVideoFlag_PanScanEnabled : 0) |
                  ((LONG)type_u32(type, &MF_MT_DEFAULT_STRIDE, 0) < 0 ? MFVideoFlag_BottomUpLinearRep : 0);
  out->compressedInfo.AvgBitrate = type_u32(type, &MF_MT_AVG_BITRATE, 0);
  out->compressedInfo.AvgBitErrorRate = type_u32(type, &MF_MT_AVG_BIT_ERROR_RATE, 0);
  out->compressedInfo.MaxKeyFrameSpacing = type_u32(type, &MF_MT_MAX_KEYFRAME_SPACING, 0);
  const VideoFormat *f = video_format_of_subtype(&subtype);
  out->surfaceInfo.Format = f ? f->format : (subtype_is_fourcc_family(&subtype) ? subtype.Data1 : 0);
  out->surfaceInfo.PaletteEntries = palette_bytes / sizeof(MFPaletteEntry);
  if (palette_bytes) IMFMediaType_GetBlob(type, &MF_MT_PALETTE, (UINT8 *)out + palette_at, palette_bytes, NULL);
  if (user_bytes) IMFMediaType_GetBlob(type, &MF_MT_USER_DATA, (UINT8 *)out + (SIZE_T)user_at, user_bytes, NULL);
  *format = out;
  if (size) *size = (UINT32)total;
  return S_OK;
}

/* The video format of an RGB picture of the screen's kind: progressive, square pixels, sRGB, 60 frames a second. D3DFMT_UNKNOWN (0) means 32-bit RGB. */
EXPORT HRESULT WINAPI MFInitVideoFormat_RGB(MFVIDEOFORMAT *format, DWORD width, DWORD height, DWORD d3d_format) {
  if (!format) return E_INVALIDARG;
  if (!d3d_format) d3d_format = D3DFMT_X8R8G8B8;
  memset(format, 0, sizeof *format);
  format->dwSize = sizeof *format;
  format->guidFormat = subtype_of_format(d3d_format);
  format->videoInfo.dwWidth = width;
  format->videoInfo.dwHeight = height;
  format->videoInfo.PixelAspectRatio.Numerator = format->videoInfo.PixelAspectRatio.Denominator = 1;
  format->videoInfo.InterlaceMode = MFVideoInterlace_Progressive;
  format->videoInfo.TransferFunction = MFVideoTransFunc_sRGB;
  format->videoInfo.ColorPrimaries = MFVideoPrimaries_BT709;
  format->videoInfo.SourceLighting = MFVideoLighting_office;
  format->videoInfo.FramesPerSecond.Numerator = 60;
  format->videoInfo.FramesPerSecond.Denominator = 1;
  format->videoInfo.NominalRange = MFNominalRange_Normal;
  format->videoInfo.GeometricAperture.Area.cx = (LONG)width;
  format->videoInfo.GeometricAperture.Area.cy = (LONG)height;
  format->videoInfo.MinimumDisplayAperture = format->videoInfo.GeometricAperture;
  format->surfaceInfo.Format = d3d_format;
  return S_OK;
}

/* ---- The video type creators: a new type from each structure, handed out as IMFVideoMediaType ---- */

static HRESULT new_video_type(IMFMediaType **type) {
  *type = NULL;
  return MFCreateMediaType(type);
}
static HRESULT finish_video_type(IMFMediaType *type, HRESULT hr, IMFVideoMediaType **out) {
  if (SUCCEEDED(hr)) hr = IMFMediaType_QueryInterface(type, &IID_IMFVideoMediaType, (void **)out);
  IMFMediaType_Release(type);
  return hr;
}
EXPORT HRESULT WINAPI MFCreateVideoMediaTypeFromSubtype(const GUID *subtype, IMFVideoMediaType **out) {
  IMFMediaType *type;
  HRESULT hr;
  if (!out) return E_INVALIDARG;
  *out = NULL;
  if (!subtype) return E_INVALIDARG;
  if (FAILED(hr = new_video_type(&type))) return hr;
  if (SUCCEEDED(hr = IMFMediaType_SetGUID(type, &MF_MT_MAJOR_TYPE, &MFMediaType_Video))) hr = IMFMediaType_SetGUID(type, &MF_MT_SUBTYPE, subtype);
  return finish_video_type(type, hr, out);
}
EXPORT HRESULT WINAPI MFCreateVideoMediaType(const MFVIDEOFORMAT *format, IMFVideoMediaType **out) {
  IMFMediaType *type;
  HRESULT hr;
  if (!out) return E_INVALIDARG;
  *out = NULL;
  if (!format) return E_INVALIDARG;
  if (FAILED(hr = new_video_type(&type))) return hr;
  return finish_video_type(type, MFInitMediaTypeFromMFVideoFormat(type, format, format->dwSize), out);
}
/* The attributes a caller of the creators below gives beside the structure: the shape of a pixel, the interlacing and the video flags. */
static HRESULT apply_video_extras(IMFMediaType *type, DWORD par_x, DWORD par_y, MFVideoInterlaceMode interlace, UINT64 flags) {
  HRESULT hr = S_OK;
  if (par_x && par_y) hr = IMFMediaType_SetUINT64(type, &MF_MT_PIXEL_ASPECT_RATIO, (UINT64)par_x << 32 | par_y);
  if (SUCCEEDED(hr) && interlace != MFVideoInterlace_Unknown) hr = IMFMediaType_SetUINT32(type, &MF_MT_INTERLACE_MODE, interlace);
  if (SUCCEEDED(hr) && (flags & MFVideoFlag_PAD_TO_Mask)) hr = IMFMediaType_SetUINT32(type, &MF_MT_PAD_CONTROL_FLAGS, (UINT32)(flags & MFVideoFlag_PAD_TO_Mask));
  if (SUCCEEDED(hr) && (flags & MFVideoFlag_SrcContentHintMask)) hr = IMFMediaType_SetUINT32(type, &MF_MT_SOURCE_CONTENT_HINT, (UINT32)((flags & MFVideoFlag_SrcContentHintMask) >> 2));
  if (SUCCEEDED(hr) && (flags & (MFVideoFlag_AnalogProtected | MFVideoFlag_DigitallyProtected)))
    hr = IMFMediaType_SetUINT32(type, &MF_MT_DRM_FLAGS, (UINT32)((flags & (MFVideoFlag_AnalogProtected | MFVideoFlag_DigitallyProtected)) >> 5));
  if (SUCCEEDED(hr) && (flags & MFVideoFlag_PanScanEnabled)) hr = IMFMediaType_SetUINT32(type, &MF_MT_PAN_SCAN_ENABLED, 1);
  return hr;
}
/* (KS_VIDEOINFOHEADER and KS_VIDEOINFOHEADER2 are the layouts of VIDEOINFOHEADER and VIDEOINFOHEADER2) */
EXPORT HRESULT WINAPI MFCreateVideoMediaTypeFromVideoInfoHeader(const VIDEOINFOHEADER *header, DWORD size, DWORD par_x, DWORD par_y, MFVideoInterlaceMode interlace,
                                                                UINT64 flags, const GUID *subtype, IMFVideoMediaType **out) {
  IMFMediaType *type;
  HRESULT hr;
  if (!out) return E_INVALIDARG;
  *out = NULL;
  if (FAILED(hr = new_video_type(&type))) return hr;
  if (SUCCEEDED(hr = MFInitMediaTypeFromVideoInfoHeader(type, header, size, subtype))) hr = apply_video_extras(type, par_x, par_y, interlace, flags);
  return finish_video_type(type, hr, out);
}
EXPORT HRESULT WINAPI MFCreateVideoMediaTypeFromVideoInfoHeader2(const VIDEOINFOHEADER2 *header, DWORD size, UINT64 flags, const GUID *subtype, IMFVideoMediaType **out) {
  IMFMediaType *type;
  HRESULT hr;
  if (!out) return E_INVALIDARG;
  *out = NULL;
  if (FAILED(hr = new_video_type(&type))) return hr;
  if (SUCCEEDED(hr = MFInitMediaTypeFromVideoInfoHeader2(type, header, size, subtype))) hr = apply_video_extras(type, 0, 0, MFVideoInterlace_Unknown, flags);
  return finish_video_type(type, hr, out);
}
EXPORT HRESULT WINAPI MFCreateVideoMediaTypeFromBitMapInfoHeaderEx(const BITMAPINFOHEADER *header, UINT32 size, DWORD par_x, DWORD par_y, MFVideoInterlaceMode interlace,
                                                                  UINT64 flags, DWORD rate_numerator, DWORD rate_denominator, DWORD max_bit_rate, IMFVideoMediaType **out) {
  VideoDescription d;
  IMFMediaType *type;
  HRESULT hr;
  if (!out) return E_INVALIDARG;
  *out = NULL;
  if (!header) return E_INVALIDARG;
  memset(&d, 0, sizeof d);
  if (FAILED(hr = describe_bitmap(&d, header, size, NULL))) return hr;
  d.bit_rate = max_bit_rate;
  if (FAILED(hr = new_video_type(&type))) return hr;
  if (SUCCEEDED(hr = media_type_from_description(type, &d))) hr = apply_video_extras(type, par_x, par_y, interlace, flags);
  if (SUCCEEDED(hr) && rate_numerator && rate_denominator) hr = IMFMediaType_SetUINT64(type, &MF_MT_FRAME_RATE, (UINT64)rate_numerator << 32 | rate_denominator);
  return finish_video_type(type, hr, out);
}
/* (the older form takes the header's own word for its size, and 64-bit numbers for the frame rate) */
EXPORT HRESULT WINAPI MFCreateVideoMediaTypeFromBitMapInfoHeader(const BITMAPINFOHEADER *header, DWORD par_x, DWORD par_y, MFVideoInterlaceMode interlace, UINT64 flags,
                                                                UINT64 rate_numerator, UINT64 rate_denominator, DWORD max_bit_rate, IMFVideoMediaType **out) {
  if (!out) return E_INVALIDARG;
  *out = NULL;
  if (!header || header->biSize < sizeof *header) return E_INVALIDARG;
  if (rate_numerator > 0xffffffffu || rate_denominator > 0xffffffffu) return E_INVALIDARG;
  return MFCreateVideoMediaTypeFromBitMapInfoHeaderEx(header, header->biSize, par_x, par_y, interlace, flags, (DWORD)rate_numerator, (DWORD)rate_denominator, max_bit_rate, out);
}

/* ---- AM_MEDIA_TYPE ---- */

/* The format block of a video type as a VIDEOINFOHEADER or VIDEOINFOHEADER2, from the task allocator. `stride` (GetVideoRepresentation) overrides the type's
 * default stride for the direction of an RGB picture's rows. */
static HRESULT video_info_from_media_type(IMFMediaType *type, const GUID *subtype, BOOL second, const LONG *stride, BYTE **block, ULONG *block_bytes) {
  UINT32 user_bytes = 0, palette_bytes = 0;
  const VideoFormat *f = video_format_of_subtype(subtype);
  const UINT64 frame = type_u64(type, &MF_MT_FRAME_SIZE, 0);
  const DWORD width = (DWORD)(frame >> 32), height = (DWORD)frame;
  const BOOL palette = f && f->bits <= 8 && !f->yuv;
  if (FAILED(IMFMediaType_GetBlobSize(type, palette ? &MF_MT_PALETTE : &MF_MT_USER_DATA, palette ? &palette_bytes : &user_bytes))) user_bytes = palette_bytes = 0;
  const UINT32 extra = user_bytes + palette_bytes;      /* (one of the two is zero) */
  const SIZE_T header_bytes = second ? sizeof(VIDEOINFOHEADER2) : sizeof(VIDEOINFOHEADER);
  if (extra > 0x7fffffffu - header_bytes) return E_INVALIDARG;
  BYTE *out = CoTaskMemAlloc(header_bytes + extra);
  if (!out) return E_OUTOFMEMORY;
  memset(out, 0, header_bytes + extra);
  /* (the two headers begin alike: the rectangles, the rates and the frame's duration) */
  VIDEOINFOHEADER *first = (VIDEOINFOHEADER *)out;
  VIDEOINFOHEADER2 *header2 = (VIDEOINFOHEADER2 *)out;
  BITMAPINFOHEADER *bitmap = second ? &header2->bmiHeader : &first->bmiHeader;
  MFVideoArea area;
  if (type_area(type, &MF_MT_MINIMUM_DISPLAY_APERTURE, &area) && area_is_set(&area)) {
    first->rcSource.left = area.OffsetX.value;
    first->rcSource.top = area.OffsetY.value;
    first->rcSource.right = area.OffsetX.value + area.Area.cx;
    first->rcSource.bottom = area.OffsetY.value + area.Area.cy;
    first->rcTarget = first->rcSource;
  }
  first->dwBitRate = type_u32(type, &MF_MT_AVG_BITRATE, 0);
  first->dwBitErrorRate = type_u32(type, &MF_MT_AVG_BIT_ERROR_RATE, 0);
  const UINT64 rate = type_u64(type, &MF_MT_FRAME_RATE, 0);
  UINT64 duration = 0;
  if (rate >> 32) MFFrameRateToAverageTimePerFrame((UINT32)(rate >> 32), (UINT32)rate, &duration);
  first->AvgTimePerFrame = (REFERENCE_TIME)duration;
  if (second) {
    const UINT64 par = type_u64(type, &MF_MT_PIXEL_ASPECT_RATIO, (UINT64)1 << 32 | 1);
    header2->dwInterlaceFlags = interlace_flags_of_mode(type_u32(type, &MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive));
    if (type_u32(type, &MF_MT_DRM_FLAGS, 0) == MFVideoDRMFlag_AnalogProtected) header2->dwCopyProtectFlags = AMCOPYPROTECT_RestrictDuplication;
    /* (the shape of the picture: its size in pixels times the shape of a pixel, in lowest terms) */
    UINT64 x = (UINT64)width * (par >> 32), y = (UINT64)height * (DWORD)par;
    const UINT64 divisor = gcd64(x, y);
    if (divisor) { x /= divisor; y /= divisor; }
    if (x <= 0xffffffffu && y <= 0xffffffffu) { header2->dwPictAspectRatioX = (DWORD)x; header2->dwPictAspectRatioY = (DWORD)y; }
    const UINT32 pad = type_u32(type, &MF_MT_PAD_CONTROL_FLAGS, 0);
    DWORD colour = (type_u32(type, &MF_MT_VIDEO_CHROMA_SITING, 0) & 15) << 8 | (type_u32(type, &MF_MT_VIDEO_NOMINAL_RANGE, 0) & 7) << 12 |
                   (type_u32(type, &MF_MT_YUV_MATRIX, 0) & 7) << 15 | (type_u32(type, &MF_MT_VIDEO_LIGHTING, 0) & 15) << 18 |
                   (type_u32(type, &MF_MT_VIDEO_PRIMARIES, 0) & 31) << 22 | (type_u32(type, &MF_MT_TRANSFER_FUNCTION, 0) & 31) << 27;
    if (pad == MFVideoPadFlag_PAD_TO_4x3) header2->dwControlFlags |= AMCONTROL_USED | AMCONTROL_PAD_TO_4x3;
    if (pad == MFVideoPadFlag_PAD_TO_16x9) header2->dwControlFlags |= AMCONTROL_USED | AMCONTROL_PAD_TO_16x9;
    if (colour) header2->dwControlFlags |= AMCONTROL_USED | AMCONTROL_COLORINFO_PRESENT | colour;
  }
  bitmap->biSize = sizeof *bitmap;
  bitmap->biWidth = (LONG)width;
  bitmap->biHeight = (LONG)height;
  bitmap->biPlanes = 1;
  if (f) {
    /* (an RGB picture whose rows run from the top has a negative height) */
    const LONG rows = stride ? *stride : (LONG)type_u32(type, &MF_MT_DEFAULT_STRIDE, f->bottom_up ? (UINT32)-1 : 1);
    if (f->bottom_up && rows > 0) bitmap->biHeight = -(LONG)height;
    bitmap->biBitCount = f->bits;
    bitmap->biCompression = f->compression;
    UINT32 bytes = 0;
    MFCalculateImageSize(subtype, width, height, &bytes);
    bitmap->biSizeImage = type_u32(type, &MF_MT_SAMPLE_SIZE, bytes);
  } else {
    bitmap->biCompression = subtype_is_fourcc_family(subtype) ? subtype->Data1 : 0;
    bitmap->biSizeImage = type_u32(type, &MF_MT_SAMPLE_SIZE, 0);
  }
  if (palette_bytes) {
    bitmap->biClrUsed = palette_bytes / sizeof(RGBQUAD);
    IMFMediaType_GetBlob(type, &MF_MT_PALETTE, out + header_bytes, palette_bytes, NULL);
  } else if (user_bytes) {
    IMFMediaType_GetBlob(type, &MF_MT_USER_DATA, out + header_bytes, user_bytes, NULL);
  }
  *block = out;
  *block_bytes = (ULONG)(header_bytes + extra);
  return S_OK;
}

static const GUID FORMAT_MPEG2Video_ = {0xe06d80e3, 0xdb46, 0x11cf, {0xb4, 0xd1, 0x00, 0x80, 0x5f, 0x6c, 0xbb, 0xea}};

/* The format block of an MPEG-1 or MPEG-2 video type: the VIDEOINFOHEADER or VIDEOINFOHEADER2 of the type (without the user data, which these structures
 * have no place for), the time code of the first picture, for MPEG-2 the profile, level and flags, and the sequence header. From the task allocator; never
 * smaller than the structure, so that a caller may read all of its fields. */
static HRESULT mpeg_info_from_media_type(IMFMediaType *type, const GUID *subtype, BOOL mpeg2, const LONG *stride, BYTE **block, ULONG *block_bytes) {
  BYTE *header = NULL;
  ULONG header_block_bytes = 0;
  UINT32 sequence_bytes = 0;
  HRESULT hr;
  *block = NULL;
  *block_bytes = 0;
  if (FAILED(IMFMediaType_GetBlobSize(type, &MF_MT_MPEG_SEQUENCE_HEADER, &sequence_bytes))) sequence_bytes = 0;
  const SIZE_T header_bytes = mpeg2 ? sizeof(VIDEOINFOHEADER2) : sizeof(VIDEOINFOHEADER);
  const SIZE_T sequence_at = mpeg2 ? FIELD_OFFSET(MPEG2VIDEOINFO, dwSequenceHeader) : FIELD_OFFSET(MPEG1VIDEOINFO, bSequenceHeader);
  const SIZE_T whole = mpeg2 ? sizeof(MPEG2VIDEOINFO) : sizeof(MPEG1VIDEOINFO);
  if (sequence_bytes > 0x7fffffffu - sequence_at) return E_INVALIDARG;
  const SIZE_T bytes = sequence_at + sequence_bytes > whole ? sequence_at + sequence_bytes : whole;
  if (FAILED(hr = video_info_from_media_type(type, subtype, mpeg2, stride, &header, &header_block_bytes))) return hr;
  BYTE *out = CoTaskMemAlloc(bytes);
  if (!out) {
    CoTaskMemFree(header);
    return E_OUTOFMEMORY;
  }
  memset(out, 0, bytes);
  memcpy(out, header, header_bytes);
  CoTaskMemFree(header);
  if (mpeg2) {
    MPEG2VIDEOINFO *info = (MPEG2VIDEOINFO *)out;
    info->hdr.bmiHeader.biClrUsed = 0;
    info->dwStartTimeCode = type_u32(type, &MF_MT_MPEG_START_TIME_CODE, 0);
    info->cbSequenceHeader = sequence_bytes;
    info->dwProfile = type_u32(type, &MF_MT_MPEG2_PROFILE, 0);
    info->dwLevel = type_u32(type, &MF_MT_MPEG2_LEVEL, 0);
    info->dwFlags = type_u32(type, &MF_MT_MPEG2_FLAGS, 0);
  } else {
    MPEG1VIDEOINFO *info = (MPEG1VIDEOINFO *)out;
    info->hdr.bmiHeader.biClrUsed = 0;
    info->dwStartTimeCode = type_u32(type, &MF_MT_MPEG_START_TIME_CODE, 0);
    info->cbSequenceHeader = sequence_bytes;
  }
  if (sequence_bytes) IMFMediaType_GetBlob(type, &MF_MT_MPEG_SEQUENCE_HEADER, out + sequence_at, sequence_bytes, NULL);
  *block = out;
  *block_bytes = (ULONG)bytes;
  return S_OK;
}

/* Fills an AM_MEDIA_TYPE for the type with a format block of the kind asked for (GUID_NULL or AM_MEDIA_TYPE_REPRESENTATION: the usual one of the major type). */
static HRESULT am_type_from_media_type(IMFMediaType *type, const GUID *format_type, const LONG *stride, AM_MEDIA_TYPE *am) {
  GUID wanted = *format_type;
  HRESULT hr;
  memset(am, 0, sizeof *am);
  if (FAILED(hr = IMFMediaType_GetGUID(type, &MF_MT_MAJOR_TYPE, &am->majortype))) return hr;
  if (FAILED(hr = IMFMediaType_GetGUID(type, &MF_MT_SUBTYPE, &am->subtype))) return hr;
  const BOOL any = guid_equal(&wanted, &GUID_NULL) || guid_equal(&wanted, &AM_MEDIA_TYPE_REPRESENTATION);
  if (guid_equal(&am->majortype, &MFMediaType_Audio)) {
    UINT32 bytes = 0;
    if (any) wanted = FORMAT_WaveFormatEx;
    if (!guid_equal(&wanted, &FORMAT_WaveFormatEx)) return MF_E_UNSUPPORTED_REPRESENTATION;
    if (FAILED(hr = MFCreateWaveFormatExFromMFMediaType(type, (WAVEFORMATEX **)&am->pbFormat, &bytes, MFWaveFormatExConvertFlag_Normal))) return hr;
    am->cbFormat = bytes;
  } else if (guid_equal(&am->majortype, &MFMediaType_Video)) {
    UINT32 bytes = 0;
    if (any) wanted = FORMAT_VideoInfo;
    if (guid_equal(&wanted, &FORMAT_MFVideoFormat)) {
      if (FAILED(hr = MFCreateMFVideoFormatFromMFMediaType(type, (MFVIDEOFORMAT **)&am->pbFormat, &bytes))) return hr;
      am->cbFormat = bytes;
    } else if (guid_equal(&wanted, &FORMAT_VideoInfo) || guid_equal(&wanted, &FORMAT_VideoInfo2)) {
      if (FAILED(hr = video_info_from_media_type(type, &am->subtype, guid_equal(&wanted, &FORMAT_VideoInfo2), stride, &am->pbFormat, &am->cbFormat))) return hr;
    } else if (guid_equal(&wanted, &FORMAT_MPEGVideo) || guid_equal(&wanted, &FORMAT_MPEG2Video_)) {
      if (FAILED(hr = mpeg_info_from_media_type(type, &am->subtype, guid_equal(&wanted, &FORMAT_MPEG2Video_), stride, &am->pbFormat, &am->cbFormat))) return hr;
    } else return MF_E_UNSUPPORTED_REPRESENTATION;
    /* (DirectShow has its own identifiers for the RGB formats) */
    if (subtype_is_fourcc_family(&am->subtype))
      for (SIZE_T i = 0; i < sizeof kAmRgbSubtypes / sizeof kAmRgbSubtypes[0]; ++i)
        if (kAmRgbSubtypes[i].format == am->subtype.Data1) am->subtype = *kAmRgbSubtypes[i].am;
  } else return MF_E_UNSUPPORTED_REPRESENTATION;
  am->formattype = wanted;
  am->bFixedSizeSamples = type_u32(type, &MF_MT_FIXED_SIZE_SAMPLES, 0) != 0;
  am->bTemporalCompression = type_u32(type, &MF_MT_ALL_SAMPLES_INDEPENDENT, 0) == 0;
  am->lSampleSize = type_u32(type, &MF_MT_SAMPLE_SIZE, 0);
  return S_OK;
}
/* The caller's structure is filled; its format block is the task allocator's (CoTaskMemFree(am->pbFormat) when done). */
EXPORT HRESULT WINAPI MFInitAMMediaTypeFromMFMediaType(IMFMediaType *type, GUID format_type, AM_MEDIA_TYPE *am) {
  if (!type || !am) return E_INVALIDARG;
  return am_type_from_media_type(type, &format_type, NULL, am);
}
EXPORT HRESULT WINAPI MFCreateAMMediaTypeFromMFMediaType(IMFMediaType *type, GUID format_type, AM_MEDIA_TYPE **am) {
  HRESULT hr;
  if (!am) return E_INVALIDARG;
  *am = NULL;
  if (!type) return E_INVALIDARG;
  AM_MEDIA_TYPE *out = CoTaskMemAlloc(sizeof *out);
  if (!out) return E_OUTOFMEMORY;
  if (FAILED(hr = am_type_from_media_type(type, &format_type, NULL, out))) {
    CoTaskMemFree(out);
    return hr;
  }
  *am = out;
  return S_OK;
}

EXPORT HRESULT WINAPI MFInitMediaTypeFromAMMediaType(IMFMediaType *type, const AM_MEDIA_TYPE *am) {
  HRESULT hr;
  if (!type || !am) return E_INVALIDARG;
  if (am->cbFormat && !am->pbFormat) return E_INVALIDARG;
  if (guid_equal(&am->formattype, &FORMAT_WaveFormatEx)) hr = MFInitMediaTypeFromWaveFormatEx(type, (const WAVEFORMATEX *)am->pbFormat, am->cbFormat);
  else if (guid_equal(&am->formattype, &FORMAT_VideoInfo)) hr = MFInitMediaTypeFromVideoInfoHeader(type, (const VIDEOINFOHEADER *)am->pbFormat, am->cbFormat, &am->subtype);
  else if (guid_equal(&am->formattype, &FORMAT_VideoInfo2)) hr = MFInitMediaTypeFromVideoInfoHeader2(type, (const VIDEOINFOHEADER2 *)am->pbFormat, am->cbFormat, &am->subtype);
  else if (guid_equal(&am->formattype, &FORMAT_MPEGVideo)) hr = MFInitMediaTypeFromMPEG1VideoInfo(type, (const MPEG1VIDEOINFO *)am->pbFormat, am->cbFormat, &am->subtype);
  else if (guid_equal(&am->formattype, &FORMAT_MPEG2Video_)) hr = MFInitMediaTypeFromMPEG2VideoInfo(type, (const MPEG2VIDEOINFO *)am->pbFormat, am->cbFormat, &am->subtype);
  else if (guid_equal(&am->formattype, &FORMAT_MFVideoFormat)) hr = MFInitMediaTypeFromMFVideoFormat(type, (const MFVIDEOFORMAT *)am->pbFormat, am->cbFormat);
  else return MF_E_INVALIDMEDIATYPE;
  if (FAILED(hr)) return hr;
  /* What the AM_MEDIA_TYPE itself says, over what the format block implied. */
  hr = IMFMediaType_SetGUID(type, &MF_MT_AM_FORMAT_TYPE, &am->formattype);
  if (SUCCEEDED(hr) && am->bFixedSizeSamples) hr = IMFMediaType_SetUINT32(type, &MF_MT_FIXED_SIZE_SAMPLES, 1);
  if (SUCCEEDED(hr) && !am->bTemporalCompression) hr = IMFMediaType_SetUINT32(type, &MF_MT_ALL_SAMPLES_INDEPENDENT, 1);
  if (SUCCEEDED(hr) && am->lSampleSize) hr = IMFMediaType_SetUINT32(type, &MF_MT_SAMPLE_SIZE, am->lSampleSize);
  return hr;
}
/* The only representation a type is made from is the AM_MEDIA_TYPE. */
EXPORT HRESULT WINAPI MFCreateMediaTypeFromRepresentation(GUID representation, void *data, IMFMediaType **type) {
  IMFMediaType *created;
  HRESULT hr;
  if (!type) return E_INVALIDARG;
  *type = NULL;
  if (!data) return E_INVALIDARG;
  if (!guid_equal(&representation, &AM_MEDIA_TYPE_REPRESENTATION)) return MF_E_UNSUPPORTED_REPRESENTATION;
  if (FAILED(hr = MFCreateMediaType(&created))) return hr;
  if (FAILED(hr = MFInitMediaTypeFromAMMediaType(created, data))) {
    IMFMediaType_Release(created);
    return hr;
  }
  *type = created;
  return S_OK;
}
/* Whether a format block of a kind is long enough for what it says it holds. */
EXPORT HRESULT WINAPI MFValidateMediaTypeSize(GUID format_type, UINT8 *block, UINT32 size) {
  if (!block) return E_INVALIDARG;
  if (guid_equal(&format_type, &FORMAT_WaveFormatEx)) {
    const WAVEFORMATEX *wave = (const WAVEFORMATEX *)block;
    if (size < sizeof(PCMWAVEFORMAT)) return MF_E_INVALIDMEDIATYPE;
    if (size < sizeof *wave) return wave->wFormatTag == WAVE_FORMAT_PCM ? S_OK : MF_E_INVALIDMEDIATYPE;
    return wave->cbSize <= size - sizeof *wave ? S_OK : MF_E_INVALIDMEDIATYPE;
  }
  if (guid_equal(&format_type, &FORMAT_VideoInfo)) return size >= sizeof(VIDEOINFOHEADER) ? S_OK : MF_E_INVALIDMEDIATYPE;
  if (guid_equal(&format_type, &FORMAT_VideoInfo2)) return size >= sizeof(VIDEOINFOHEADER2) ? S_OK : MF_E_INVALIDMEDIATYPE;
  if (guid_equal(&format_type, &FORMAT_MPEGVideo)) {
    const MPEG1VIDEOINFO *info = (const MPEG1VIDEOINFO *)block;
    const UINT32 fixed = FIELD_OFFSET(MPEG1VIDEOINFO, bSequenceHeader);
    return size >= fixed && info->cbSequenceHeader <= size - fixed ? S_OK : MF_E_INVALIDMEDIATYPE;
  }
  if (guid_equal(&format_type, &FORMAT_MPEG2Video_)) {
    const MPEG2VIDEOINFO *info = (const MPEG2VIDEOINFO *)block;
    const UINT32 fixed = FIELD_OFFSET(MPEG2VIDEOINFO, dwSequenceHeader);
    return size >= fixed && info->cbSequenceHeader <= size - fixed ? S_OK : MF_E_INVALIDMEDIATYPE;
  }
  if (guid_equal(&format_type, &FORMAT_MFVideoFormat)) {
    const MFVIDEOFORMAT *format = (const MFVIDEOFORMAT *)block;
    return size >= sizeof *format && format->dwSize >= sizeof *format && format->dwSize <= size ? S_OK : MF_E_INVALIDMEDIATYPE;
  }
  return MF_E_INVALIDMEDIATYPE;
}
