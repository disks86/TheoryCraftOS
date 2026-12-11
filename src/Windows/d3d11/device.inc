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

/* Part of d3d11.c: the device itself - what it answers about itself, its two other faces (IDXGIDevice for programs that go from the device to its
 * adapter and factory, ITcosPresenter for dxgi.dll's swap chains), how it is made, and the entry points of the library. */

/* ---- the device's own methods ----------------------------------------------------------------------------------------------------------------------- */

static HRESULT STDMETHODCALLTYPE dev_QueryInterface(Dev *d, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  *out = NULL;
  if (guid_eq(riid, &IID_IUnknown) || guid_eq(riid, &IID_ID3D11Device) || guid_eq(riid, &IID_ID3D11Device1) || guid_eq(riid, &IID_ID3D11Device2) || guid_eq(riid, &IID_ID3D11Device3) ||
      guid_eq(riid, &IID_ID3D11Device4) || guid_eq(riid, &IID_ID3D11Device5) || guid_eq(riid, &IID_ITcosObject))      /* (tcos_object.h: the device itself) */
    *out = d;
  else if (guid_eq(riid, &IID_IDXGIObject) || guid_eq(riid, &IID_IDXGIDevice) || guid_eq(riid, &IID_IDXGIDevice1) || guid_eq(riid, &IID_IDXGIDevice2) ||
           guid_eq(riid, &IID_IDXGIDevice3)) *out = &d->dxgi;      /* (DXGI 1.2: ANGLE needs it to present to another process's window) */
  else if (guid_eq(riid, &IID_ITcosPresenter)) *out = &d->presenter;
  else if ((guid_eq(riid, &IID_ID3D10Device) || guid_eq(riid, &IID_ID3D10Device1)) && d->d10.lpVtbl) *out = &d->d10;      /* (a device Direct3D 10 made: d3d10.inc) */
  else if (guid_eq(riid, &IID_ID3D10Multithread)) *out = &d->d10mt;
  else if ((guid_eq(riid, &IID_ID3D11On12Device) || guid_eq(riid, &IID_ID3D11On12Device1)) && d->on12.lpVtbl) *out = &d->on12;      /* (a device of D3D11On12CreateDevice) */
  else if (guid_eq(riid, &IID_ID3D11VideoDevice) || guid_eq(riid, &IID_ID3D11VideoDevice1) || guid_eq(riid, &IID_ID3D11VideoDevice2)) *out = &d->video;      /* (video.inc) */
  else { dx_no_interface("ID3D11Device", riid); return E_NOINTERFACE; }
  dx_AddRef(OBJ(d));
  return S_OK;
}
static D3D_FEATURE_LEVEL STDMETHODCALLTYPE dev_GetFeatureLevel(Dev *d) { return d->level; }
static UINT STDMETHODCALLTYPE dev_GetCreationFlags(Dev *d) { return d->flags; }
/* (the device is Direct3D 12's below: lost when it is - RemoveDevice of a device D3D11On12CreateDevice was given, or the adapter gone) */
static HRESULT STDMETHODCALLTYPE dev_GetDeviceRemovedReason(Dev *d) { return d->d12 ? ID3D12Device_GetDeviceRemovedReason(d->d12) : S_OK; }
static HRESULT STDMETHODCALLTYPE dev_SetExceptionMode(Dev *d, UINT flags) { (void)d; (void)flags; return S_OK; }
static UINT STDMETHODCALLTYPE dev_GetExceptionMode(Dev *d) { (void)d; return 0; }
static void STDMETHODCALLTYPE dev_GetImmediateContext(Dev *d, ID3D11DeviceContext **out) {
  if (!out) return;
  ctx_AddRef(d->ctx);
  *out = (ID3D11DeviceContext *)d->ctx;
}
/* The quality levels of a multisampled target of `format` with `samples` samples: what Direct3D 12 below says for the format the texture is stored in (one, the
 * standard pattern, for the counts the adapter draws with; 0 for the others). */
static UINT dev_ms_levels_for(Dev *d, DXGI_FORMAT format, UINT samples, UINT bind) {
  if (samples == 1) return 1;
  /* (a typeless format of a depth family made a depth texture - R24G8_TYPELESS, R32_TYPELESS - is the depth format's, not the colour one's it could also be) */
  const TexFormat *f = (bind & D3D11_BIND_DEPTH_STENCIL) ? tex_format_for(format, D3D11_BIND_DEPTH_STENCIL) : NULL;
  if (!f) f = tex_format_for(format, D3D11_BIND_RENDER_TARGET);
  if (!f) f = tex_format_for(format, D3D11_BIND_DEPTH_STENCIL);
  if (!f) return 0;
  D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS q = {f->stored, samples, D3D12_MULTISAMPLE_QUALITY_LEVELS_FLAG_NONE, 0};
  if (FAILED(ID3D12Device_CheckFeatureSupport(d->d12, D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, &q, sizeof q))) return 0;
  return q.NumQualityLevels;
}
static UINT dev_ms_levels(Dev *d, DXGI_FORMAT format, UINT samples) { return dev_ms_levels_for(d, format, samples, 0); }
/* Whether Direct3D 12 below moves the samples of a pixel (ID3D12GraphicsCommandList1::SetSamplePositions): what D3D11_CENTER_MULTISAMPLE_PATTERN is drawn with. */
static BOOL dev_sample_positions(Dev *d) {
  D3D12_FEATURE_DATA_D3D12_OPTIONS2 o;
  memset(&o, 0, sizeof o);
  return SUCCEEDED(ID3D12Device_CheckFeatureSupport(d->d12, D3D12_FEATURE_D3D12_OPTIONS2, &o, sizeof o)) &&
         o.ProgrammableSamplePositionsTier != D3D12_PROGRAMMABLE_SAMPLE_POSITIONS_TIER_NOT_SUPPORTED;
}
/* Whether a format's channels are integers (sampled with Load only, not blended). */
static BOOL format_is_integer(DXGI_FORMAT f) {
  switch (f) {
    case DXGI_FORMAT_R32G32B32A32_UINT: case DXGI_FORMAT_R32G32B32A32_SINT: case DXGI_FORMAT_R32G32B32_UINT: case DXGI_FORMAT_R32G32B32_SINT: case DXGI_FORMAT_R16G16B16A16_UINT:
    case DXGI_FORMAT_R16G16B16A16_SINT: case DXGI_FORMAT_R32G32_UINT: case DXGI_FORMAT_R32G32_SINT: case DXGI_FORMAT_R10G10B10A2_UINT: case DXGI_FORMAT_R8G8B8A8_UINT:
    case DXGI_FORMAT_R8G8B8A8_SINT: case DXGI_FORMAT_R16G16_UINT: case DXGI_FORMAT_R16G16_SINT: case DXGI_FORMAT_R32_UINT: case DXGI_FORMAT_R32_SINT: case DXGI_FORMAT_R8G8_UINT:
    case DXGI_FORMAT_R8G8_SINT: case DXGI_FORMAT_R16_UINT: case DXGI_FORMAT_R16_SINT: case DXGI_FORMAT_R8_UINT: case DXGI_FORMAT_R8_SINT: return TRUE;
    default: return FALSE;
  }
}
static BOOL format_is_typeless(DXGI_FORMAT f) {
  switch (f) {
    case DXGI_FORMAT_R32G32B32A32_TYPELESS: case DXGI_FORMAT_R32G32B32_TYPELESS: case DXGI_FORMAT_R16G16B16A16_TYPELESS: case DXGI_FORMAT_R32G32_TYPELESS: case DXGI_FORMAT_R32G8X24_TYPELESS:
    case DXGI_FORMAT_R10G10B10A2_TYPELESS: case DXGI_FORMAT_R8G8B8A8_TYPELESS: case DXGI_FORMAT_R16G16_TYPELESS: case DXGI_FORMAT_R32_TYPELESS: case DXGI_FORMAT_R24G8_TYPELESS:
    case DXGI_FORMAT_R8G8_TYPELESS: case DXGI_FORMAT_R16_TYPELESS: case DXGI_FORMAT_R8_TYPELESS: case DXGI_FORMAT_BC1_TYPELESS: case DXGI_FORMAT_BC2_TYPELESS: case DXGI_FORMAT_BC3_TYPELESS:
    case DXGI_FORMAT_BC4_TYPELESS: case DXGI_FORMAT_BC5_TYPELESS: case DXGI_FORMAT_BC6H_TYPELESS: case DXGI_FORMAT_BC7_TYPELESS:
    case DXGI_FORMAT_B8G8R8A8_TYPELESS: case DXGI_FORMAT_B8G8R8X8_TYPELESS: return TRUE;
    default: return FALSE;
  }
}
/* What a format may be used for here: textures (volumes, arrays and cubes of the formats the kernel keeps in 32 bits a texel or in blocks), render targets and depth
 * buffers, buffers, vertex and index data. No typed unordered access views (the kernel has none) and no mipmaps made by GenerateMips of a render target's format. */
/* Unordered access to textures of the format, as Direct3D 12 below has it (the kernel's storage images: typed loads and stores, the atomics of R32_UINT / R32_SINT):
 * for a format kept as it is and the planar ones - a format kept wider is not the program's texels to a shader that writes them. D3D11's bits are D3D12's. */
static void dev_uav_support(Dev *d, DXGI_FORMAT format, UINT *support1, UINT *support2) {
  const TexFormat *f = tex_format(format);
  if (!f || (!(f->flags & FMT_PLANAR) && (f->channels || f->packed || (f->flags & (FMT_DEPTH | FMT_BLOCK))))) return;
  D3D12_FEATURE_DATA_FORMAT_SUPPORT s = {format, D3D12_FORMAT_SUPPORT1_NONE, D3D12_FORMAT_SUPPORT2_NONE};
  if (FAILED(ID3D12Device_CheckFeatureSupport(d->d12, D3D12_FEATURE_FORMAT_SUPPORT, &s, sizeof s))) return;
  if (support1) *support1 |= s.Support1 & D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW;
  if (support2)
    *support2 |= s.Support2 & (D3D12_FORMAT_SUPPORT2_UAV_ATOMIC_ADD | D3D12_FORMAT_SUPPORT2_UAV_ATOMIC_BITWISE_OPS | D3D12_FORMAT_SUPPORT2_UAV_ATOMIC_COMPARE_STORE_OR_COMPARE_EXCHANGE |
                               D3D12_FORMAT_SUPPORT2_UAV_ATOMIC_EXCHANGE | D3D12_FORMAT_SUPPORT2_UAV_ATOMIC_SIGNED_MIN_OR_MAX | D3D12_FORMAT_SUPPORT2_UAV_ATOMIC_UNSIGNED_MIN_OR_MAX |
                               D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD | D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE);
}
/* TypedUAVLoadAdditionalFormats: typed loads from unordered access views of every format of the list that feature levels 12_0 and up have (the three R32 formats are every
 * level's) - true where all of them are (dev_uav_support: the formats kept as they are). */
