/* mfplat.dll: media buffers. Included by mfplat.c.
 *
 * Four kinds share one object:
 *   MEMORY   a block of bytes (MFCreateMemoryBuffer, MFCreateAlignedMemoryBuffer);
 *   WRAPPER  a window onto part of another buffer (MFCreateMediaBufferWrapper);
 *   and the pictures, which are also IMF2DBuffer / IMF2DBuffer2:
 *   PICTURE  a picture in memory of this library, its rows padded to 64 bytes (MFCreate2DMediaBuffer);
 *   DXGI     a subresource of a Direct3D 11 texture (MFCreateDXGISurfaceBuffer, also IMFDXGIBuffer): its pixels are reached through a staging texture that is
 *            copied from the texture when the buffer is locked and back to it when the lock was for writing;
 *   SURFACE  a Direct3D 9 surface (MFCreateDXSurfaceBuffer, also IMFGetService for the surface): locked with LockRect.
 * A picture has two views. Lock2D gives the first row and the pitch of the picture where it is. Lock gives a contiguous copy with the format's own stride
 * (MFGetPlaneSize bytes), made when the first Lock is taken and written back to the picture when the last is released; while one view is locked the other
 * cannot be. */

enum { BUFFER_MEMORY, BUFFER_WRAPPER, BUFFER_PICTURE, BUFFER_DXGI, BUFFER_SURFACE };
typedef struct Buffer {
  IMFMediaBuffer IMFMediaBuffer_iface;
  IMF2DBuffer2 IMF2DBuffer2_iface;
  IMFDXGIBuffer IMFDXGIBuffer_iface;
  IMFGetService IMFGetService_iface;
  LONG ref;
  int kind;
  CRITICAL_SECTION cs;
  void *allocation;      /* MEMORY, PICTURE: what `data` was aligned inside */
  BYTE *data;
  DWORD max_length, current_length;
  /* WRAPPER */
  IMFMediaBuffer *source;
  DWORD offset;
  LONG source_locks;
  BYTE *source_data;
  /* the pictures */
  const VideoFormat *format;      /* NULL: a texture in a format the table does not have (Lock2D alone works) */
  DWORD width, height, plane_size;
  BOOL bottom_up;
  LONG pitch;      /* PICTURE: negative when the rows run from the bottom */
  LONG locks2d, locks1d;
  DWORD lock_flags;
  BYTE *linear;      /* the contiguous copy while Lock holds it */
  /* what is mapped while locks2d > 0 (or for the length of a copy): the first row, the pitch, and the memory the rows are in */
  BYTE *scanline0, *mapped_start;
  LONG mapped_pitch;
  DWORD mapped_bytes;
  /* DXGI */
  ID3D11Texture2D *texture, *staging;
  ID3D11DeviceContext *context;
  UINT subresource;
  AttrStore unknowns;      /* IMFDXGIBuffer::SetUnknown */
  /* SURFACE */
  IDirect3DSurface9 *surface;
} Buffer;

#define E_WAS_LOCKED_ HRESULT_FROM_WIN32(ERROR_WAS_LOCKED)
#define E_WAS_UNLOCKED_ HRESULT_FROM_WIN32(ERROR_WAS_UNLOCKED)

static Buffer *buffer_of(IMFMediaBuffer *iface) { return CONTAINING_RECORD(iface, Buffer, IMFMediaBuffer_iface); }
static Buffer *buffer_of_2d(IMF2DBuffer2 *iface) { return CONTAINING_RECORD(iface, Buffer, IMF2DBuffer2_iface); }
static BOOL buffer_is_picture(const Buffer *b) { return b->kind >= BUFFER_PICTURE; }

static HRESULT WINAPI buffer_QueryInterface(IMFMediaBuffer *iface, REFIID riid, void **out) {
  Buffer *me = buffer_of(iface);
  if (!out) return E_POINTER;
  *out = NULL;
  if (guid_equal(riid, &IID_IMFMediaBuffer) || guid_equal(riid, &IID_IUnknown)) *out = &me->IMFMediaBuffer_iface;
  else if (buffer_is_picture(me) && (guid_equal(riid, &IID_IMF2DBuffer2) || guid_equal(riid, &IID_IMF2DBuffer))) *out = &me->IMF2DBuffer2_iface;
  else if (buffer_is_picture(me) && guid_equal(riid, &IID_IMFGetService)) *out = &me->IMFGetService_iface;
  else if (me->kind == BUFFER_DXGI && guid_equal(riid, &IID_IMFDXGIBuffer)) *out = &me->IMFDXGIBuffer_iface;
  if (!*out) return E_NOINTERFACE;
  InterlockedIncrement(&me->ref);
  return S_OK;
}
static ULONG WINAPI buffer_AddRef(IMFMediaBuffer *iface) { return (ULONG)InterlockedIncrement(&buffer_of(iface)->ref); }
static void picture_unmap(Buffer *b, BOOL written);
static ULONG WINAPI buffer_Release(IMFMediaBuffer *iface) {
  Buffer *me = buffer_of(iface);
  const LONG ref = InterlockedDecrement(&me->ref);
  if (!ref) {
    /* (a program that let go of a locked buffer: what it locked is released with it) */
    if (me->locks2d > 0) picture_unmap(me, FALSE);
    if (me->source) {
      if (me->source_locks > 0) IMFMediaBuffer_Unlock(me->source);
      IMFMediaBuffer_Release(me->source);
    }
    if (me->staging) ID3D11Texture2D_Release(me->staging);
    if (me->context) ID3D11DeviceContext_Release(me->context);
    if (me->texture) ID3D11Texture2D_Release(me->texture);
    if (me->surface) IDirect3DSurface9_Release(me->surface);
    if (me->kind == BUFFER_DXGI) store_destroy(&me->unknowns);
    mf_free(me->linear);
    mf_free(me->allocation);
    DeleteCriticalSection(&me->cs);
    mf_free(me);
  }
  return (ULONG)ref;
}