static BOOL dev_typed_uav_loads(Dev *d) {
  static const DXGI_FORMAT formats[] = {DXGI_FORMAT_R32G32B32A32_FLOAT, DXGI_FORMAT_R32G32B32A32_UINT, DXGI_FORMAT_R32G32B32A32_SINT, DXGI_FORMAT_R16G16B16A16_FLOAT,
                                        DXGI_FORMAT_R16G16B16A16_UINT, DXGI_FORMAT_R16G16B16A16_SINT, DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UINT, DXGI_FORMAT_R8G8B8A8_SINT,
                                        DXGI_FORMAT_R16_FLOAT, DXGI_FORMAT_R16_UINT, DXGI_FORMAT_R16_SINT, DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R8_UINT, DXGI_FORMAT_R8_SINT,
                                        DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32_UINT, DXGI_FORMAT_R32_SINT};
  for (UINT i = 0; i < sizeof formats / sizeof formats[0]; ++i) {
    UINT support2 = 0;
    dev_uav_support(d, formats[i], NULL, &support2);
    if (!(support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD)) return FALSE;
  }
  return TRUE;
}

static HRESULT dev_check_format(Dev *d, DXGI_FORMAT format, UINT *support);
/* The tiers of Direct3D 12 below, as Direct3D 11's (the enumerations have the same numbers): tiled resources - Direct3D 12's tier, its tier 4 (arrays with packed levels) Direct3D
 * 11's tier 3, the highest it has (tiled.inc keeps to tier 3's rules: no array of more than one slice with packed levels): 3 on the CPU renderer, 1 on virgl -, and conservative
 * rasterization (tier 1 on the CPU renderer, none on virgl). */
static D3D11_TILED_RESOURCES_TIER dev_tiled_tier(Dev *d) {
  D3D12_FEATURE_DATA_D3D12_OPTIONS o;
  memset(&o, 0, sizeof o);
  if (FAILED(ID3D12Device_CheckFeatureSupport(d->d12, D3D12_FEATURE_D3D12_OPTIONS, &o, sizeof o)) || o.TiledResourcesTier == D3D12_TILED_RESOURCES_TIER_NOT_SUPPORTED)
    return D3D11_TILED_RESOURCES_NOT_SUPPORTED;
  return o.TiledResourcesTier >= D3D12_TILED_RESOURCES_TIER_3 ? D3D11_TILED_RESOURCES_TIER_3 : (D3D11_TILED_RESOURCES_TIER)o.TiledResourcesTier;
}
static D3D11_CONSERVATIVE_RASTERIZATION_TIER dev_conservative_tier(Dev *d) {
  D3D12_FEATURE_DATA_D3D12_OPTIONS o;
  memset(&o, 0, sizeof o);
  if (FAILED(ID3D12Device_CheckFeatureSupport(d->d12, D3D12_FEATURE_D3D12_OPTIONS, &o, sizeof o))) return D3D11_CONSERVATIVE_RASTERIZATION_NOT_SUPPORTED;
  return (D3D11_CONSERVATIVE_RASTERIZATION_TIER)o.ConservativeRasterizationTier;
}
static HRESULT STDMETHODCALLTYPE dev_CheckFormatSupport(Dev *d, DXGI_FORMAT format, UINT *support) {
  const HRESULT hr = dev_check_format(d, format, support);
  if (SUCCEEDED(hr) && support && *support) dev_uav_support(d, format, support, NULL);
  return hr;
}
static HRESULT dev_check_format(Dev *d, DXGI_FORMAT format, UINT *support) {
  if (!support) return E_INVALIDARG;
  *support = 0;
  const TexFormat *planar = tex_format(format);
  if (planar && (planar->flags & FMT_PLANAR)) {
    /* (NV12, P010, P016: 2D textures and arrays of one level that the CPU reaches, sampled and drawn into by views of a plane, what the decoders write - NV12 and P010 -
     * and the video processor reads and writes; no unordered access to them is drawn, no mipmaps, no multisampling) */
    *support = D3D11_FORMAT_SUPPORT_TEXTURE2D | D3D11_FORMAT_SUPPORT_SHADER_LOAD | D3D11_FORMAT_SUPPORT_SHADER_SAMPLE | D3D11_FORMAT_SUPPORT_RENDER_TARGET |
               D3D11_FORMAT_SUPPORT_CPU_LOCKABLE | D3D11_FORMAT_SUPPORT_VIDEO_PROCESSOR_INPUT | D3D11_FORMAT_SUPPORT_VIDEO_PROCESSOR_OUTPUT;
    *support |= D3D11_FORMAT_SUPPORT_DECODER_OUTPUT;      /* (P016: AV1's 12-bit 4:2:0) */
    return S_OK;
  }
  if (planar && (planar->flags & FMT_YUV)) {
    /* (AYUV, Y410, Y416, YUY2, Y210, Y216: 2D textures and arrays the CPU reaches, sampled through views of their pixels' format (AYUV drawn into too), AYUV with mip
     * levels (DXGI's tables give them to AYUV and Y416 alone), what AV1's profiles 1 and 2 decode into, what the video processor reads - and writes where it may be a render
     * target: AYUV; no unordered access is drawn) */
    *support = D3D11_FORMAT_SUPPORT_TEXTURE2D | D3D11_FORMAT_SUPPORT_SHADER_LOAD | D3D11_FORMAT_SUPPORT_SHADER_SAMPLE | D3D11_FORMAT_SUPPORT_CPU_LOCKABLE |
               D3D11_FORMAT_SUPPORT_DECODER_OUTPUT | D3D11_FORMAT_SUPPORT_VIDEO_PROCESSOR_INPUT;
    /* (Y416's levels: Direct3D 12 below has them where it keeps the levels of every image - dev_all_levels; the kernel's 16-bit images have one elsewhere) */
    if (format == DXGI_FORMAT_AYUV || (format == DXGI_FORMAT_Y416 && dev_all_levels(d))) *support |= D3D11_FORMAT_SUPPORT_MIP;
    if (format == DXGI_FORMAT_AYUV) *support |= D3D11_FORMAT_SUPPORT_RENDER_TARGET | D3D11_FORMAT_SUPPORT_VIDEO_PROCESSOR_OUTPUT;
    return S_OK;
  }
  const TexFormat *colour = tex_format_for(format, 0), *depth = tex_format_for(format, D3D11_BIND_DEPTH_STENCIL);
  if (colour && (colour->flags & FMT_EXTRA)) {
    /* (a format whose textures are what the adapter makes of them: Direct3D 12's answer - its bits are Direct3D 11's -; the CPU reaches every texture; a typeless format is the
     * textures and the casts alone; GenerateMips where the format is drawn into, filtered and has levels, and the shadow copies of rtshadow.inc can read it) */
    D3D12_FEATURE_DATA_FORMAT_SUPPORT s12 = {format, D3D12_FORMAT_SUPPORT1_NONE, D3D12_FORMAT_SUPPORT2_NONE};
    if (SUCCEEDED(ID3D12Device_CheckFeatureSupport(d->d12, D3D12_FEATURE_FORMAT_SUPPORT, &s12, sizeof s12)) && s12.Support1) {
      const UINT textures = D3D11_FORMAT_SUPPORT_TEXTURE1D | D3D11_FORMAT_SUPPORT_TEXTURE2D | D3D11_FORMAT_SUPPORT_TEXTURE3D | D3D11_FORMAT_SUPPORT_TEXTURECUBE | D3D11_FORMAT_SUPPORT_MIP;
      const UINT uses = D3D11_FORMAT_SUPPORT_SHADER_LOAD | D3D11_FORMAT_SUPPORT_SHADER_SAMPLE | D3D11_FORMAT_SUPPORT_SHADER_GATHER | D3D11_FORMAT_SUPPORT_RENDER_TARGET |
                        D3D11_FORMAT_SUPPORT_BLENDABLE | D3D11_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET | D3D11_FORMAT_SUPPORT_MULTISAMPLE_RESOLVE;
      *support |= s12.Support1 & (textures | (format_is_typeless(format) ? D3D11_FORMAT_SUPPORT_RENDER_TARGET : uses));
      if (*support & textures) *support |= D3D11_FORMAT_SUPPORT_CPU_LOCKABLE;
      if (format_is_typeless(format)) *support |= D3D11_FORMAT_SUPPORT_CAST_WITHIN_BIT_LAYOUT;
      FLOAT probe[4];
      const BYTE zero[16] = {0};
      if ((*support & D3D11_FORMAT_SUPPORT_RENDER_TARGET) && (*support & D3D11_FORMAT_SUPPORT_SHADER_SAMPLE) && (*support & D3D11_FORMAT_SUPPORT_MIP) && texel_decode(colour->stored, zero, probe))
        *support |= D3D11_FORMAT_SUPPORT_MIP_AUTOGEN;
    }
  } else if (colour) {
    const BOOL layered = colour->stored_bpp == 4 || (colour->flags & FMT_BLOCK);      /* (the kernel's volumes, arrays and cubes: 32-bit texels or blocks) */
    *support |= D3D11_FORMAT_SUPPORT_TEXTURE1D | D3D11_FORMAT_SUPPORT_TEXTURE2D | D3D11_FORMAT_SUPPORT_MIP | D3D11_FORMAT_SUPPORT_CPU_LOCKABLE;
    if (layered) *support |= D3D11_FORMAT_SUPPORT_TEXTURE3D | D3D11_FORMAT_SUPPORT_TEXTURECUBE;
    if (!format_is_typeless(format)) {
      *support |= D3D11_FORMAT_SUPPORT_SHADER_LOAD;
      if (!format_is_integer(format)) *support |= D3D11_FORMAT_SUPPORT_SHADER_SAMPLE | D3D11_FORMAT_SUPPORT_SHADER_GATHER;
    } else *support |= D3D11_FORMAT_SUPPORT_CAST_WITHIN_BIT_LAYOUT;
    FLOAT probe[4];
    const BYTE zero[16] = {0};
    if (colour->flags & FMT_TARGET) {
      *support |= D3D11_FORMAT_SUPPORT_RENDER_TARGET;
      if (texel_decode(colour->stored, zero, probe) && !format_is_integer(format)) *support |= D3D11_FORMAT_SUPPORT_MIP_AUTOGEN;      /* (GenerateMips: rtshadow.inc) */
      if (!format_is_integer(format) && !format_is_typeless(format)) *support |= D3D11_FORMAT_SUPPORT_BLENDABLE;
    }
    if (format == DXGI_FORMAT_B8G8R8A8_UNORM || format == DXGI_FORMAT_R8G8B8A8_UNORM || format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB || format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
        format == DXGI_FORMAT_R16G16B16A16_FLOAT || format == DXGI_FORMAT_R10G10B10A2_UNORM)
      *support |= D3D11_FORMAT_SUPPORT_DISPLAY;      /* (what dxgi.dll's swap chains have) */
    if (format == DXGI_FORMAT_B8G8R8A8_UNORM || format == DXGI_FORMAT_B8G8R8X8_UNORM || format == DXGI_FORMAT_R8G8B8A8_UNORM || format == DXGI_FORMAT_R10G10B10A2_UNORM ||
        format == DXGI_FORMAT_R16G16B16A16_FLOAT)
      *support |= D3D11_FORMAT_SUPPORT_VIDEO_PROCESSOR_INPUT | D3D11_FORMAT_SUPPORT_VIDEO_PROCESSOR_OUTPUT;      /* (the video processor's RGB formats: video.inc) */
  } else if (depth) {
    *support |= D3D11_FORMAT_SUPPORT_TEXTURE1D | D3D11_FORMAT_SUPPORT_TEXTURE2D | D3D11_FORMAT_SUPPORT_DEPTH_STENCIL | D3D11_FORMAT_SUPPORT_MIP;
    if (format_is_typeless(format)) *support |= D3D11_FORMAT_SUPPORT_CAST_WITHIN_BIT_LAYOUT;
  }
  /* (the views of depth textures: their depth sampled, compared and gathered, their stencil loaded; R32_FLOAT and R16_UNORM textures are compared too) */
  switch (format) {
    case DXGI_FORMAT_R24_UNORM_X8_TYPELESS: case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
      *support |= D3D11_FORMAT_SUPPORT_TEXTURE1D | D3D11_FORMAT_SUPPORT_TEXTURE2D | D3D11_FORMAT_SUPPORT_TEXTURECUBE | D3D11_FORMAT_SUPPORT_MIP | D3D11_FORMAT_SUPPORT_SHADER_LOAD |
                  D3D11_FORMAT_SUPPORT_SHADER_SAMPLE | D3D11_FORMAT_SUPPORT_SHADER_SAMPLE_COMPARISON | D3D11_FORMAT_SUPPORT_SHADER_GATHER | D3D11_FORMAT_SUPPORT_SHADER_GATHER_COMPARISON;
      break;
    case DXGI_FORMAT_X24_TYPELESS_G8_UINT: case DXGI_FORMAT_X32_TYPELESS_G8X24_UINT:
      *support |= D3D11_FORMAT_SUPPORT_TEXTURE1D | D3D11_FORMAT_SUPPORT_TEXTURE2D | D3D11_FORMAT_SUPPORT_TEXTURECUBE | D3D11_FORMAT_SUPPORT_SHADER_LOAD;
      break;
    case DXGI_FORMAT_R32_FLOAT: case DXGI_FORMAT_R16_UNORM: *support |= D3D11_FORMAT_SUPPORT_SHADER_SAMPLE_COMPARISON | D3D11_FORMAT_SUPPORT_SHADER_GATHER_COMPARISON; break;
    default: break;
  }
  if (buffer_format_bytes(format)) *support |= D3D11_FORMAT_SUPPORT_BUFFER;
  if (element_bytes(format)) *support |= D3D11_FORMAT_SUPPORT_IA_VERTEX_BUFFER;      /* (read by the device, or converted for it: dev_CreateInputLayout) */
  if (format == DXGI_FORMAT_R32_FLOAT || format == DXGI_FORMAT_R32G32_FLOAT || format == DXGI_FORMAT_R32G32B32_FLOAT || format == DXGI_FORMAT_R32G32B32A32_FLOAT)
    *support |= D3D11_FORMAT_SUPPORT_SO_BUFFER;
  if (format == DXGI_FORMAT_R16_UINT || format == DXGI_FORMAT_R32_UINT) *support |= D3D11_FORMAT_SUPPORT_IA_INDEX_BUFFER;
  if ((*support & (D3D11_FORMAT_SUPPORT_RENDER_TARGET | D3D11_FORMAT_SUPPORT_DEPTH_STENCIL)) && dev_ms_levels(d, format, 4)) {
    /* (drawn into and resolved; read by shaders - Texture2DMS Load - where the adapter reads samples: graphics::DeviceFeature3 bit 0 of colour images, bit 2 of depth buffers, whose
     * views' formats say so) */
    *support |= D3D11_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET | D3D11_FORMAT_SUPPORT_MULTISAMPLE_RESOLVE;
    if ((*support & D3D11_FORMAT_SUPPORT_RENDER_TARGET) && (TcosD3D12DeviceFeatures3(d->d12) & 1u)) *support |= D3D11_FORMAT_SUPPORT_MULTISAMPLE_LOAD;
  }
  if ((format == DXGI_FORMAT_R24_UNORM_X8_TYPELESS || format == DXGI_FORMAT_X24_TYPELESS_G8_UINT || format == DXGI_FORMAT_R32_FLOAT) && dev_ms_levels(d, DXGI_FORMAT_D24_UNORM_S8_UINT, 4) &&
      (TcosD3D12DeviceFeatures3(d->d12) & (1u << 2)))
    *support |= D3D11_FORMAT_SUPPORT_MULTISAMPLE_LOAD;      /* (a multisampled depth buffer's views) */
  return *support ? S_OK : E_FAIL;
}
static HRESULT STDMETHODCALLTYPE dev_CheckMultisampleQualityLevels(Dev *d, DXGI_FORMAT format, UINT samples, UINT *levels) {
  if (!levels) return E_INVALIDARG;
  *levels = samples >= 1 && samples <= D3D11_MAX_MULTISAMPLE_SAMPLE_COUNT ? dev_ms_levels(d, format, samples) : 0;
  return S_OK;
}
/* What the device can do beyond its feature level. Every answer is what this runtime and Direct3D 12 below do: no driver command lists or concurrent creates (the runtime
 * records deferred contexts itself), no doubles; Direct3D 11.1's options (OPTIONS: ClearView, overlapping copies, constant buffer windows and parts, NO_OVERWRITE maps,
 * Discard, forced sample counts from feature level 11_1); tiled resources, conservative rasterization, rasterizer ordered views and typed unordered access loads as Direct3D 12
 * below has them. The structure must be the size of the feature's. */
static HRESULT STDMETHODCALLTYPE dev_CheckFeatureSupport(Dev *d, D3D11_FEATURE feature, void *data, UINT size) {
  if (!data) return E_INVALIDARG;
#define FEATURE_SIZE(type) do { if (size != sizeof(type)) return E_INVALIDARG; } while (0)
  switch (feature) {
    case D3D11_FEATURE_THREADING: FEATURE_SIZE(D3D11_FEATURE_DATA_THREADING); break;
    case D3D11_FEATURE_DOUBLES: FEATURE_SIZE(D3D11_FEATURE_DATA_DOUBLES); break;
    case D3D11_FEATURE_D3D10_X_HARDWARE_OPTIONS: FEATURE_SIZE(D3D11_FEATURE_DATA_D3D10_X_HARDWARE_OPTIONS); break;
    case D3D11_FEATURE_FORMAT_SUPPORT: {
      FEATURE_SIZE(D3D11_FEATURE_DATA_FORMAT_SUPPORT);
      D3D11_FEATURE_DATA_FORMAT_SUPPORT *f = data;
      return dev_CheckFormatSupport(d, f->InFormat, &f->OutFormatSupport);
    }
    case D3D11_FEATURE_FORMAT_SUPPORT2: {
      /* (unordered access to textures: typed loads and stores, the atomics of R32_UINT and R32_SINT; tiled textures; no shareable-only formats) */
      FEATURE_SIZE(D3D11_FEATURE_DATA_FORMAT_SUPPORT2);
      D3D11_FEATURE_DATA_FORMAT_SUPPORT2 *f = data;
      UINT first = 0;
      f->OutFormatSupport2 = 0;
      const HRESULT hr = dev_CheckFormatSupport(d, f->InFormat, &first);
      if (SUCCEEDED(hr)) dev_uav_support(d, f->InFormat, NULL, &f->OutFormatSupport2);
      if (SUCCEEDED(hr) && tex_tiled_format(d, f->InFormat)) f->OutFormatSupport2 |= D3D11_FORMAT_SUPPORT2_TILED;      /* (tiled.inc) */
      return hr;
    }
    case D3D11_FEATURE_D3D11_OPTIONS: {
      FEATURE_SIZE(D3D11_FEATURE_DATA_D3D11_OPTIONS);
      D3D11_FEATURE_DATA_D3D11_OPTIONS *o = data;
      memset(o, 0, size);
      /* (Discard*: what a discarded resource holds is undefined, keeping it is allowed; CopySubresourceRegion1's and UpdateSubresource1's flags are promises the copy keeps
       * either way; ClearView; overlapping copies within a subresource, through memory - tex_copy_slow, buf_copy -; parts of constant buffers on whole constants; constant
       * buffer windows of *SetConstantBuffers1; NO_OVERWRITE maps of dynamic constant buffers and of buffers read as shader resources; textures of any format, levels and
       * slices shared - the NT and legacy handles of d3d12.dll) */
      o->DiscardAPIsSeenByDriver = o->FlagsForUpdateAndCopySeenByDriver = TRUE;
      o->ClearView = o->CopyWithOverlap = o->ConstantBufferPartialUpdate = o->ConstantBufferOffsetting = o->MapNoOverwriteOnDynamicConstantBuffer = TRUE;
      o->MapNoOverwriteOnDynamicBufferSRV = TRUE;
      o->ExtendedResourceSharing = TRUE;
      o->OutputMergerLogicOp = dev_logic_ops(d);      /* (Direct3D 12's: the kernel's logic operations) */
      /* (ForcedSampleCount - UAV-only rendering with 1 .. 16 samples, a multisampled render target with 1 - from feature level 11_1 on, which needs the kernel's forced sample
       * count: below it the rasterizer state takes none. No msad4 or doubles: D3D11_FEATURE_DOUBLES) */
      o->UAVOnlyRenderingForcedSampleCount = o->MultisampleRTVWithForcedSampleCountOne = d->level >= D3D_FEATURE_LEVEL_11_1;
      return S_OK;
    }
    case D3D11_FEATURE_ARCHITECTURE_INFO: FEATURE_SIZE(D3D11_FEATURE_DATA_ARCHITECTURE_INFO); break;      /* (not a tile-based deferred renderer) */
    case D3D11_FEATURE_D3D9_OPTIONS: {
      FEATURE_SIZE(D3D11_FEATURE_DATA_D3D9_OPTIONS);
      ((D3D11_FEATURE_DATA_D3D9_OPTIONS *)data)->FullNonPow2TextureSupport = TRUE;
      return S_OK;
    }
    case D3D11_FEATURE_SHADER_MIN_PRECISION_SUPPORT: FEATURE_SIZE(D3D11_FEATURE_DATA_SHADER_MIN_PRECISION_SUPPORT); break;      /* (every stage computes in 32 bits) */
    case D3D11_FEATURE_D3D9_SHADOW_SUPPORT: FEATURE_SIZE(D3D11_FEATURE_DATA_D3D9_SHADOW_SUPPORT); break;
    case D3D11_FEATURE_D3D11_OPTIONS1: {
      /* (tiled resources: tier 1, over Direct3D 12's reserved resources - tiled.inc; min/max filtering where the kernel's device has kFeature2SamplerReductions - the CPU renderer -;
       * no ClearView of depth formats or Map of default buffers) */
      FEATURE_SIZE(D3D11_FEATURE_DATA_D3D11_OPTIONS1);
      memset(data, 0, size);
      ((D3D11_FEATURE_DATA_D3D11_OPTIONS1 *)data)->TiledResourcesTier = dev_tiled_tier(d);
      {
        UINT features2 = 0;
        if (FAILED(TcosD3D12DeviceFeatures(d->d12, NULL, &features2))) features2 = 0;      /* (none: not d3d12.dll's device) */
        ((D3D11_FEATURE_DATA_D3D11_OPTIONS1 *)data)->MinMaxFiltering = (features2 & (1u << 19)) ? TRUE : FALSE;
      }
      return S_OK;
    }
    case D3D11_FEATURE_D3D9_SIMPLE_INSTANCING_SUPPORT: {
      FEATURE_SIZE(D3D11_FEATURE_DATA_D3D9_SIMPLE_INSTANCING_SUPPORT);
      ((D3D11_FEATURE_DATA_D3D9_SIMPLE_INSTANCING_SUPPORT *)data)->SimpleInstancingSupported = TRUE;
      return S_OK;
    }
    case D3D11_FEATURE_MARKER_SUPPORT: FEATURE_SIZE(D3D11_FEATURE_DATA_MARKER_SUPPORT); break;      /* (no profiling markers reach a driver) */
    case D3D11_FEATURE_D3D9_OPTIONS1: {
      FEATURE_SIZE(D3D11_FEATURE_DATA_D3D9_OPTIONS1);
      D3D11_FEATURE_DATA_D3D9_OPTIONS1 *o = data;
      memset(o, 0, size);
      o->FullNonPow2TextureSupported = TRUE;
      o->SimpleInstancingSupported = TRUE;
      return S_OK;
    }
    case D3D11_FEATURE_D3D11_OPTIONS2: {
      /* (conservative rasterization: Direct3D 12's tier below; tiled resources tier 1; textures of default usage the CPU maps, in the row-major and the standard swizzle
       * layouts too - layout.inc; the memory is the CPU's where Direct3D 12 says the adapter is UMA) */
      FEATURE_SIZE(D3D11_FEATURE_DATA_D3D11_OPTIONS2);
      D3D11_FEATURE_DATA_D3D11_OPTIONS2 *o = data;
      memset(o, 0, size);
      o->ConservativeRasterizationTier = dev_conservative_tier(d);
      o->ROVsSupported = dev_rovs(d);      /* (rasterizer ordered views: Direct3D 12's - the CPU renderer and Venus) */
      o->TypedUAVLoadAdditionalFormats = dev_typed_uav_loads(d);
      o->TiledResourcesTier = dev_tiled_tier(d);
      o->MapOnDefaultTextures = TRUE;
      o->StandardSwizzle = TRUE;
      D3D12_FEATURE_DATA_ARCHITECTURE arch = {0, FALSE, FALSE, FALSE};
      if (SUCCEEDED(ID3D12Device_CheckFeatureSupport(d->d12, D3D12_FEATURE_ARCHITECTURE, &arch, sizeof arch))) o->UnifiedMemoryArchitecture = arch.UMA;
      return S_OK;
    }
    case D3D11_FEATURE_D3D11_OPTIONS3: {
      /* (Direct3D 12's: a vertex or domain shader's SV_RenderTargetArrayIndex and SV_ViewportArrayIndex reach the rasterizer on the devices that take them) */
      FEATURE_SIZE(D3D11_FEATURE_DATA_D3D11_OPTIONS3);
      D3D12_FEATURE_DATA_D3D12_OPTIONS o12;
      memset(&o12, 0, sizeof o12);
      const HRESULT hr = ID3D12Device_CheckFeatureSupport(d->d12, D3D12_FEATURE_D3D12_OPTIONS, &o12, sizeof o12);
      if (FAILED(hr)) return hr;
      ((D3D11_FEATURE_DATA_D3D11_OPTIONS3 *)data)->VPAndRTArrayIndexFromAnyShaderFeedingRasterizer = o12.VPAndRTArrayIndexFromAnyShaderFeedingRasterizerSupportedWithoutGSEmulation;
      return S_OK;
    }
    case D3D11_FEATURE_GPU_VIRTUAL_ADDRESS_SUPPORT: {
      /* (Direct3D 12's answer: the same address space) */
      FEATURE_SIZE(D3D11_FEATURE_DATA_GPU_VIRTUAL_ADDRESS_SUPPORT);
      D3D11_FEATURE_DATA_GPU_VIRTUAL_ADDRESS_SUPPORT *g = data;
      D3D12_FEATURE_DATA_GPU_VIRTUAL_ADDRESS_SUPPORT g12 = {0, 0};
      const HRESULT hr = ID3D12Device_CheckFeatureSupport(d->d12, D3D12_FEATURE_GPU_VIRTUAL_ADDRESS_SUPPORT, &g12, sizeof g12);
      if (FAILED(hr)) return hr;
      g->MaxGPUVirtualAddressBitsPerResource = g12.MaxGPUVirtualAddressBitsPerResource;
      g->MaxGPUVirtualAddressBitsPerProcess = g12.MaxGPUVirtualAddressBitsPerProcess;
      return S_OK;
    }
    case D3D11_FEATURE_D3D11_OPTIONS4:
      /* (NV12 textures share as other textures do, every plane of every slice: tex_make) */
      FEATURE_SIZE(D3D11_FEATURE_DATA_D3D11_OPTIONS4);
      ((D3D11_FEATURE_DATA_D3D11_OPTIONS4 *)data)->ExtendedNV12SharedTextureSupported = TRUE;
      return S_OK;
    case D3D11_FEATURE_SHADER_CACHE: FEATURE_SIZE(D3D11_FEATURE_DATA_SHADER_CACHE); break;      /* (D3D11_SHADER_CACHE_SUPPORT_NONE) */
    case D3D11_FEATURE_D3D11_OPTIONS5: {
      /* (resources and fences share through NT handles; the formats that share are Direct3D 12's tier) */
      FEATURE_SIZE(D3D11_FEATURE_DATA_D3D11_OPTIONS5);
      D3D12_FEATURE_DATA_D3D12_OPTIONS4 o12;
      memset(&o12, 0, sizeof o12);
      const HRESULT hr = ID3D12Device_CheckFeatureSupport(d->d12, D3D12_FEATURE_D3D12_OPTIONS4, &o12, sizeof o12);
      if (FAILED(hr)) return hr;
      ((D3D11_FEATURE_DATA_D3D11_OPTIONS5 *)data)->SharedResourceTier = (D3D11_SHARED_RESOURCE_TIER)o12.SharedResourceCompatibilityTier;
      return S_OK;
    }
    default: return E_INVALIDARG;
  }
#undef FEATURE_SIZE
  memset(data, 0, size);
  return S_OK;
}