/* ---- MEMORY ---- */

static HRESULT WINAPI memory_Lock(IMFMediaBuffer *iface, BYTE **data, DWORD *max_length, DWORD *current_length) {
  Buffer *me = buffer_of(iface);
  if (!data) return E_INVALIDARG;
  EnterCriticalSection(&me->cs);
  *data = me->data;
  if (max_length) *max_length = me->max_length;
  if (current_length) *current_length = me->current_length;
  LeaveCriticalSection(&me->cs);
  return S_OK;
}
static HRESULT WINAPI memory_Unlock(IMFMediaBuffer *iface) { return S_OK; }
static HRESULT WINAPI buffer_GetCurrentLength(IMFMediaBuffer *iface, DWORD *length) {
  Buffer *me = buffer_of(iface);
  if (!length) return E_INVALIDARG;
  EnterCriticalSection(&me->cs);
  *length = me->current_length;
  LeaveCriticalSection(&me->cs);
  return S_OK;
}
static HRESULT WINAPI buffer_SetCurrentLength(IMFMediaBuffer *iface, DWORD length) {
  Buffer *me = buffer_of(iface);
  HRESULT hr = S_OK;
  EnterCriticalSection(&me->cs);
  if (length > me->max_length) hr = E_INVALIDARG;
  else me->current_length = length;
  LeaveCriticalSection(&me->cs);
  return hr;
}
static HRESULT WINAPI buffer_GetMaxLength(IMFMediaBuffer *iface, DWORD *length) {
  if (!length) return E_INVALIDARG;
  *length = buffer_of(iface)->max_length;
  return S_OK;
}
static const IMFMediaBufferVtbl memory_vtbl = {
  buffer_QueryInterface, buffer_AddRef, buffer_Release, memory_Lock, memory_Unlock, buffer_GetCurrentLength, buffer_SetCurrentLength, buffer_GetMaxLength,
};

static Buffer *buffer_new(int kind, const IMFMediaBufferVtbl *vtbl) {
  Buffer *me = mf_calloc(sizeof *me);
  if (!me) return NULL;
  me->IMFMediaBuffer_iface.lpVtbl = (void *)vtbl;
  me->ref = 1;
  me->kind = kind;
  InitializeCriticalSection(&me->cs);
  return me;
}
/* `bytes` zeroed bytes at an address that is a multiple of mask + 1 (at least 16). */
static BOOL buffer_allocate(Buffer *me, DWORD bytes, DWORD mask) {
  if (mask < 15) mask = 15;
  if (bytes > 0x7fffffffu - mask) return FALSE;
  if (!(me->allocation = mf_calloc((SIZE_T)bytes + mask))) return FALSE;
  me->data = (BYTE *)(((ULONG_PTR)me->allocation + mask) & ~(ULONG_PTR)mask);
  me->max_length = bytes;
  return TRUE;
}
/* `alignment` is one of the MF_*_BYTE_ALIGNMENT values: the number of bytes to align to, less one. */
EXPORT HRESULT WINAPI MFCreateAlignedMemoryBuffer(DWORD max_length, DWORD alignment, IMFMediaBuffer **buffer) {
  if (!buffer) return E_POINTER;
  *buffer = NULL;
  if ((alignment & (alignment + 1)) || alignment > 0xffff) return E_INVALIDARG;
  Buffer *me = buffer_new(BUFFER_MEMORY, &memory_vtbl);
  if (!me) return E_OUTOFMEMORY;
  if (!buffer_allocate(me, max_length, alignment)) {
    buffer_Release(&me->IMFMediaBuffer_iface);
    return E_OUTOFMEMORY;
  }
  *buffer = &me->IMFMediaBuffer_iface;
  return S_OK;
}
EXPORT HRESULT WINAPI MFCreateMemoryBuffer(DWORD max_length, IMFMediaBuffer **buffer) { return MFCreateAlignedMemoryBuffer(max_length, MF_1_BYTE_ALIGNMENT, buffer); }

/* ---- WRAPPER: the bytes of the other buffer from an offset on. The other buffer is locked for as long as the wrapper is. ---- */