/* ---- IDXGIDevice -------------------------------------------------------------------------------------------------------------------------------------- */

static HRESULT STDMETHODCALLTYPE dxgi_QueryInterface(IDXGIDevice1 *p, REFIID riid, void **out) { return dev_QueryInterface(dev_of_dxgi(p), riid, out); }
static ULONG STDMETHODCALLTYPE dxgi_AddRef(IDXGIDevice1 *p) { return dx_AddRef(OBJ(dev_of_dxgi(p))); }
static ULONG STDMETHODCALLTYPE dxgi_Release(IDXGIDevice1 *p) { return dx_Release(OBJ(dev_of_dxgi(p))); }
static HRESULT STDMETHODCALLTYPE dxgi_SetPrivateData(IDXGIDevice1 *p, REFGUID guid, UINT size, const void *data) { return dx_SetPrivateData(OBJ(dev_of_dxgi(p)), guid, size, data); }
static HRESULT STDMETHODCALLTYPE dxgi_SetPrivateDataInterface(IDXGIDevice1 *p, REFGUID guid, const IUnknown *object) { return dx_SetPrivateDataInterface(OBJ(dev_of_dxgi(p)), guid, object); }
static HRESULT STDMETHODCALLTYPE dxgi_GetPrivateData(IDXGIDevice1 *p, REFGUID guid, UINT *size, void *data) { return dx_GetPrivateData(OBJ(dev_of_dxgi(p)), guid, size, data); }
static HRESULT STDMETHODCALLTYPE dxgi_GetParent(IDXGIDevice1 *p, REFIID riid, void **out) { return IDXGIAdapter_QueryInterface(dev_of_dxgi(p)->adapter, riid, out); }
static HRESULT STDMETHODCALLTYPE dxgi_GetAdapter(IDXGIDevice1 *p, IDXGIAdapter **out) {
  if (!out) return E_INVALIDARG;
  *out = dev_of_dxgi(p)->adapter;
  IDXGIAdapter_AddRef(*out);
  return S_OK;
}
/* IDXGIDevice::CreateSurface: `count` 2D textures of one level and one layer, each handed out as its IDXGISurface. DXGI_USAGE says what they are bound as
 * (DXGI_USAGE_RENDER_TARGET_OUTPUT a render target, SHADER_INPUT a shader resource, UNORDERED_ACCESS unordered access) and its CPU access field the usage: none
 * default, DYNAMIC dynamic (written), READ_WRITE and SCRATCH staging (read and written). A DXGI_SHARED_RESOURCE with a handle opens that shared surface instead (one).
 * What Direct3D 11 refuses of the description is refused (E_INVALIDARG); on a failure none is kept. */
static HRESULT STDMETHODCALLTYPE dev_OpenSharedResource(Dev *d, HANDLE handle, REFIID riid, void **out);      /* (interop.inc) */
static HRESULT STDMETHODCALLTYPE dxgi_CreateSurface(IDXGIDevice1 *p, const DXGI_SURFACE_DESC *desc, UINT count, DXGI_USAGE usage, const DXGI_SHARED_RESOURCE *shared, IDXGISurface **out) {
  Dev *d = dev_of_dxgi(p);
  if (!out || !desc || !count) return E_INVALIDARG;
  for (UINT i = 0; i < count; ++i) out[i] = NULL;
  if (shared && shared->Handle) {
    if (count != 1) return E_INVALIDARG;
    return dev_OpenSharedResource(d, shared->Handle, &IID_IDXGISurface, (void **)&out[0]);
  }
  const UINT known = DXGI_CPU_ACCESS_FIELD | DXGI_USAGE_SHADER_INPUT | DXGI_USAGE_RENDER_TARGET_OUTPUT | DXGI_USAGE_BACK_BUFFER | DXGI_USAGE_SHARED | DXGI_USAGE_READ_ONLY |
                     DXGI_USAGE_DISCARD_ON_PRESENT | DXGI_USAGE_UNORDERED_ACCESS;
  if (usage & ~(DXGI_USAGE)known) return E_INVALIDARG;
  D3D11_TEXTURE2D_DESC t = {desc->Width, desc->Height, 1, 1, desc->Format, desc->SampleDesc, D3D11_USAGE_DEFAULT, 0, 0, 0};
  switch (usage & DXGI_CPU_ACCESS_FIELD) {
    case DXGI_CPU_ACCESS_NONE: break;
    case DXGI_CPU_ACCESS_DYNAMIC: t.Usage = D3D11_USAGE_DYNAMIC; t.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE; break;
    case DXGI_CPU_ACCESS_READ_WRITE: case DXGI_CPU_ACCESS_SCRATCH: t.Usage = D3D11_USAGE_STAGING; t.CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE; break;
    default: return E_INVALIDARG;
  }
  if (usage & DXGI_USAGE_RENDER_TARGET_OUTPUT) t.BindFlags |= D3D11_BIND_RENDER_TARGET;
  if (usage & DXGI_USAGE_SHADER_INPUT) t.BindFlags |= D3D11_BIND_SHADER_RESOURCE;
  if (usage & DXGI_USAGE_UNORDERED_ACCESS) t.BindFlags |= D3D11_BIND_UNORDERED_ACCESS;
  HRESULT hr = S_OK;
  for (UINT i = 0; SUCCEEDED(hr) && i < count; ++i) {
    ID3D11Texture2D *texture = NULL;
    hr = dev_CreateTexture2D(d, &t, NULL, &texture);
    if (SUCCEEDED(hr)) {
      hr = ID3D11Texture2D_QueryInterface(texture, &IID_IDXGISurface, (void **)&out[i]);
      ID3D11Texture2D_Release(texture);
    }
  }
  if (FAILED(hr))
    for (UINT i = 0; i < count; ++i)
      if (out[i]) { IDXGISurface_Release(out[i]); out[i] = NULL; }
  return hr;
}
static HRESULT STDMETHODCALLTYPE dxgi_QueryResourceResidency(IDXGIDevice1 *p, IUnknown *const *resources, DXGI_RESIDENCY *status, UINT count) {
  (void)p; (void)resources;
  for (UINT i = 0; status && i < count; ++i) status[i] = DXGI_RESIDENCY_FULLY_RESIDENT;
  return S_OK;
}
/* The priority of the device's GPU work, -7 .. 7 (E_INVALIDARG outside): the priority of its queue among the process's queues in the kernel's GPU scheduler
 * (ITcosPresenter::SetGpuPriority of the Direct3D 12 queue below), which runs the work of the higher one first. */