static HRESULT WINAPI wrapper_Lock(IMFMediaBuffer *iface, BYTE **data, DWORD *max_length, DWORD *current_length) {
  Buffer *me = buffer_of(iface);
  HRESULT hr = S_OK;
  if (!data) return E_INVALIDARG;
  EnterCriticalSection(&me->cs);
  if (!me->source_locks) {
    DWORD source_max = 0;
    BYTE *bytes = NULL;
    if (SUCCEEDED(hr = IMFMediaBuffer_Lock(me->source, &bytes, &source_max, NULL))) {
      /* (the other buffer must still have what the wrapper promised when it was made) */
      if (!bytes || source_max < me->offset || source_max - me->offset < me->max_length) {
        IMFMediaBuffer_Unlock(me->source);
        hr = E_UNEXPECTED;
      } else me->source_data = bytes;
    }
  }
  if (SUCCEEDED(hr)) {
    ++me->source_locks;
    *data = me->source_data + me->offset;
    if (max_length) *max_length = me->max_length;
    if (current_length) *current_length = me->current_length;
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
static HRESULT WINAPI wrapper_Unlock(IMFMediaBuffer *iface) {
  Buffer *me = buffer_of(iface);
  HRESULT hr = S_OK;
  EnterCriticalSection(&me->cs);
  if (me->source_locks > 0 && --me->source_locks == 0) {
    me->source_data = NULL;
    hr = IMFMediaBuffer_Unlock(me->source);
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
static const IMFMediaBufferVtbl wrapper_vtbl = {
  buffer_QueryInterface, buffer_AddRef, buffer_Release, wrapper_Lock, wrapper_Unlock, buffer_GetCurrentLength, buffer_SetCurrentLength, buffer_GetMaxLength,
};
/* The wrapper can hold what the other buffer has room for after the offset; `length` of that is in use. */
EXPORT HRESULT WINAPI MFCreateMediaBufferWrapper(IMFMediaBuffer *source, DWORD offset, DWORD length, IMFMediaBuffer **buffer) {
  DWORD source_max = 0;
  HRESULT hr;
  if (!source || !buffer) return E_INVALIDARG;
  *buffer = NULL;
  if (FAILED(hr = IMFMediaBuffer_GetMaxLength(source, &source_max))) return hr;
  if (offset > source_max) return E_INVALIDARG;
  Buffer *me = buffer_new(BUFFER_WRAPPER, &wrapper_vtbl);
  if (!me) return E_OUTOFMEMORY;
  me->source = source;
  IMFMediaBuffer_AddRef(source);
  me->offset = offset;
  me->max_length = source_max - offset;
  me->current_length = length < me->max_length ? length : me->max_length;
  *buffer = &me->IMFMediaBuffer_iface;
  return S_OK;
}

/* ---- The pictures ---- */

/* The rows of the full pitch a picture of `height` rows takes with its chroma planes, a row that is begun counted whole. */
static UINT64 picture_rows(const VideoFormat *f, DWORD height) {
  const UINT64 half = ((UINT64)height + 1) / 2;
  switch (f->layout) {
    case LAYOUT_HALF: return height + half;
    case LAYOUT_DOUBLE: return height + (f->format == FCC_('P', '2', '1', '0') || f->format == FCC_('P', '2', '1', '6') ? height : 2 * half);
    case LAYOUT_NINTH: return height + (((UINT64)height + 3) / 4 + 1) / 2;
    default: return height;
  }
}

/* Copies a picture between its place (rows `pitch` apart in the `mapped_bytes` bytes at `mapped`) and a contiguous block (rows of the format's stride, in
 * `linear_bytes` bytes). Both are walked in memory order, and no row is copied that is not wholly inside both. */
typedef struct PictureCopy {
  BYTE *mapped, *linear;
  SIZE_T mapped_bytes, linear_bytes, mapped_at, linear_at;
  BOOL to_linear;
} PictureCopy;
static void copy_rows(PictureCopy *c, SIZE_T rows, SIZE_T row_bytes, SIZE_T mapped_pitch) {
  for (SIZE_T row = 0; row < rows; ++row) {
    if (c->mapped_at > c->mapped_bytes || row_bytes > c->mapped_bytes - c->mapped_at) return;
    if (c->linear_at > c->linear_bytes || row_bytes > c->linear_bytes - c->linear_at) return;
    if (c->to_linear) memcpy(c->linear + c->linear_at, c->mapped + c->mapped_at, row_bytes);
    else memcpy(c->mapped + c->mapped_at, c->linear + c->linear_at, row_bytes);
    c->mapped_at += mapped_pitch;
    c->linear_at += row_bytes;
  }
}
static void copy_picture(const Buffer *b, BYTE *linear, SIZE_T linear_bytes, BOOL to_linear) {
  const VideoFormat *f = b->format;
  const SIZE_T pitch = (SIZE_T)(b->mapped_pitch < 0 ? -b->mapped_pitch : b->mapped_pitch), stride = video_stride(f, b->width);
  const SIZE_T half_rows = ((SIZE_T)b->height + 1) / 2;
  PictureCopy c = {b->mapped_start, linear, b->mapped_bytes, linear_bytes, 0, 0, to_linear};
  if (!stride || stride > pitch) return;
  copy_rows(&c, b->height, stride, pitch);
  c.mapped_at = pitch * b->height;      /* (the chroma planes begin after the first plane's rows whether or not all of them were copied) */
  switch (f->layout) {
    case LAYOUT_HALF:
      if (f->planar_halves) {
        copy_rows(&c, half_rows, (stride + 1) / 2, pitch / 2);
        c.mapped_at = pitch * b->height + pitch / 2 * half_rows;
        copy_rows(&c, half_rows, (stride + 1) / 2, pitch / 2);
      } else copy_rows(&c, half_rows, stride, pitch);
      break;
    case LAYOUT_DOUBLE:
      if (f->format == FCC_('P', '2', '1', '0') || f->format == FCC_('P', '2', '1', '6')) copy_rows(&c, b->height, stride, pitch);
      else copy_rows(&c, 2 * half_rows, stride, pitch);
      break;
    case LAYOUT_NINTH: {
      const SIZE_T quarter_rows = ((SIZE_T)b->height + 3) / 4;
      copy_rows(&c, quarter_rows, (stride + 3) / 4, pitch / 4);
      c.mapped_at = pitch * b->height + pitch / 4 * quarter_rows;
      copy_rows(&c, quarter_rows, (stride + 3) / 4, pitch / 4);
      break;
    }
    default: break;
  }
}

/* Makes the picture's memory reachable: sets scanline0, mapped_pitch, mapped_start and mapped_bytes. The buffer's lock is held. A texture or surface is
 * always mapped for reading and writing (a later lock of the same mapping may write where the first only read); whether anything goes back to the texture
 * is decided when it is unmapped, from the locks that were taken. */
static HRESULT picture_map(Buffer *b, DWORD flags) {
  (void)flags;
  if (b->kind == BUFFER_PICTURE) {
    const LONG pitch = b->pitch < 0 ? -b->pitch : b->pitch;
    b->mapped_start = b->data;
    b->mapped_bytes = b->max_length;
    b->mapped_pitch = b->pitch;
    b->scanline0 = b->pitch < 0 ? b->data + (SIZE_T)pitch * (b->height - 1) : b->data;
    return S_OK;
  }
  LONG pitch = 0;
  BYTE *bits = NULL;
  if (b->kind == BUFFER_DXGI) {
    D3D11_MAPPED_SUBRESOURCE mapped;
    HRESULT hr;
    if (!b->staging) {
      D3D11_TEXTURE2D_DESC desc;
      ID3D11Device *device = NULL;
      ID3D11Texture2D_GetDesc(b->texture, &desc);
      const UINT mip = desc.MipLevels ? b->subresource % desc.MipLevels : 0;
      desc.Width = desc.Width >> mip ? desc.Width >> mip : 1;
      desc.Height = desc.Height >> mip ? desc.Height >> mip : 1;
      desc.MipLevels = desc.ArraySize = 1;
      desc.SampleDesc.Count = 1;
      desc.SampleDesc.Quality = 0;
      desc.Usage = D3D11_USAGE_STAGING;
      desc.BindFlags = 0;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE;
      desc.MiscFlags = 0;
      ID3D11Texture2D_GetDevice(b->texture, &device);
      if (!device) return E_UNEXPECTED;
      hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &b->staging);
      if (SUCCEEDED(hr)) ID3D11Device_GetImmediateContext(device, &b->context);
      ID3D11Device_Release(device);
      if (FAILED(hr)) return hr;
      if (!b->context) return E_UNEXPECTED;
    }
    /* (the texture's pixels come over for a lock of any kind: a program that writes part of a picture keeps the rest) */
    ID3D11DeviceContext_CopySubresourceRegion(b->context, (ID3D11Resource *)b->staging, 0, 0, 0, 0, (ID3D11Resource *)b->texture, b->subresource, NULL);
    memset(&mapped, 0, sizeof mapped);
    if (FAILED(hr = ID3D11DeviceContext_Map(b->context, (ID3D11Resource *)b->staging, 0, D3D11_MAP_READ_WRITE, 0, &mapped))) return hr;
    if (!mapped.pData || mapped.RowPitch > 0x7fffffffu) {
      ID3D11DeviceContext_Unmap(b->context, (ID3D11Resource *)b->staging, 0);
      return E_UNEXPECTED;
    }
    bits = mapped.pData;
    pitch = (LONG)mapped.RowPitch;
  } else {
    D3DLOCKED_RECT rect;
    HRESULT hr;
    memset(&rect, 0, sizeof rect);
    if (FAILED(hr = IDirect3DSurface9_LockRect(b->surface, &rect, NULL, 0))) return hr;
    if (!rect.pBits || rect.Pitch <= 0) {
      IDirect3DSurface9_UnlockRect(b->surface);
      return E_UNEXPECTED;
    }
    bits = rect.pBits;
    pitch = rect.Pitch;
  }
  /* The bytes the mapping holds: the rows of the picture at the mapping's pitch (with the chroma planes of a format that has them). */
  const UINT64 bytes = b->format ? (UINT64)video_picture_bytes(b->format, (DWORD)pitch, b->height) : (UINT64)pitch * b->height;
  b->mapped_start = bits;
  b->mapped_bytes = bytes <= 0xffffffffu ? (DWORD)bytes : 0xffffffffu;
  const BOOL flip = b->bottom_up && b->format && !b->format->yuv && b->height;
  b->mapped_pitch = flip ? -pitch : pitch;
  b->scanline0 = flip ? bits + (SIZE_T)pitch * (b->height - 1) : bits;
  return S_OK;
}
static void picture_unmap(Buffer *b, BOOL written) {
  if (b->kind == BUFFER_DXGI && b->context && b->staging) {
    ID3D11DeviceContext_Unmap(b->context, (ID3D11Resource *)b->staging, 0);
    if (written) ID3D11DeviceContext_CopySubresourceRegion(b->context, (ID3D11Resource *)b->texture, b->subresource, 0, 0, 0, (ID3D11Resource *)b->staging, 0, NULL);
  } else if (b->kind == BUFFER_SURFACE) {
    IDirect3DSurface9_UnlockRect(b->surface);
  }
  b->scanline0 = b->mapped_start = NULL;
  b->mapped_bytes = 0;
}

/* IMFMediaBuffer of a picture: the contiguous copy. */
static HRESULT WINAPI picture_Lock(IMFMediaBuffer *iface, BYTE **data, DWORD *max_length, DWORD *current_length) {
  Buffer *me = buffer_of(iface);
  HRESULT hr = S_OK;
  if (!data) return E_POINTER;
  EnterCriticalSection(&me->cs);
  if (!me->format) hr = MF_E_INVALIDMEDIATYPE;
  else if (!me->linear && me->locks2d) hr = MF_E_INVALIDREQUEST;
  else if (!me->linear) {
    BYTE *linear = mf_calloc(me->plane_size);
    if (!linear) hr = E_OUTOFMEMORY;
    else if (FAILED(hr = picture_map(me, MF2DBuffer_LockFlags_Read))) mf_free(linear);
    else {
      copy_picture(me, linear, me->plane_size, TRUE);
      picture_unmap(me, FALSE);
      me->linear = linear;
    }
  }
  if (SUCCEEDED(hr)) {
    ++me->locks1d;
    *data = me->linear;
    if (max_length) *max_length = me->plane_size;
    if (current_length) *current_length = me->plane_size;
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
static HRESULT WINAPI picture_Unlock(IMFMediaBuffer *iface) {
  Buffer *me = buffer_of(iface);
  HRESULT hr = S_OK;
  EnterCriticalSection(&me->cs);
  if (me->linear && --me->locks1d == 0) {
    if (SUCCEEDED(hr = picture_map(me, MF2DBuffer_LockFlags_ReadWrite))) {
      copy_picture(me, me->linear, me->plane_size, FALSE);
      picture_unmap(me, TRUE);
    }
    mf_free(me->linear);
    me->linear = NULL;
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
static const IMFMediaBufferVtbl picture_vtbl = {
  buffer_QueryInterface, buffer_AddRef, buffer_Release, picture_Lock, picture_Unlock, buffer_GetCurrentLength, buffer_SetCurrentLength, buffer_GetMaxLength,
};

/* IMF2DBuffer and IMF2DBuffer2 */
static HRESULT WINAPI picture2d_QueryInterface(IMF2DBuffer2 *iface, REFIID riid, void **out) { return buffer_QueryInterface(&buffer_of_2d(iface)->IMFMediaBuffer_iface, riid, out); }
static ULONG WINAPI picture2d_AddRef(IMF2DBuffer2 *iface) { return buffer_AddRef(&buffer_of_2d(iface)->IMFMediaBuffer_iface); }
static ULONG WINAPI picture2d_Release(IMF2DBuffer2 *iface) { return buffer_Release(&buffer_of_2d(iface)->IMFMediaBuffer_iface); }
/* Takes a 2D lock. Memory can be locked any number of times in any way. A texture or surface is mapped by the first lock in that lock's way, and a later
 * lock must agree with it on whether the picture is only written. */
static HRESULT picture_lock2d(Buffer *me, DWORD flags) {
  HRESULT hr = S_OK;
  if (me->linear) return MF_E_UNEXPECTED;
  if (!me->locks2d) hr = picture_map(me, flags);
  else if (me->kind != BUFFER_PICTURE && (me->lock_flags == MF2DBuffer_LockFlags_Write) != (flags == MF2DBuffer_LockFlags_Write)) hr = E_WAS_LOCKED_;
  if (SUCCEEDED(hr)) {
    if (!me->locks2d || (me->lock_flags == MF2DBuffer_LockFlags_Read && flags != MF2DBuffer_LockFlags_Read)) me->lock_flags = flags;
    ++me->locks2d;
  }
  return hr;
}
static HRESULT WINAPI picture2d_Lock2D(IMF2DBuffer2 *iface, BYTE **scanline0, LONG *pitch) {
  Buffer *me = buffer_of_2d(iface);
  HRESULT hr;
  if (!scanline0 || !pitch) return E_POINTER;
  EnterCriticalSection(&me->cs);
  if (SUCCEEDED(hr = picture_lock2d(me, MF2DBuffer_LockFlags_ReadWrite))) {
    *scanline0 = me->scanline0;
    *pitch = me->mapped_pitch;
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
static HRESULT WINAPI picture2d_Unlock2D(IMF2DBuffer2 *iface) {
  Buffer *me = buffer_of_2d(iface);
  HRESULT hr = S_OK;
  EnterCriticalSection(&me->cs);
  if (me->linear || !me->locks2d) hr = E_WAS_UNLOCKED_;
  else if (--me->locks2d == 0) picture_unmap(me, me->lock_flags != MF2DBuffer_LockFlags_Read);
  LeaveCriticalSection(&me->cs);
  return hr;
}
static HRESULT WINAPI picture2d_GetScanline0AndPitch(IMF2DBuffer2 *iface, BYTE **scanline0, LONG *pitch) {
  Buffer *me = buffer_of_2d(iface);
  HRESULT hr = S_OK;
  if (!scanline0 || !pitch) return E_POINTER;
  EnterCriticalSection(&me->cs);
  if (me->linear || !me->locks2d) hr = E_WAS_UNLOCKED_;
  else {
    *scanline0 = me->scanline0;
    *pitch = me->mapped_pitch;
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
/* (the rows of a picture are padded: it is not in the contiguous form) */
static HRESULT WINAPI picture2d_IsContiguousFormat(IMF2DBuffer2 *iface, BOOL *contiguous) {
  if (!contiguous) return E_POINTER;
  *contiguous = FALSE;
  return S_OK;
}
static HRESULT WINAPI picture2d_GetContiguousLength(IMF2DBuffer2 *iface, DWORD *length) {
  if (!length) return E_POINTER;
  *length = buffer_of_2d(iface)->plane_size;
  return S_OK;
}
/* The picture to or from a contiguous block of the caller's, which must be at least GetContiguousLength bytes. */
static HRESULT picture_contiguous_copy(Buffer *me, BYTE *block, DWORD size, BOOL to_block) {
  HRESULT hr;
  if (!block) return E_POINTER;
  EnterCriticalSection(&me->cs);
  if (!me->format) hr = MF_E_INVALIDMEDIATYPE;
  else if (size < me->plane_size) hr = E_INVALIDARG;
  else if (me->linear) {
    /* (the picture is out as a contiguous copy: that copy is the picture for now) */
    if (to_block) memcpy(block, me->linear, me->plane_size);
    else memcpy(me->linear, block, me->plane_size);
    hr = S_OK;
  } else if (me->locks2d) {
    copy_picture(me, block, me->plane_size, to_block);
    hr = S_OK;
  } else if (SUCCEEDED(hr = picture_map(me, to_block ? MF2DBuffer_LockFlags_Read : MF2DBuffer_LockFlags_ReadWrite))) {
    copy_picture(me, block, me->plane_size, to_block);
    picture_unmap(me, !to_block);
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
static HRESULT WINAPI picture2d_ContiguousCopyTo(IMF2DBuffer2 *iface, BYTE *dest, DWORD size) { return picture_contiguous_copy(buffer_of_2d(iface), dest, size, TRUE); }
static HRESULT WINAPI picture2d_ContiguousCopyFrom(IMF2DBuffer2 *iface, const BYTE *source, DWORD size) {
  return picture_contiguous_copy(buffer_of_2d(iface), (BYTE *)source, size, FALSE);
}
static HRESULT WINAPI picture2d_Lock2DSize(IMF2DBuffer2 *iface, MF2DBuffer_LockFlags flags, BYTE **scanline0, LONG *pitch, BYTE **start, DWORD *length) {
  Buffer *me = buffer_of_2d(iface);
  HRESULT hr;
  if (!scanline0 || !pitch || !start || !length) return E_POINTER;
  if (flags != MF2DBuffer_LockFlags_Read && flags != MF2DBuffer_LockFlags_Write && flags != MF2DBuffer_LockFlags_ReadWrite) return E_INVALIDARG;
  EnterCriticalSection(&me->cs);
  if (SUCCEEDED(hr = picture_lock2d(me, flags))) {
    *scanline0 = me->scanline0;
    *pitch = me->mapped_pitch;
    *start = me->mapped_start;
    *length = me->mapped_bytes;
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
/* The picture into another 2D buffer of the same format and size, by way of its contiguous form. */
static HRESULT WINAPI picture2d_Copy2DTo(IMF2DBuffer2 *iface, IMF2DBuffer2 *dest) {
  Buffer *me = buffer_of_2d(iface);
  DWORD dest_length = 0;
  HRESULT hr;
  if (!dest) return E_POINTER;
  if (dest == iface) return S_OK;
  if (FAILED(hr = IMF2DBuffer2_GetContiguousLength(dest, &dest_length))) return hr;
  if (dest_length != me->plane_size) return E_INVALIDARG;
  BYTE *block = mf_alloc(me->plane_size);
  if (!block) return E_OUTOFMEMORY;
  if (SUCCEEDED(hr = picture_contiguous_copy(me, block, me->plane_size, TRUE))) hr = IMF2DBuffer2_ContiguousCopyFrom(dest, block, me->plane_size);
  mf_free(block);
  return hr;
}
static const IMF2DBuffer2Vtbl picture2d_vtbl = {
  picture2d_QueryInterface, picture2d_AddRef, picture2d_Release, picture2d_Lock2D, picture2d_Unlock2D, picture2d_GetScanline0AndPitch, picture2d_IsContiguousFormat,
  picture2d_GetContiguousLength, picture2d_ContiguousCopyTo, picture2d_ContiguousCopyFrom, picture2d_Lock2DSize, picture2d_Copy2DTo,
};

/* IMFGetService: a Direct3D 9 surface buffer gives its surface (MR_BUFFER_SERVICE). The memory and texture buffers have the interface, as in Windows, and no
 * service behind it. */
static HRESULT WINAPI picture_service_QueryInterface(IMFGetService *iface, REFIID riid, void **out) {
  return buffer_QueryInterface(&CONTAINING_RECORD(iface, Buffer, IMFGetService_iface)->IMFMediaBuffer_iface, riid, out);
}
static ULONG WINAPI picture_service_AddRef(IMFGetService *iface) { return buffer_AddRef(&CONTAINING_RECORD(iface, Buffer, IMFGetService_iface)->IMFMediaBuffer_iface); }
static ULONG WINAPI picture_service_Release(IMFGetService *iface) { return buffer_Release(&CONTAINING_RECORD(iface, Buffer, IMFGetService_iface)->IMFMediaBuffer_iface); }
static HRESULT WINAPI picture_service_GetService(IMFGetService *iface, REFGUID service, REFIID riid, void **out) {
  Buffer *me = CONTAINING_RECORD(iface, Buffer, IMFGetService_iface);
  if (!out) return E_POINTER;
  *out = NULL;
  if (me->kind != BUFFER_SURFACE) return E_NOTIMPL;
  if (!service || !guid_equal(service, &MR_BUFFER_SERVICE)) return MF_E_UNSUPPORTED_SERVICE;
  return IDirect3DSurface9_QueryInterface(me->surface, riid, out);
}
static const IMFGetServiceVtbl picture_service_vtbl = {picture_service_QueryInterface, picture_service_AddRef, picture_service_Release, picture_service_GetService};

/* IMFDXGIBuffer */
static Buffer *buffer_of_dxgi(IMFDXGIBuffer *iface) { return CONTAINING_RECORD(iface, Buffer, IMFDXGIBuffer_iface); }
static HRESULT WINAPI dxgibuffer_QueryInterface(IMFDXGIBuffer *iface, REFIID riid, void **out) { return buffer_QueryInterface(&buffer_of_dxgi(iface)->IMFMediaBuffer_iface, riid, out); }
static ULONG WINAPI dxgibuffer_AddRef(IMFDXGIBuffer *iface) { return buffer_AddRef(&buffer_of_dxgi(iface)->IMFMediaBuffer_iface); }
static ULONG WINAPI dxgibuffer_Release(IMFDXGIBuffer *iface) { return buffer_Release(&buffer_of_dxgi(iface)->IMFMediaBuffer_iface); }
static HRESULT WINAPI dxgibuffer_GetResource(IMFDXGIBuffer *iface, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  *out = NULL;
  return ID3D11Texture2D_QueryInterface(buffer_of_dxgi(iface)->texture, riid, out);
}
static HRESULT WINAPI dxgibuffer_GetSubresourceIndex(IMFDXGIBuffer *iface, UINT *index) {
  if (!index) return E_POINTER;
  *index = buffer_of_dxgi(iface)->subresource;
  return S_OK;
}
/* Objects a program keeps with the buffer, by GUID. One of a GUID that is not there is MF_E_NOT_FOUND. */
static HRESULT WINAPI dxgibuffer_GetUnknown(IMFDXGIBuffer *iface, REFIID guid, REFIID riid, void **out) {
  Buffer *me = buffer_of_dxgi(iface);
  PROPVARIANT value;
  HRESULT hr;
  if (!out) return E_POINTER;
  *out = NULL;
  if (!guid || !riid) return E_INVALIDARG;
  if (FAILED(store_get(&me->unknowns, guid, VT_UNKNOWN, &value)) || !value.punkVal) return MF_E_NOT_FOUND;
  hr = IUnknown_QueryInterface(value.punkVal, riid, out);
  value_clear(&value);
  return hr;
}
/* A GUID is set once: a second object for it is refused, and a null pointer takes the GUID's object away. */
static HRESULT WINAPI dxgibuffer_SetUnknown(IMFDXGIBuffer *iface, REFIID guid, IUnknown *unknown) {
  Buffer *me = buffer_of_dxgi(iface);
  HRESULT hr = S_OK;
  if (!guid) return E_INVALIDARG;
  EnterCriticalSection(&me->unknowns.cs);
  AttrItem *item = store_find(&me->unknowns, guid);
  if (!unknown) {
    if (item) {
      value_clear(&item->value);
      *item = me->unknowns.items[--me->unknowns.count];
    }
  } else if (item) hr = HRESULT_FROM_WIN32(ERROR_OBJECT_ALREADY_EXISTS);
  else {
    PROPVARIANT value;
    memset(&value, 0, sizeof value);
    value.vt = VT_UNKNOWN;
    value.punkVal = unknown;
    IUnknown_AddRef(unknown);
    hr = store_put(&me->unknowns, guid, &value);
  }
  LeaveCriticalSection(&me->unknowns.cs);
  return hr;
}
static const IMFDXGIBufferVtbl dxgibuffer_vtbl = {
  dxgibuffer_QueryInterface, dxgibuffer_AddRef, dxgibuffer_Release, dxgibuffer_GetResource, dxgibuffer_GetSubresourceIndex, dxgibuffer_GetUnknown, dxgibuffer_SetUnknown,
};

static Buffer *picture_new(int kind, const VideoFormat *format, DWORD width, DWORD height) {
  Buffer *me = buffer_new(kind, &picture_vtbl);
  if (!me) return NULL;
  me->IMF2DBuffer2_iface.lpVtbl = (void *)&picture2d_vtbl;
  me->IMFGetService_iface.lpVtbl = (void *)&picture_service_vtbl;
  me->IMFDXGIBuffer_iface.lpVtbl = (void *)&dxgibuffer_vtbl;
  me->format = format;
  me->width = width;
  me->height = height;
  if (format) me->plane_size = video_picture_bytes(format, video_stride(format, width), height);
  return me;
}

/* A picture in memory: rows padded to 64 bytes. An RGB picture can be bottom-up (its first row is the last in memory and the pitch negative); a YUV one
 * cannot. */
EXPORT HRESULT WINAPI MFCreate2DMediaBuffer(DWORD width, DWORD height, DWORD fourcc, BOOL bottom_up, IMFMediaBuffer **buffer) {
  if (!buffer) return E_POINTER;
  *buffer = NULL;
  const VideoFormat *f = video_format_of(fourcc);
  if (!f || (f->yuv && bottom_up)) return MF_E_INVALIDMEDIATYPE;
  if (!width || !height) return E_INVALIDARG;
  const DWORD stride = video_stride(f, width);
  if (!stride || stride > 0x7fffffc0u) return E_INVALIDARG;
  const DWORD pitch = (stride + 63) & ~63u;
  const UINT64 bytes = (UINT64)pitch * picture_rows(f, height);
  if (bytes > 0x7fffffffu || !video_picture_bytes(f, stride, height)) return E_OUTOFMEMORY;
  Buffer *me = picture_new(BUFFER_PICTURE, f, width, height);
  if (!me) return E_OUTOFMEMORY;
  if (!buffer_allocate(me, (DWORD)bytes, 63)) {
    buffer_Release(&me->IMFMediaBuffer_iface);
    return E_OUTOFMEMORY;
  }
  me->bottom_up = bottom_up != 0;
  me->pitch = bottom_up ? -(LONG)pitch : (LONG)pitch;
  *buffer = &me->IMFMediaBuffer_iface;
  return S_OK;
}

/* A buffer over one subresource of a Direct3D 11 texture (given as ID3D11Texture2D, or as anything that is one). */
EXPORT HRESULT WINAPI MFCreateDXGISurfaceBuffer(REFIID riid, IUnknown *surface, UINT subresource, BOOL bottom_up, IMFMediaBuffer **buffer) {
  ID3D11Texture2D *texture = NULL;
  D3D11_TEXTURE2D_DESC desc;
  if (!buffer) return E_POINTER;
  *buffer = NULL;
  if (!riid || !surface) return E_INVALIDARG;
  if (FAILED(IUnknown_QueryInterface(surface, &IID_ID3D11Texture2D, (void **)&texture)) || !texture) return E_INVALIDARG;
  memset(&desc, 0, sizeof desc);
  ID3D11Texture2D_GetDesc(texture, &desc);
  const UINT64 subresources = (UINT64)(desc.MipLevels ? desc.MipLevels : 1) * (desc.ArraySize ? desc.ArraySize : 1);
  if (subresource >= subresources) {
    ID3D11Texture2D_Release(texture);
    return E_INVALIDARG;
  }
  const UINT mip = desc.MipLevels ? subresource % desc.MipLevels : 0;
  const DWORD width = desc.Width >> mip ? desc.Width >> mip : 1, height = desc.Height >> mip ? desc.Height >> mip : 1;
  Buffer *me = picture_new(BUFFER_DXGI, video_format_of(MFMapDXGIFormatToDX9Format(desc.Format)), width, height);
  if (!me) {
    ID3D11Texture2D_Release(texture);
    return E_OUTOFMEMORY;
  }
  store_init(&me->unknowns);
  me->texture = texture;
  me->subresource = subresource;
  me->bottom_up = bottom_up != 0;
  me->max_length = me->plane_size;
  *buffer = &me->IMFMediaBuffer_iface;
  return S_OK;
}

/* A buffer over a Direct3D 9 surface. */
EXPORT HRESULT WINAPI MFCreateDXSurfaceBuffer(REFIID riid, IUnknown *surface, BOOL bottom_up, IMFMediaBuffer **buffer) {
  IDirect3DSurface9 *surface9 = NULL;
  D3DSURFACE_DESC desc;
  if (!buffer) return E_POINTER;
  *buffer = NULL;
  if (!riid || !surface || !guid_equal(riid, &IID_IDirect3DSurface9)) return E_INVALIDARG;
  if (FAILED(IUnknown_QueryInterface(surface, &IID_IDirect3DSurface9, (void **)&surface9)) || !surface9) return E_INVALIDARG;
  memset(&desc, 0, sizeof desc);
  if (FAILED(IDirect3DSurface9_GetDesc(surface9, &desc)) || !video_format_of(desc.Format)) {
    IDirect3DSurface9_Release(surface9);
    return MF_E_INVALIDMEDIATYPE;
  }
  Buffer *me = picture_new(BUFFER_SURFACE, video_format_of(desc.Format), desc.Width, desc.Height);
  if (!me) {
    IDirect3DSurface9_Release(surface9);
    return E_OUTOFMEMORY;
  }
  me->surface = surface9;
  me->bottom_up = bottom_up != 0;
  me->max_length = me->plane_size;
  *buffer = &me->IMFMediaBuffer_iface;
  return S_OK;
}

/* A buffer for one sample of a media type: for audio, `duration` (100 ns units) of it, a whole number of blocks and at least `min_length` bytes, aligned as
 * asked (at least 16 bytes); for video, a picture of the type's frame size and subtype. */
EXPORT HRESULT WINAPI MFCreateMediaBufferFromMediaType(IMFMediaType *type, LONGLONG duration, DWORD min_length, DWORD alignment, IMFMediaBuffer **buffer) {
  GUID major, subtype;
  HRESULT hr;
  if (!buffer) return E_POINTER;
  *buffer = NULL;
  if (!type) return E_INVALIDARG;
  if (FAILED(hr = IMFMediaType_GetMajorType(type, &major))) return hr;
  if (guid_equal(&major, &MFMediaType_Audio)) {
    const UINT32 block = type_u32(type, &MF_MT_AUDIO_BLOCK_ALIGNMENT, 0);
    UINT32 rate = type_u32(type, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 0);
    if (alignment & (alignment + 1)) return E_INVALIDARG;
    if (!rate && SUCCEEDED(IMFMediaType_GetGUID(type, &MF_MT_SUBTYPE, &subtype)) && guid_equal(&subtype, &MFAudioFormat_PCM)) {
      const UINT64 pcm = (UINT64)type_u32(type, &MF_MT_AUDIO_SAMPLES_PER_SECOND, 0) * block;
      rate = pcm <= 0xffffffffu ? (UINT32)pcm : 0;
    }
    UINT64 bytes = 0;
    if (duration > 0 && rate) {
      /* (rate * duration / 10^7 without a 128-bit product: whole seconds, then the rest) */
      const UINT64 d = (UINT64)duration;
      bytes = d / 10000000ull > 0x7fffffffu / rate ? 0x80000000ull : d / 10000000ull * rate + d % 10000000ull * rate / 10000000ull;
    }
    if (block && bytes % block) bytes += block - bytes % block;      /* (whole blocks) */
    if (bytes < block) bytes = block;
    if (bytes < min_length) bytes = min_length;
    const DWORD mask = alignment > 15 ? alignment : 15;
    bytes = (bytes + mask) & ~(UINT64)mask;
    if (bytes > 0x7fffffffu) return E_OUTOFMEMORY;
    return MFCreateAlignedMemoryBuffer((DWORD)bytes, mask, buffer);
  }
  if (guid_equal(&major, &MFMediaType_Video)) {
    UINT64 frame = 0;
    if (FAILED(hr = IMFMediaType_GetGUID(type, &MF_MT_SUBTYPE, &subtype))) return hr;
    if (FAILED(hr = IMFMediaType_GetUINT64(type, &MF_MT_FRAME_SIZE, &frame))) return hr;
    const VideoFormat *f = video_format_of_subtype(&subtype);
    if (!f) return MF_E_INVALIDMEDIATYPE;
    /* (an RGB picture is bottom-up when the type's default stride says so) */
    const BOOL bottom_up = !f->yuv && (LONG)type_u32(type, &MF_MT_DEFAULT_STRIDE, 0) < 0;
    return MFCreate2DMediaBuffer((DWORD)(frame >> 32), (DWORD)frame, f->format, bottom_up, buffer);
  }
  return MF_E_INVALIDMEDIATYPE;
}