static HRESULT queue_gpu_priority(Dev *d, INT priority) {
  ITcosPresenter *inner = NULL;
  if (FAILED(ID3D12CommandQueue_QueryInterface(d->queue, &IID_ITcosPresenter, (void **)&inner))) return E_FAIL;
  const HRESULT hr = inner->lpVtbl->SetGpuPriority(inner, priority);
  inner->lpVtbl->Release(inner);
  return hr;
}
static HRESULT STDMETHODCALLTYPE dxgi_SetGPUThreadPriority(IDXGIDevice1 *p, INT priority) {
  Dev *d = dev_of_dxgi(p);
  if (priority < -7 || priority > 7) return E_INVALIDARG;
  const HRESULT hr = queue_gpu_priority(d, priority);
  if (SUCCEEDED(hr)) d->gpu_priority = priority;
  return hr;
}
static HRESULT STDMETHODCALLTYPE dxgi_GetGPUThreadPriority(IDXGIDevice1 *p, INT *priority) {
  if (!priority) return E_POINTER;
  *priority = dev_of_dxgi(p)->gpu_priority;
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE dxgi_SetMaximumFrameLatency(IDXGIDevice1 *p, UINT latency) { (void)p; (void)latency; return S_OK; }
static HRESULT STDMETHODCALLTYPE dxgi_GetMaximumFrameLatency(IDXGIDevice1 *p, UINT *latency) { (void)p; if (latency) *latency = 3; return S_OK; }
/* IDXGIDevice2 and 3: memory is never taken back from a resource, so an offered one is always reclaimed intact; the queue runs each list before it returns,
 * so the work before an EnqueueSetEvent is done when it is called. */
static HRESULT STDMETHODCALLTYPE dxgi_OfferResources(IDXGIDevice1 *p, UINT count, IDXGIResource *const *resources, DXGI_OFFER_RESOURCE_PRIORITY priority) {
  (void)p; (void)priority;
  return count && !resources ? E_INVALIDARG : S_OK;
}
static HRESULT STDMETHODCALLTYPE dxgi_ReclaimResources(IDXGIDevice1 *p, UINT count, IDXGIResource *const *resources, BOOL *discarded) {
  (void)p;
  if (count && !resources) return E_INVALIDARG;
  for (UINT i = 0; discarded && i < count; ++i) discarded[i] = FALSE;
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE dxgi_EnqueueSetEvent(IDXGIDevice1 *p, HANDLE event) {
  Dev *d = dev_of_dxgi(p);
  if (!event) return E_INVALIDARG;
  EnterCriticalSection(&d->lock);
  flush(d);
  LeaveCriticalSection(&d->lock);
  return SetEvent(event) ? S_OK : E_INVALIDARG;
}
static void STDMETHODCALLTYPE dxgi_Trim(IDXGIDevice1 *p) { (void)p; }
#define DXGI_SLOT(name) .name = (__typeof__(((IDXGIDevice3Vtbl *)0)->name))dxgi_##name
static const IDXGIDevice3Vtbl g_dxgi_vtbl = {
    DXGI_SLOT(QueryInterface), DXGI_SLOT(AddRef), DXGI_SLOT(Release), DXGI_SLOT(SetPrivateData), DXGI_SLOT(SetPrivateDataInterface), DXGI_SLOT(GetPrivateData),
    DXGI_SLOT(GetParent), DXGI_SLOT(GetAdapter), DXGI_SLOT(CreateSurface), DXGI_SLOT(QueryResourceResidency), DXGI_SLOT(SetGPUThreadPriority),
    DXGI_SLOT(GetGPUThreadPriority), DXGI_SLOT(SetMaximumFrameLatency), DXGI_SLOT(GetMaximumFrameLatency), DXGI_SLOT(OfferResources), DXGI_SLOT(ReclaimResources),
    DXGI_SLOT(EnqueueSetEvent), DXGI_SLOT(Trim),
};
#undef DXGI_SLOT

/* ---- the swap chain's side (dxgi.dll) -------------------------------------------------------------------------------------------------------------- */

static HRESULT STDMETHODCALLTYPE pres_QueryInterface(ITcosPresenter *p, REFIID riid, void **out) { return dev_QueryInterface(dev_of_presenter(p), riid, out); }
static ULONG STDMETHODCALLTYPE pres_AddRef(ITcosPresenter *p) { return dx_AddRef(OBJ(dev_of_presenter(p))); }
static ULONG STDMETHODCALLTYPE pres_Release(ITcosPresenter *p) { return dx_Release(OBJ(dev_of_presenter(p))); }
/* The back buffers are the Direct3D 12 queue's, each inside a texture of this runtime: what GetBuffer of the swap chain hands a program. */
static HRESULT STDMETHODCALLTYPE pres_CreateBackBuffers(ITcosPresenter *p, UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT usage, IUnknown **out) {
  Dev *d = dev_of_presenter(p);
  ITcosPresenter *inner = NULL;
  IUnknown *made[16];
  if (count > 16 || FAILED(ID3D12CommandQueue_QueryInterface(d->queue, &IID_ITcosPresenter, (void **)&inner))) return E_FAIL;
  HRESULT hr = inner->lpVtbl->CreateBackBuffers(inner, count, width, height, format, usage, made);
  inner->lpVtbl->Release(inner);
  if (FAILED(hr)) return hr;
  D3D11_TEXTURE2D_DESC desc = {width, height, 1, 1, format, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0};
  for (UINT i = 0; i < count; ++i) {
    Tex *t = NULL;
    if (SUCCEEDED(hr)) hr = tex_make(d, &desc, 0, (ID3D12Resource *)made[i], &t);
    made[i]->lpVtbl->Release(made[i]);
    out[i] = (IUnknown *)t;
  }
  if (FAILED(hr)) for (UINT i = 0; i < count; ++i) if (out[i]) { out[i]->lpVtbl->Release(out[i]); out[i] = NULL; }
  return hr;
}
static HRESULT STDMETHODCALLTYPE pres_ReadBackBuffer(ITcosPresenter *p, IUnknown *buffer, void *dst, UINT pitch) {
  Dev *d = dev_of_presenter(p);
  Tex *t = (Tex *)buffer;
  ITcosPresenter *inner = NULL;
  if (!t || FAILED(ID3D12CommandQueue_QueryInterface(d->queue, &IID_ITcosPresenter, (void **)&inner))) return E_FAIL;
  EnterCriticalSection(&d->lock);
  flush(d);
  const HRESULT hr = inner->lpVtbl->ReadBackBuffer(inner, (IUnknown *)t->res, dst, pitch);
  LeaveCriticalSection(&d->lock);
  inner->lpVtbl->Release(inner);
  return hr;
}
static HRESULT STDMETHODCALLTYPE pres_SetGpuPriority(ITcosPresenter *p, INT priority) {
  Dev *d = dev_of_presenter(p);
  if (priority < -7 || priority > 7) return E_INVALIDARG;
  const HRESULT hr = queue_gpu_priority(d, priority);
  if (SUCCEEDED(hr)) d->gpu_priority = priority;
  return hr;
}
/* (what was recorded goes to the queue first: the queue copies the buffer after it) */
static HRESULT STDMETHODCALLTYPE pres_PresentToWindow(ITcosPresenter *p, IUnknown *buffer, HWND window) {
  Dev *d = dev_of_presenter(p);
  Tex *t = (Tex *)buffer;
  ITcosPresenter *inner = NULL;
  if (!t || FAILED(ID3D12CommandQueue_QueryInterface(d->queue, &IID_ITcosPresenter, (void **)&inner))) return S_FALSE;
  EnterCriticalSection(&d->lock);
  flush(d);
  const HRESULT hr = inner->lpVtbl->PresentToWindow(inner, (IUnknown *)t->res, window);
  LeaveCriticalSection(&d->lock);
  inner->lpVtbl->Release(inner);
  return hr;
}
static const ITcosPresenterVtbl g_presenter_vtbl = {pres_QueryInterface, pres_AddRef, pres_Release, pres_CreateBackBuffers, pres_ReadBackBuffer, pres_SetGpuPriority,
                                                    pres_PresentToWindow};

/* ---- making a device ---------------------------------------------------------------------------------------------------------------------------------- */

static void dev_destroy(DxObj *o) {
  Dev *d = (Dev *)o;
  InterlockedExchange(&d->o.ref, 16);      /* (the references given back below - the blank texture's, the bound state's - are not the last again) */
  removal_shutdown(d);
  if (d->list) flush(d);
  video_shutdown(d);
  if (d->ctx) { ctx_release_all(d->ctx); mem_free(d->ctx); }
  if (d->blank) dx_Release(OBJ(d->blank));
  for (UINT k = 0; k < 6; ++k) if (d->blank_kind[k]) dx_Release(OBJ(d->blank_kind[k]));
  if (d->blank_buffer) dx_Release(OBJ(d->blank_buffer));
  if (d->blank_uav) dx_Release(OBJ(d->blank_uav));
  if (d->root_wide) ID3D12RootSignature_Release(d->root_wide);
  for (UINT k = 0; k < 2; ++k) if (d->root_uavs[k]) ID3D12RootSignature_Release(d->root_uavs[k]);
  for (UINT k = 0; k < 2; ++k) if (d->root_mid[k]) ID3D12RootSignature_Release(d->root_mid[k]);
  for (UINT i = 0; i < d->pipeline_count; ++i) if (d->pipelines[i].state) ID3D12PipelineState_Release(d->pipelines[i].state);
  if (d->ring) ID3D12Resource_Release(d->ring);
  spares_release(d);
  if (d->view_heap) ID3D12DescriptorHeap_Release(d->view_heap);
  if (d->sampler_heap) ID3D12DescriptorHeap_Release(d->sampler_heap);
  mem_free(d->view_tables);
  mem_free(d->view_keys);
  mem_free(d->sampler_tables);
  mem_free(d->view_buckets);
  mem_free(d->sampler_buckets);
  if (d->rtv_heap) ID3D12DescriptorHeap_Release(d->rtv_heap);
  if (d->dsv_heap) ID3D12DescriptorHeap_Release(d->dsv_heap);
  for (UINT i = 0; i < d->active_count; ++i) dx_Release(OBJ(d->active[i]));
  d->active_count = 0;
  if (d->sig_draw) ID3D12CommandSignature_Release(d->sig_draw);
  if (d->sig_draw_indexed) ID3D12CommandSignature_Release(d->sig_draw_indexed);
  if (d->sig_dispatch) ID3D12CommandSignature_Release(d->sig_dispatch);
  if (d->measure_heap) ID3D12QueryHeap_Release(d->measure_heap);
  if (d->measure_stats_heap) ID3D12QueryHeap_Release(d->measure_stats_heap);
  if (d->measure_so_heap) ID3D12QueryHeap_Release(d->measure_so_heap);
  measures_release(d);
  if (d->measure_fence) ID3D12Fence_Release(d->measure_fence);
  mem_free(d->measures);
  if (d->root) ID3D12RootSignature_Release(d->root);
  if (d->list) ID3D12GraphicsCommandList_Release(d->list);
  if (d->allocator) ID3D12CommandAllocator_Release(d->allocator);
  if (d->queue) ID3D12CommandQueue_Release(d->queue);
  if (d->d12) ID3D12Device_Release(d->d12);
  if (d->adapter) IDXGIAdapter_Release(d->adapter);
  if (d->factory) IDXGIFactory1_Release(d->factory);
  DeleteCriticalSection(&d->lock);
}

static HRESULT make_heap(Dev *d, D3D12_DESCRIPTOR_HEAP_TYPE type, UINT count, BOOL visible, ID3D12DescriptorHeap **out) {
  D3D12_DESCRIPTOR_HEAP_DESC desc = {type, count, visible ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE : D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
  return ID3D12Device_CreateDescriptorHeap(d->d12, &desc, &IID_ID3D12DescriptorHeap, (void **)out);
}

/* The Direct3D 12 half of a device: FALSE when some part of it could not be made. */
static HRESULT dev_start(Dev *d) {
  HRESULT hr = S_OK;
  /* (a device of its own, or the program's: D3D11On12CreateDevice) */
  if (!d->d12) {
    hr = D3D12CreateDevice((IUnknown *)d->adapter, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void **)&d->d12);
    if (FAILED(hr) || !d->d12) return DXGI_ERROR_UNSUPPORTED;
  }
  D3D12_COMMAND_QUEUE_DESC qd = {D3D12_COMMAND_LIST_TYPE_DIRECT, D3D12_COMMAND_QUEUE_PRIORITY_NORMAL, D3D12_COMMAND_QUEUE_FLAG_NONE, 0};
  if (!d->queue) hr = ID3D12Device_CreateCommandQueue(d->d12, &qd, &IID_ID3D12CommandQueue, (void **)&d->queue);
  if (SUCCEEDED(hr)) hr = ID3D12Device_CreateCommandAllocator(d->d12, D3D12_COMMAND_LIST_TYPE_DIRECT, &IID_ID3D12CommandAllocator, (void **)&d->allocator);
  if (SUCCEEDED(hr)) hr = ID3D12Device_CreateCommandList(d->d12, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, d->allocator, NULL, &IID_ID3D12GraphicsCommandList, (void **)&d->list);
  if (FAILED(hr)) return hr;

  /* the one root signature: the block of constants (b0), the pixel shader's textures (t0 .. t7) and its samplers (s0 .. s15) */
  D3D12_DESCRIPTOR_RANGE views = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, TEXTURE_SLOTS, 0, 0, 0}, samplers = {D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, SAMPLER_SLOTS, 0, 0, 0};
  D3D12_DESCRIPTOR_RANGE uavs = {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, UAV_TABLE_NARROW, 0, 0, 0};
  D3D12_ROOT_PARAMETER params[4];
  memset(params, 0, sizeof params);
  params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
  params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
  params[1].DescriptorTable.NumDescriptorRanges = 1;
  params[1].DescriptorTable.pDescriptorRanges = &views;
  params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;      /* (every stage's textures, in the one table: see slot_view) */
  params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
  params[2].DescriptorTable.NumDescriptorRanges = 1;
  params[2].DescriptorTable.pDescriptorRanges = &samplers;
  params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;      /* (the unordered access views: the compute shader's, or the pixel shader's beside its targets) */
  params[3].DescriptorTable.NumDescriptorRanges = 1;
  params[3].DescriptorTable.pDescriptorRanges = &uavs;
  params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  D3D12_ROOT_SIGNATURE_DESC rsd = {4, params, 0, NULL, D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT};
  ID3DBlob *blob = NULL, *error = NULL;
  hr = D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, &error);
  if (error) ID3D10Blob_Release(error);
  if (SUCCEEDED(hr) && blob)
    hr = ID3D12Device_CreateRootSignature(d->d12, 0, ID3D10Blob_GetBufferPointer(blob), ID3D10Blob_GetBufferSize(blob), &IID_ID3D12RootSignature, (void **)&d->root);
  if (blob) ID3D10Blob_Release(blob);
  if (FAILED(hr) || !d->root) return FAILED(hr) ? hr : E_FAIL;
  /* (and the wide one: t0 .. t127) */
  views.NumDescriptors = SRV_SLOTS;
  blob = error = NULL;
  hr = D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, &error);
  if (error) ID3D10Blob_Release(error);
  if (SUCCEEDED(hr) && blob)
    hr = ID3D12Device_CreateRootSignature(d->d12, 0, ID3D10Blob_GetBufferPointer(blob), ID3D10Blob_GetBufferSize(blob), &IID_ID3D12RootSignature, (void **)&d->root_wide);
  if (blob) ID3D10Blob_Release(blob);
  if (FAILED(hr) || !d->root_wide) return FAILED(hr) ? hr : E_FAIL;
  /* (and the one between: t0 .. t15, with either table of unordered access views) */
  views.NumDescriptors = MID_SLOTS;
  for (UINT k = 0; k < 2; ++k) {
    uavs.NumDescriptors = k ? UAV_SLOTS : UAV_TABLE_NARROW;
    blob = error = NULL;
    hr = D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, &error);
    if (error) ID3D10Blob_Release(error);
    if (SUCCEEDED(hr) && blob)
      hr = ID3D12Device_CreateRootSignature(d->d12, 0, ID3D10Blob_GetBufferPointer(blob), ID3D10Blob_GetBufferSize(blob), &IID_ID3D12RootSignature, (void **)&d->root_mid[k]);
    if (blob) ID3D10Blob_Release(blob);
    if (FAILED(hr) || !d->root_mid[k]) return FAILED(hr) ? hr : E_FAIL;
  }
  /* (and both with the table of UAV_SLOTS unordered access views: feature level 11_1's u0 .. u63) */
  uavs.NumDescriptors = UAV_SLOTS;
  for (UINT k = 0; k < 2; ++k) {
    views.NumDescriptors = k ? SRV_SLOTS : TEXTURE_SLOTS;
    blob = error = NULL;
    hr = D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, &error);
    if (error) ID3D10Blob_Release(error);
    if (SUCCEEDED(hr) && blob)
      hr = ID3D12Device_CreateRootSignature(d->d12, 0, ID3D10Blob_GetBufferPointer(blob), ID3D10Blob_GetBufferSize(blob), &IID_ID3D12RootSignature, (void **)&d->root_uavs[k]);
    if (blob) ID3D10Blob_Release(blob);
    if (FAILED(hr) || !d->root_uavs[k]) return FAILED(hr) ? hr : E_FAIL;
  }

  /* (the indirect draws and dispatches: one command each, whose arguments are Direct3D 11's) */
  static const D3D12_INDIRECT_ARGUMENT_TYPE kinds[3] = {D3D12_INDIRECT_ARGUMENT_TYPE_DRAW, D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED, D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH};
  static const UINT arg_bytes[3] = {16, 20, 12};
  ID3D12CommandSignature **sigs[3] = {&d->sig_draw, &d->sig_draw_indexed, &d->sig_dispatch};
  for (UINT k = 0; k < 3; ++k) {
    D3D12_INDIRECT_ARGUMENT_DESC arg;
    memset(&arg, 0, sizeof arg);
    arg.Type = kinds[k];
    const D3D12_COMMAND_SIGNATURE_DESC sd = {arg_bytes[k], 1, &arg, 0};
    hr = ID3D12Device_CreateCommandSignature(d->d12, &sd, NULL, &IID_ID3D12CommandSignature, (void **)sigs[k]);
    if (FAILED(hr)) return hr;
  }
  /* (what the kernel measures for the queries: a slot of each heap a measurement; an adapter without the kernel's queries, or without its statistics, has not got the heaps,
   * and the queries that need them are not made) */
  const D3D12_QUERY_HEAP_DESC measure_desc = {D3D12_QUERY_HEAP_TYPE_OCCLUSION, MEASURES, 0}, stats_desc = {D3D12_QUERY_HEAP_TYPE_PIPELINE_STATISTICS, MEASURES, 0},
                              so_desc = {D3D12_QUERY_HEAP_TYPE_SO_STATISTICS, 4 * MEASURES, 0};
  if (FAILED(ID3D12Device_CreateQueryHeap(d->d12, &measure_desc, &IID_ID3D12QueryHeap, (void **)&d->measure_heap))) d->measure_heap = NULL;
  if (FAILED(ID3D12Device_CreateQueryHeap(d->d12, &stats_desc, &IID_ID3D12QueryHeap, (void **)&d->measure_stats_heap))) d->measure_stats_heap = NULL;
  if (FAILED(ID3D12Device_CreateQueryHeap(d->d12, &so_desc, &IID_ID3D12QueryHeap, (void **)&d->measure_so_heap))) d->measure_so_heap = NULL;
  if (d->measure_heap || d->measure_stats_heap || d->measure_so_heap) {
    /* (one read-back buffer from the start: there is then always one to go on with when no more can be made - slab_open) */
    d->free_readbacks[0] = make_buffer(d, D3D12_HEAP_TYPE_READBACK, MEASURE_READBACK_BYTES);
    d->free_readback_count = d->free_readbacks[0] ? 1 : 0;
    d->measures = mem_alloc(sizeof(Measure) * MEASURES);
    if (FAILED(ID3D12Device_CreateFence(d->d12, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void **)&d->measure_fence))) d->measure_fence = NULL;
    if (!d->free_readback_count || !d->measures || !d->measure_fence) return E_OUTOFMEMORY;
    memset(d->measures, 0, sizeof(Measure) * MEASURES);
  }
  hr = make_heap(d, D3D12_DESCRIPTOR_HEAP_TYPE_RTV, RTV_SLOTS, FALSE, &d->rtv_heap);
  if (SUCCEEDED(hr)) hr = make_heap(d, D3D12_DESCRIPTOR_HEAP_TYPE_DSV, DSV_SLOTS, FALSE, &d->dsv_heap);
  if (SUCCEEDED(hr)) hr = make_heap(d, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, VIEW_HEAP, TRUE, &d->view_heap);
  if (SUCCEEDED(hr)) hr = make_heap(d, D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, SAMPLER_HEAP, TRUE, &d->sampler_heap);
  if (FAILED(hr)) return hr;
  d->view_tables = mem_alloc(VIEW_TABLES * sizeof d->view_tables[0]);
  d->sampler_tables = mem_alloc(SAMPLER_TABLES * sizeof d->sampler_tables[0]);
  d->view_buckets = mem_alloc(TABLE_BUCKETS * sizeof d->view_buckets[0]);
  d->sampler_buckets = mem_alloc(TABLE_BUCKETS * sizeof d->sampler_buckets[0]);
  d->view_keys = mem_alloc(VIEW_HEAP * sizeof d->view_keys[0]);
  if (!d->view_keys || !d->view_tables || !d->sampler_tables || !d->view_buckets || !d->sampler_buckets) return E_OUTOFMEMORY;
  tables_reset(d);
  for (UINT i = 0; i < RTV_SLOTS; ++i) d->rtv_free[i] = RTV_SLOTS - 1 - i;
  for (UINT i = 0; i < DSV_SLOTS; ++i) d->dsv_free[i] = DSV_SLOTS - 1 - i;
  d->rtv_free_count = RTV_SLOTS;
  d->dsv_free_count = DSV_SLOTS;
  d->ring = make_buffer(d, D3D12_HEAP_TYPE_UPLOAD, RING_BYTES);
  if (!d->ring || FAILED(ID3D12Resource_Map(d->ring, 0, NULL, (void **)&d->ring_data)) || !d->ring_data) return E_OUTOFMEMORY;
  ID3D12Resource_Unmap(d->ring, 0, NULL);      /* (the memory stays: see Buf.data; flush() marks it changed when the list wrote constants into it) */
  d->epoch = 1;
  d->dirty = DIRTY_ALL;

  static const BYTE white[4] = {255, 255, 255, 255};
  D3D11_TEXTURE2D_DESC blank = {1, 1, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
  hr = tex_make(d, &blank, 0, NULL, &d->blank);
  if (FAILED(hr)) return hr;
  InterlockedDecrement(&d->o.ref);      /* (the device's own texture does not hold the device) */
  hr = tex_write(d, d->blank, 0, 0, 0, 0, 1, 1, white, 4);
  if (FAILED(hr)) return hr;
  /* (and a white volume, array, cube and cube array: what a slot a shader declares as one samples when nothing is bound; an adapter without them gets none, and the 2D one) */
  for (UINT kind = 1; kind <= 5; ++kind) {
    if (kind == 4) continue;      /* (the kernel's TextureKind 4 is a multisampled texture's, which a shader reads only with a texture bound) */
    D3D11_TEXTURE2D_DESC layered = blank;
    layered.ArraySize = kind == 5 ? 12 : kind == 3 ? 6 : kind == 2 ? 2 : 1;
    if (kind == 3 || kind == 5) layered.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;
    Tex *t = NULL;
    if (FAILED(tex_make(d, &layered, kind == 1 ? 1 : 0, NULL, &t))) continue;
    InterlockedDecrement(&d->o.ref);
    for (UINT layer = 0; layer < layered.ArraySize; ++layer) tex_write(d, t, layer, 0, 0, 0, 1, 1, white, 4);
    d->blank_kind[kind] = t;
  }

  /* (the buffers an empty buffer slot reads (zeros) and an empty unordered access slot writes: an adapter without compute has neither, and no shader that needs one) */
  static const D3D11_BUFFER_DESC zeros = {256, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS, 0};
  static const D3D11_BUFFER_DESC sink = {256, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0, D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS, 0};
  if (SUCCEEDED(dev_CreateBuffer(d, &zeros, NULL, (ID3D11Buffer **)&d->blank_buffer))) InterlockedDecrement(&d->o.ref);
  if (SUCCEEDED(dev_CreateBuffer(d, &sink, NULL, (ID3D11Buffer **)&d->blank_uav))) InterlockedDecrement(&d->o.ref);
  Ctx *c = mem_alloc(sizeof *c);
  if (!c) return E_OUTOFMEMORY;
  dx_init(&c->o, &ctx_vtbl, g_ctx_iids, NULL);
  c->dev = d;
  ctx_init_faces(c);
  c->video.lpVtbl = &vctx_vtbl;      /* (the immediate context's only) */
  c->sample_mask = 0xFFFFFFFFu;
  for (UINT i = 0; i < 4; ++i) c->blend_factor[i] = 1.0f;
  d->ctx = c;
  return S_OK;
}

static volatile LONG g_feature_level_upgrade;      /* EnableFeatureLevelUpgrade (interop.inc) was called */
/* Whether `level` names a feature level a Direct3D 11 device can be asked for (9_1 .. 12_1; 12_2 is named but is Direct3D 12's alone). */
static BOOL d3d11_level_valid(D3D_FEATURE_LEVEL level) {
  switch (level) {
    case D3D_FEATURE_LEVEL_9_1: case D3D_FEATURE_LEVEL_9_2: case D3D_FEATURE_LEVEL_9_3: case D3D_FEATURE_LEVEL_10_0: case D3D_FEATURE_LEVEL_10_1: case D3D_FEATURE_LEVEL_11_0:
    case D3D_FEATURE_LEVEL_11_1: case D3D_FEATURE_LEVEL_12_0: case D3D_FEATURE_LEVEL_12_1: case D3D_FEATURE_LEVEL_12_2: return TRUE;
    default: return FALSE;
  }
}
static HRESULT dev_create_on(IDXGIAdapter *adapter, UINT flags, const D3D_FEATURE_LEVEL *levels, UINT level_count, ID3D12Device *d12, ID3D12CommandQueue *queue, Dev **out) {
  *out = NULL;
  /* (the levels asked for: the program's, or Windows' list without them - 11_0 down to 9_1, without 11_1 and the 12s, which must be asked for. A value that is no level is
   * E_INVALIDARG) */
  static const D3D_FEATURE_LEVEL defaults[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0, D3D_FEATURE_LEVEL_9_3, D3D_FEATURE_LEVEL_9_2, D3D_FEATURE_LEVEL_9_1};
  if (!levels || !level_count) levels = defaults, level_count = sizeof defaults / sizeof defaults[0];
  for (UINT i = 0; i < level_count; ++i) if (!d3d11_level_valid(levels[i])) return E_INVALIDARG;
  Dev *d = mem_alloc(sizeof *d);
  if (!d) return E_OUTOFMEMORY;
  dx_init(&d->o, &dev_vtbl, g_dev_iids, dev_destroy);
  d->dxgi.lpVtbl = (const IDXGIDevice1Vtbl *)&g_dxgi_vtbl;      /* (IDXGIDevice3's table begins with IDXGIDevice1's) */
  d->presenter.lpVtbl = &g_presenter_vtbl;
  d->video.lpVtbl = &vdev_vtbl;
  d->d10mt.lpVtbl = &g_d10mt_vtbl;
  InitializeCriticalSection(&d->lock);
  d->level = D3D_FEATURE_LEVEL_11_0;      /* (until the adapter's is known: below) */
  d->flags = flags;
  if (d12) {
    ID3D12Device_AddRef(d12);
    ID3D12CommandQueue_AddRef(queue);
    d->d12 = d12;
    d->queue = queue;
    d->on12.lpVtbl = &g_on12_vtbl;
  }
  HRESULT hr = S_OK;
  if (adapter) {
    IDXGIAdapter_AddRef(adapter);
    d->adapter = adapter;
  } else {
    /* (the factory is kept: dxgi.dll's adapters are the factory's, and close with it) */
    hr = CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&d->factory);
    if (SUCCEEDED(hr) && d->factory) hr = IDXGIFactory1_EnumAdapters(d->factory, 0, &d->adapter);
    if (SUCCEEDED(hr) && !d->adapter) hr = DXGI_ERROR_UNSUPPORTED;
  }
  if (SUCCEEDED(hr)) hr = dev_start(d);
  if (FAILED(hr)) { dx_Release(OBJ(d)); return hr; }
  /* (the device's level: the first the program asks for that the adapter has - Direct3D 12's feature level below, d3d12.dll's dev_feature_level) */
  const D3D_FEATURE_LEVEL top = dev_adapter_level(d);
  UINT i = 0;
  while (i < level_count && levels[i] > top) ++i;
  if (i == level_count) { dx_Release(OBJ(d)); return DXGI_ERROR_UNSUPPORTED; }
  D3D_FEATURE_LEVEL level = levels[i];
  /* (EnableFeatureLevelUpgrade: a level 10 device is made at 11_0) */
  if (g_feature_level_upgrade && (level == D3D_FEATURE_LEVEL_10_0 || level == D3D_FEATURE_LEVEL_10_1)) level = D3D_FEATURE_LEVEL_11_0;
  d->level = level;
  *out = d;
  return S_OK;
}
static HRESULT dev_create(IDXGIAdapter *adapter, UINT flags, const D3D_FEATURE_LEVEL *levels, UINT level_count, Dev **out) {
  return dev_create_on(adapter, flags, levels, level_count, NULL, NULL, out);
}

/* ---- the entry points ------------------------------------------------------------------------------------------------------------------------------- */

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
  (void)instance; (void)reserved;
  if (reason == DLL_PROCESS_ATTACH) InitializeCriticalSection(&g_private_lock);
  return TRUE;
}

EXPORT HRESULT WINAPI D3D11CreateDevice(IDXGIAdapter *adapter, D3D_DRIVER_TYPE driver_type, HMODULE software, UINT flags, const D3D_FEATURE_LEVEL *levels, UINT level_count, UINT sdk,
                                        ID3D11Device **device, D3D_FEATURE_LEVEL *feature_level, ID3D11DeviceContext **context) {
  (void)sdk;
  if (device) *device = NULL;
  if (feature_level) *feature_level = 0;
  if (context) *context = NULL;
  /* (an adapter goes with D3D_DRIVER_TYPE_UNKNOWN, no adapter with a driver type) */
  if (adapter ? driver_type != D3D_DRIVER_TYPE_UNKNOWN : driver_type == D3D_DRIVER_TYPE_UNKNOWN) return E_INVALIDARG;
  if (driver_type == D3D_DRIVER_TYPE_SOFTWARE && !software) return E_INVALIDARG;
  if (driver_type > D3D_DRIVER_TYPE_WARP) return E_INVALIDARG;
  if (driver_type == D3D_DRIVER_TYPE_REFERENCE || driver_type == D3D_DRIVER_TYPE_SOFTWARE) return DXGI_ERROR_UNSUPPORTED;      /* (no reference rasterizer, no program's own) */
  /* (the debug layer is part of the SDK's optional Graphics Tools, which this system does not have: Windows answers so without them) */
  if (flags & D3D11_CREATE_DEVICE_DEBUG) return DXGI_ERROR_SDK_COMPONENT_MISSING;
  Dev *d = NULL;
  const HRESULT hr = dev_create(adapter, flags, levels, level_count, &d);
  if (FAILED(hr)) return hr;
  if (feature_level) *feature_level = d->level;
  if (context) { ctx_AddRef(d->ctx); *context = (ID3D11DeviceContext *)d->ctx; }
  if (device) *device = (ID3D11Device *)d;
  else dx_Release(OBJ(d));      /* (the context a program took keeps the device) */
  return device || context ? S_OK : S_FALSE;
}

EXPORT HRESULT WINAPI D3D11CreateDeviceAndSwapChain(IDXGIAdapter *adapter, D3D_DRIVER_TYPE driver_type, HMODULE software, UINT flags, const D3D_FEATURE_LEVEL *levels,
                                                    UINT level_count, UINT sdk, const DXGI_SWAP_CHAIN_DESC *description, IDXGISwapChain **swap_chain, ID3D11Device **device,
                                                    D3D_FEATURE_LEVEL *feature_level, ID3D11DeviceContext **context) {
  if (swap_chain) *swap_chain = NULL;
  if (device) *device = NULL;
  if (feature_level) *feature_level = 0;
  if (context) *context = NULL;
  if (!swap_chain || !description) return D3D11CreateDevice(adapter, driver_type, software, flags, levels, level_count, sdk, device, feature_level, context);
  /* (what a swap chain is checked for before anything is made: a window, and a format a swap chain can have) */
  if (!description->OutputWindow) return DXGI_ERROR_INVALID_CALL;
  const DXGI_FORMAT f = description->BufferDesc.Format;
  if (f != DXGI_FORMAT_B8G8R8A8_UNORM && f != DXGI_FORMAT_R8G8B8A8_UNORM && f != DXGI_FORMAT_B8G8R8A8_UNORM_SRGB && f != DXGI_FORMAT_R8G8B8A8_UNORM_SRGB &&
      f != DXGI_FORMAT_R16G16B16A16_FLOAT && f != DXGI_FORMAT_R10G10B10A2_UNORM)
    return E_INVALIDARG;
  ID3D11Device *made = NULL;
  ID3D11DeviceContext *made_context = NULL;
  HRESULT hr = D3D11CreateDevice(adapter, driver_type, software, flags, levels, level_count, sdk, &made, feature_level, &made_context);
  if (FAILED(hr)) return hr;
  IDXGIFactory *factory = NULL;
  DXGI_SWAP_CHAIN_DESC desc = *description;
  hr = IDXGIAdapter_GetParent(((Dev *)made)->adapter, &IID_IDXGIFactory, (void **)&factory);
  if (SUCCEEDED(hr) && factory) {
    hr = IDXGIFactory_CreateSwapChain(factory, (IUnknown *)made, &desc, swap_chain);
    IDXGIFactory_Release(factory);
  }
  if (FAILED(hr)) {
    ID3D11DeviceContext_Release(made_context);
    ID3D11Device_Release(made);
    if (feature_level) *feature_level = 0;
    return hr;
  }
  if (context) *context = made_context; else ID3D11DeviceContext_Release(made_context);
  if (device) *device = made; else ID3D11Device_Release(made);
  return S_OK;
}

