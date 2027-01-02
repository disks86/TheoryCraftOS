/* The Vulkan driver, part 4: graphics and compute pipelines. The shaders are SPIR-V (spirv.inc turns them into DXBC, which the kernel takes on every GPU); the resources the shaders use are
 * numbered for the whole pipeline here: constant buffer slots (the kernel lays them end to end in its push constant block), texture units and storage buffer slots. */

static uint32_t put_words(uint32_t *w, uint32_t n, uint32_t v) {
  w[n] = v;
  return n + 1;
}
static uint32_t fbits(float f) {
  union { float f; uint32_t u; } v;
  v.f = f;
  return v.u;
}

static bool create_kernel_shader(Device *d, const uint8_t *dxbc, uint32_t bytes, uint32_t stage, KMT_HANDLE *out) {
  uint32_t padded = (bytes + 3) & ~3u;
  uint32_t total = 16 + padded;
  uint8_t *req = vk_alloc(total);
  if (!req) return false;
  put32(req, 0, 1);       /* CreateShader */
  put32(req, 4, 7);       /* ShaderKind::Dxbc */
  put32(req, 8, stage);   /* 0 vertex, 1 fragment */
  put32(req, 12, bytes);
  memcpy(req + 16, dxbc, bytes);
  KmtStatus st = kmt_escape(d, req, total);
  if (STATUS_OK(st)) *out = get32(req, 0);
  vk_free(req);
  return STATUS_OK(st) && *out != 0;
}

typedef struct Stage {
  SpvModule *m;
  uint32_t stage;
} Stage;

static void add_cb_slot(Pipe *p, uint32_t kind, uint32_t set, uint32_t binding, uint32_t vec4) {
  for (uint32_t i = 0; i < p->ncb; ++i)
    if (p->cb[i].kind == kind && p->cb[i].set == set && p->cb[i].binding == binding) {
      p->cb[i].vec4 = MAX(p->cb[i].vec4, vec4);
      return;
    }
  if (p->ncb < 16) {
    CbSlot *c = &p->cb[p->ncb++];
    c->kind = kind, c->set = set, c->binding = binding, c->vec4 = vec4;
  }
}

/* Numbers the resources of the shaders of one pipeline. false when the adapter cannot hold them. */
static bool assign_resources(Pipe *p, Stage *stages, uint32_t nstages, const Caps *caps, const char **why) {
  /* constant buffers: the uniform blocks by (set, binding), then the push constant block */
  for (uint32_t s = 0; s < nstages; ++s)
    for (uint32_t i = 0; i < spv_resource_count(stages[s].m); ++i) {
      SpvResource *r = spv_resource(stages[s].m, i);
      if (r->kind == SPV_RES_UNIFORM) add_cb_slot(p, SPV_RES_UNIFORM, r->set, r->binding, (r->bytes + 15) / 16);
    }
  for (uint32_t a = 1; a < p->ncb; ++a) {   /* (sorted: insertion) */
    CbSlot c = p->cb[a];
    uint32_t b = a;
    while (b > 0 && (p->cb[b - 1].set > c.set || (p->cb[b - 1].set == c.set && p->cb[b - 1].binding > c.binding))) p->cb[b] = p->cb[b - 1], --b;
    p->cb[b] = c;
  }
  for (uint32_t s = 0; s < nstages; ++s)
    for (uint32_t i = 0; i < spv_resource_count(stages[s].m); ++i) {
      SpvResource *r = spv_resource(stages[s].m, i);
      if (r->kind == SPV_RES_PUSH) add_cb_slot(p, SPV_RES_PUSH, 0xFFFFFFFFu, 0, (r->bytes + 15) / 16);
    }
  uint32_t total_vec4 = 0;
  for (uint32_t i = 0; i < p->ncb; ++i) {
    if (p->cb[i].vec4 == 0) p->cb[i].vec4 = 1;
    total_vec4 += p->cb[i].vec4;
  }
  if (total_vec4 * 16 > caps->max_push_constant_bytes) {
    *why = "the uniform data of the pipeline is more than the adapter's constant block (VkPhysicalDeviceLimits::maxPushConstantsSize)";
    return false;
  }
  /* textures: the sampled images by (set, binding), each element a unit */
  p->nunit = 0;
  uint32_t keys[SP_MAX_RES_KEYS][3];
  uint32_t nkeys = 0;
  for (uint32_t s = 0; s < nstages; ++s)
    for (uint32_t i = 0; i < spv_resource_count(stages[s].m); ++i) {
      SpvResource *r = spv_resource(stages[s].m, i);
      if (r->kind != SPV_RES_IMAGE && r->kind != SPV_RES_COMBINED) continue;
      bool seen = false;
      for (uint32_t k = 0; k < nkeys; ++k) seen |= keys[k][0] == r->set && keys[k][1] == r->binding;
      if (!seen && nkeys < SP_MAX_RES_KEYS) keys[nkeys][0] = r->set, keys[nkeys][1] = r->binding, keys[nkeys][2] = r->array_size, ++nkeys;
    }
  for (uint32_t a = 1; a < nkeys; ++a) {
    uint32_t c[3] = {keys[a][0], keys[a][1], keys[a][2]};
    uint32_t b = a;
    while (b > 0 && (keys[b - 1][0] > c[0] || (keys[b - 1][0] == c[0] && keys[b - 1][1] > c[1]))) memcpy(keys[b], keys[b - 1], sizeof c), --b;
    memcpy(keys[b], c, sizeof c);
  }
  for (uint32_t k = 0; k < nkeys; ++k)
    for (uint32_t e = 0; e < keys[k][2]; ++e) {
      if (p->nunit >= SP_MAX_UNITS) {
        *why = "the pipeline samples more textures than there are texture units (16)";
        return false;
      }
      TexUnit *u = &p->unit[p->nunit++];
      u->set = keys[k][0], u->binding = keys[k][1], u->element = e;
      u->sampler_set = u->sampler_binding = 0xFFFFFFFFu;
    }
  if (p->nunit > caps->max_texture_units) {
    *why = "the pipeline samples more textures than the adapter has texture units";
    return false;
  }
  /* storage buffers: by (set, binding), each element a slot; a buffer that a stage writes is an unordered access view (u0 .. u3), one that is only read a read-only view (t0 .. t3) */
  p->nstorage = 0;
  uint32_t skeys[SP_MAX_RES_KEYS][4];   /* set, binding, elements, written */
  uint32_t nskeys = 0;
  for (uint32_t s = 0; s < nstages; ++s)
    for (uint32_t i = 0; i < spv_resource_count(stages[s].m); ++i) {
      SpvResource *r = spv_resource(stages[s].m, i);
      if (r->kind != SPV_RES_STORAGE) continue;
      uint32_t k = 0;
      while (k < nskeys && !(skeys[k][0] == r->set && skeys[k][1] == r->binding)) ++k;
      if (k == nskeys) {
        if (nskeys == SP_MAX_RES_KEYS) continue;
        skeys[k][0] = r->set, skeys[k][1] = r->binding, skeys[k][2] = r->array_size, skeys[k][3] = 0, ++nskeys;
      }
      skeys[k][3] |= !r->readonly;
    }
  for (uint32_t a = 1; a < nskeys; ++a) {
    uint32_t c[4] = {skeys[a][0], skeys[a][1], skeys[a][2], skeys[a][3]};
    uint32_t b = a;
    while (b > 0 && (skeys[b - 1][0] > c[0] || (skeys[b - 1][0] == c[0] && skeys[b - 1][1] > c[1]))) memcpy(skeys[b], skeys[b - 1], sizeof c), --b;
    memcpy(skeys[b], c, sizeof c);
  }
  uint32_t nuav = 0, nsrv = 0;
  for (uint32_t k = 0; k < nskeys; ++k)
    for (uint32_t e = 0; e < skeys[k][2]; ++e) {
      if (skeys[k][3] ? nuav == UAV_SLOTS : nsrv == SRV_SLOTS) {
        *why = skeys[k][3] ? "the pipeline writes more storage buffers than the adapter binds (4)" : "the pipeline reads more storage buffers than the adapter binds (4 written and 4 read only)";
        return false;
      }
      StorageSlot *ss = &p->storage[p->nstorage++];
      ss->set = skeys[k][0], ss->binding = skeys[k][1], ss->element = e;
      /* (the kernel's slots: u0..u3 are 0..3, the read-only views of buffers t0..t3 follow the 64 unordered access views, at 64..67) */
      ss->slot = skeys[k][3] ? nuav++ : 64u + nsrv++;
    }
  for (uint32_t s = 0; s < nstages; ++s)
    for (uint32_t i = 0; i < spv_resource_count(stages[s].m); ++i) {
      SpvResource *r = spv_resource(stages[s].m, i);
      if (r->kind != SPV_RES_STORAGE) continue;
      for (uint32_t k = 0; k < p->nstorage; ++k)
        if (p->storage[k].set == r->set && p->storage[k].binding == r->binding && p->storage[k].element == 0) {
          r->uav = p->storage[k].slot < UAV_SLOTS;
          r->slot = r->uav ? p->storage[k].slot : p->storage[k].slot - 64u;
        }
      /* (in a draw: read-only views need the adapter's storage in draws, written buffers its stores of that stage) */
      if (stages[s].stage == SPV_STAGE_COMPUTE) continue;
      uint32_t need = !r->uav ? FEAT_STORAGE_IN_DRAWS : stages[s].stage == SPV_STAGE_VERTEX ? FEAT_VERTEX_STORES : FEAT_FRAGMENT_STORES;
      if (!(caps->features & need)) {
        *why = !r->uav ? "the adapter has no storage buffers in draws" : "the adapter cannot write storage buffers from this shader stage (vertexPipelineStoresAndAtomics, fragmentStoresAndAtomics)";
        return false;
      }
    }
  /* the numbers into the shaders' resources */
  for (uint32_t s = 0; s < nstages; ++s)
    for (uint32_t i = 0; i < spv_resource_count(stages[s].m); ++i) {
      SpvResource *r = spv_resource(stages[s].m, i);
      if (r->kind == SPV_RES_UNIFORM || r->kind == SPV_RES_PUSH) {
        uint32_t slot = 0;
        for (uint32_t k = 0; k < p->ncb; ++k) {
          if (p->cb[k].kind == r->kind && (r->kind == SPV_RES_PUSH || (p->cb[k].set == r->set && p->cb[k].binding == r->binding))) slot = k;
        }
        r->slot = slot;
      } else if (r->kind == SPV_RES_IMAGE || r->kind == SPV_RES_COMBINED) {
        for (uint32_t u = 0; u < p->nunit; ++u)
          if (p->unit[u].set == r->set && p->unit[u].binding == r->binding && p->unit[u].element == 0) r->slot = u;
      }
    }
  for (uint32_t s = 0; s < nstages; ++s)
    for (uint32_t i = 0; i < spv_resource_count(stages[s].m); ++i) {
      SpvResource *r = spv_resource(stages[s].m, i);
      if (r->kind == SPV_RES_IMAGE && r->sampler_slot < spv_resource_count(stages[s].m)) {
        SpvResource *sm = spv_resource(stages[s].m, r->sampler_slot);
        for (uint32_t u = 0; u < p->nunit; ++u)
          if (p->unit[u].set == r->set && p->unit[u].binding == r->binding) p->unit[u].sampler_set = sm->set, p->unit[u].sampler_binding = sm->binding;
      }
    }
  for (uint32_t s = 0; s < nstages; ++s)
    for (uint32_t k = 0; k < p->ncb; ++k) spv_declare_cb(stages[s].m, k, p->cb[k].vec4);
  return true;
}

static void *spv_alloc(void *user, unsigned long long bytes) {
  (void)user;
  return vk_alloc((size_t)bytes);
}
static void spv_release(void *user, void *p) {
  (void)user;
  vk_free(p);
}

static uint32_t blend_factor(VkBlendFactor f, bool *bad) {
  switch (f) {
    case VK_BLEND_FACTOR_ZERO: return 0;
    case VK_BLEND_FACTOR_ONE: return 1;
    case VK_BLEND_FACTOR_SRC_COLOR: return 2;
    case VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR: return 3;
    case VK_BLEND_FACTOR_SRC_ALPHA: return 4;
    case VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA: return 5;
    case VK_BLEND_FACTOR_DST_COLOR: return 6;
    case VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR: return 7;
    case VK_BLEND_FACTOR_DST_ALPHA: return 8;
    case VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA: return 9;
    case VK_BLEND_FACTOR_SRC_ALPHA_SATURATE: return 10;
    case VK_BLEND_FACTOR_CONSTANT_COLOR: return 11;
    case VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR: return 12;
    case VK_BLEND_FACTOR_CONSTANT_ALPHA: return 13;
    case VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA: return 14;
    default: *bad = true; return 1;
  }
}

/* The values of a stage's specialization constants (4-byte and 1-byte ones, which is what 32-bit scalars and booleans are). */
static uint32_t specialization(const VkSpecializationInfo *si, uint32_t *ids, uint32_t *values, uint32_t cap) {
  uint32_t n = 0;
  if (!si) return 0;
  for (uint32_t k = 0; k < si->mapEntryCount && n < cap; ++k) {
    if (si->pMapEntries[k].size != 4 && si->pMapEntries[k].size != 1) continue;
    if (si->pMapEntries[k].offset > si->dataSize || si->pMapEntries[k].size > si->dataSize - si->pMapEntries[k].offset) continue;
    ids[n] = si->pMapEntries[k].constantID;
    values[n] = 0;
    memcpy(&values[n], (const uint8_t *)si->pData + si->pMapEntries[k].offset, si->pMapEntries[k].size);
    ++n;
  }
  return n;
}

static VkResult create_one_pipeline(Device *d, const VkGraphicsPipelineCreateInfo *ci, Pipe **out) {
  const Caps *caps = &d->pd->caps;
  const VkPipelineShaderStageCreateInfo *vs_ci = NULL, *fs_ci = NULL;
  for (uint32_t i = 0; i < ci->stageCount; ++i) {
    if (ci->pStages[i].stage == VK_SHADER_STAGE_VERTEX_BIT) vs_ci = &ci->pStages[i];
    else if (ci->pStages[i].stage == VK_SHADER_STAGE_FRAGMENT_BIT) fs_ci = &ci->pStages[i];
    else return VK_ERROR_FEATURE_NOT_PRESENT;   /* geometry, tessellation */
  }
  if (!vs_ci || !fs_ci || !ci->pVertexInputState || !ci->pInputAssemblyState || !ci->pRasterizationState) return VK_ERROR_INITIALIZATION_FAILED;
  if (!(caps->flags & CAP_PROGRAMMABLE_VERTEX) || !(caps->flags & CAP_PROGRAMMABLE_PIXEL)) return VK_ERROR_FEATURE_NOT_PRESENT;
  Pipe *p = vk_alloc(sizeof(Pipe));
  if (!p) return VK_ERROR_OUT_OF_HOST_MEMORY;
  p->dev = d;
  p->layout = (PipeLayout *)ci->layout;
  p->subpass = ci->subpass;
  RenderPass *rp = (RenderPass *)ci->renderPass;
  p->color_targets = rp && ci->subpass < rp->nsub ? rp->sub[ci->subpass].ncolor : 1;
  if (p->color_targets > 1 && !(caps->features & FEAT_MULTIPLE_TARGETS)) {
    vk_free(p);
    return VK_ERROR_FEATURE_NOT_PRESENT;
  }
  VkResult result = VK_ERROR_INVALID_SHADER_NV;
  const char *why = NULL;
  Stage stages[2] = {{NULL, SPV_STAGE_VERTEX}, {NULL, SPV_STAGE_FRAGMENT}};
  const VkPipelineShaderStageCreateInfo *cis[2] = {vs_ci, fs_ci};
  SpvAllocator allocator = {spv_alloc, spv_release, NULL};
  for (uint32_t s = 0; s < 2; ++s) {
    const Shader *sh = (const Shader *)cis[s]->module;
    uint32_t ids[16], values[16];
    uint32_t nspec = specialization(cis[s]->pSpecializationInfo, ids, values, 16);
    stages[s].m = spv_open(sh->words, sh->nwords, &allocator);
    if (!stages[s].m || spv_reflect(stages[s].m, stages[s].stage, cis[s]->pName, ids, values, nspec)) {
      why = stages[s].m ? spv_error(stages[s].m) : "not a SPIR-V module";
      goto fail;
    }
  }
  /* vertex input: only the attributes the shader reads */
  const VkPipelineVertexInputStateCreateInfo *vi = ci->pVertexInputState;
  uint32_t in_mask = spv_input_mask(stages[0].m);
  for (uint32_t i = 0; i < vi->vertexBindingDescriptionCount && p->nbindings < 8; ++i) {
    VtxBinding *b = &p->bindings[p->nbindings++];
    b->binding = vi->pVertexBindingDescriptions[i].binding, b->stride = vi->pVertexBindingDescriptions[i].stride;
    b->per_instance = vi->pVertexBindingDescriptions[i].inputRate == VK_VERTEX_INPUT_RATE_INSTANCE;
  }
  uint32_t attr_flags = 0;
  for (uint32_t i = 0; i < vi->vertexAttributeDescriptionCount; ++i) {
    const VkVertexInputAttributeDescription *a = &vi->pVertexAttributeDescriptions[i];
    if (!((in_mask >> a->location) & 1)) continue;
    const VtxFormat *vf = vertex_format(a->format);
    if (!vf) {
      why = "a vertex attribute format the adapter cannot fetch";
      result = VK_ERROR_FORMAT_NOT_SUPPORTED;
      goto fail;
    }
    if (p->nattrs >= caps->max_vertex_attributes || p->nattrs >= MAX_ATTRIBUTES) {
      why = "more vertex attributes than the adapter has";
      result = VK_ERROR_FEATURE_NOT_PRESENT;
      goto fail;
    }
    VtxAttr *va = &p->attrs[p->nattrs];
    va->location = a->location, va->binding = a->binding, va->offset = a->offset, va->format = a->format;
    p->out_offset[p->nattrs] = p->out_stride;
    p->out_format[p->nattrs] = vf->comps - 1;
    p->out_stride += 4 * vf->comps;
    for (uint32_t b = 0; b < p->nbindings; ++b)
      if (p->bindings[b].binding == a->binding && p->bindings[b].per_instance) attr_flags |= 1u << p->nattrs;
    ++p->nattrs;
  }
  if (p->out_stride > caps->max_vertex_stride && caps->max_vertex_stride) {
    why = "the vertex is wider than the adapter's vertex stride";
    result = VK_ERROR_FEATURE_NOT_PRESENT;
    goto fail;
  }
  /* varyings */
  uint32_t out_mask = spv_output_mask(stages[0].m), varyings = 0;
  for (uint32_t l = 0; l < 32; ++l)
    if ((out_mask >> l) & 1) varyings = l + 1;
  if (varyings > caps->max_varyings) {
    why = "more shader outputs than the adapter has varyings";
    result = VK_ERROR_FEATURE_NOT_PRESENT;
    goto fail;
  }
  if (!assign_resources(p, stages, 2, caps, &why)) {
    result = VK_ERROR_FEATURE_NOT_PRESENT;
    goto fail;
  }
  /* the shaders */
  KMT_HANDLE handles[2] = {0, 0};
  for (uint32_t s = 0; s < 2; ++s) {
    const uint8_t *dxbc = NULL;
    uint32_t size = 0;
    if (spv_emit(stages[s].m, &dxbc, &size)) {
      why = spv_error(stages[s].m);
      goto fail;
    }
    if (!create_kernel_shader(d, dxbc, size, s, &handles[s])) {
      why = "the adapter does not take the translated shader";
      result = VK_ERROR_FEATURE_NOT_PRESENT;
      goto fail;
    }
  }
  p->vs = handles[0], p->fs = handles[1];
  /* fixed function state */
  const VkPipelineRasterizationStateCreateInfo *rs = ci->pRasterizationState;
  const VkPipelineDepthStencilStateCreateInfo *ds = ci->pDepthStencilState;
  const VkPipelineColorBlendStateCreateInfo *cb = ci->pColorBlendState;
  if (rs->cullMode == VK_CULL_MODE_FRONT_AND_BACK) {
    why = "front-and-back culling";
    result = VK_ERROR_FEATURE_NOT_PRESENT;
    goto fail;
  }
  const bool has_rasterizer_state = (caps->features2 & FEAT2_RASTERIZER_STATE) != 0;
  uint32_t fill = 0;   /* graphics::FillMode: 0 solid, 1 wireframe, 2 point */
  if (rs->polygonMode == VK_POLYGON_MODE_LINE) {
    if (!has_rasterizer_state) {
      why = "wireframe";
      result = VK_ERROR_FEATURE_NOT_PRESENT;
      goto fail;
    }
    fill = 1;
  } else if (rs->polygonMode == VK_POLYGON_MODE_POINT) {
    if (!has_rasterizer_state || !(caps->features3 & FEAT3_POLYGON_MODES)) {
      why = "point polygon mode";
      result = VK_ERROR_FEATURE_NOT_PRESENT;
      goto fail;
    }
    fill = 2;
  } else if (rs->polygonMode != VK_POLYGON_MODE_FILL) {
    why = "an unknown polygon mode";
    result = VK_ERROR_INITIALIZATION_FAILED;
    goto fail;
  }
  if (rs->depthClampEnable && !has_rasterizer_state) {
    why = "depth clamping";
    result = VK_ERROR_FEATURE_NOT_PRESENT;
    goto fail;
  }
  p->topology = ci->pInputAssemblyState->topology;
  if (ci->pViewportState && ci->pViewportState->viewportCount > 1 && !(caps->features2 & FEAT2_VIEWPORTS)) {
    why = "more than one viewport";
    result = VK_ERROR_FEATURE_NOT_PRESENT;
    goto fail;
  }
  if (ci->pViewportState && ci->pViewportState->scissorCount > 1 && !(caps->features2 & FEAT2_VIEWPORTS)) {
    why = "more than one scissor";
    result = VK_ERROR_FEATURE_NOT_PRESENT;
    goto fail;
  }
  p->depth_bounds_enable = ds && ds->depthBoundsTestEnable;
  if (p->depth_bounds_enable && !(caps->features2 & FEAT2_DEPTH_BOUNDS)) {
    why = "depth bounds test";
    result = VK_ERROR_FEATURE_NOT_PRESENT;
    goto fail;
  }
  if (ci->pDynamicState)
    for (uint32_t i = 0; i < ci->pDynamicState->dynamicStateCount; ++i)
      switch (ci->pDynamicState->pDynamicStates[i]) {
        case VK_DYNAMIC_STATE_VIEWPORT: p->dyn_viewport = true; break;
        case VK_DYNAMIC_STATE_SCISSOR: p->dyn_scissor = true; break;
        case VK_DYNAMIC_STATE_LINE_WIDTH: p->dyn_line_width = true; break;
        case VK_DYNAMIC_STATE_DEPTH_BIAS: p->dyn_depth_bias = true; break;
        case VK_DYNAMIC_STATE_BLEND_CONSTANTS: p->dyn_blend_constants = true; break;
        case VK_DYNAMIC_STATE_DEPTH_BOUNDS: p->dyn_depth_bounds = true; break;
        case VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK: p->dyn_stencil_compare = true; break;
        case VK_DYNAMIC_STATE_STENCIL_WRITE_MASK: p->dyn_stencil_write = true; break;
        case VK_DYNAMIC_STATE_STENCIL_REFERENCE: p->dyn_stencil_ref = true; break;
        default: break;
      }
  p->line_width = rs->lineWidth;
  if (ci->pViewportState && ci->pViewportState->pViewports && ci->pViewportState->viewportCount) {
    p->viewport_count = MIN(ci->pViewportState->viewportCount, 16u);
    for (uint32_t i = 0; i < p->viewport_count; ++i) p->viewports[i] = ci->pViewportState->pViewports[i];
  }
  if (ci->pViewportState && ci->pViewportState->pScissors && ci->pViewportState->scissorCount) {
    p->scissor_count = MIN(ci->pViewportState->scissorCount, 16u);
    for (uint32_t i = 0; i < p->scissor_count; ++i) p->scissors[i] = ci->pViewportState->pScissors[i];
  }
  uint32_t *words = p->pipe_words;
  uint32_t n = 0;
  n = put_words(words, n, 2);   /* CreatePipeline */
  n = put_words(words, n, p->vs);
  n = put_words(words, n, p->fs);
  n = put_words(words, n, p->out_stride);
  n = put_words(words, n, p->nattrs);
  n = put_words(words, n, varyings);
  n = put_words(words, n, p->nunit);
  n = put_words(words, n, rs->cullMode == VK_CULL_MODE_NONE ? 0 : rs->cullMode == VK_CULL_MODE_BACK_BIT ? 1 : 2);
  /* (the winding as seen on the screen, which is what both mean) */
  n = put_words(words, n, rs->frontFace == VK_FRONT_FACE_COUNTER_CLOCKWISE ? 0 : 1);
  bool depth_test = ds && ds->depthTestEnable, depth_write = ds && ds->depthTestEnable && ds->depthWriteEnable;
  bool has_blend_state = (caps->features & FEAT_BLEND_STATE) != 0;
  const VkPipelineColorBlendAttachmentState *ba = cb && cb->attachmentCount ? &cb->pAttachments[0] : NULL;
  bool blend_on = ba && ba->blendEnable;
  bool plain_over = blend_on && ba->srcColorBlendFactor == VK_BLEND_FACTOR_SRC_ALPHA && ba->dstColorBlendFactor == VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA && ba->colorBlendOp == VK_BLEND_OP_ADD;
  if (blend_on && !has_blend_state && !plain_over) {
    why = "blending other than source over destination";
    result = VK_ERROR_FEATURE_NOT_PRESENT;
    goto fail;
  }
  n = put_words(words, n, (depth_test ? 1 : 0) | (depth_write ? 2 : 0) | (blend_on && !has_blend_state ? 4 : 0));
  for (uint32_t a = 0; a < 4; ++a) {
    n = put_words(words, n, a < p->nattrs ? p->attrs[a].location : 0);
    n = put_words(words, n, a < p->nattrs ? p->out_format[a] : 0);
    n = put_words(words, n, a < p->nattrs ? p->out_offset[a] : 0);
  }
  bool stencil = ds && ds->stencilTestEnable && (caps->flags & CAP_STENCIL);
  uint32_t front_compare_mask = stencil ? ds->front.compareMask & 0xFF : 0xFF;
  uint32_t front_write_mask = stencil ? ds->front.writeMask & 0xFF : 0xFF;
  uint32_t front_reference = stencil ? ds->front.reference & 0xFF : 0;
  uint32_t back_compare = stencil ? ds->back.compareOp : 7, back_fail = stencil ? ds->back.failOp : 0, back_depth_fail = stencil ? ds->back.depthFailOp : 0, back_pass = stencil ? ds->back.passOp : 0;
  uint32_t back_compare_mask = stencil ? ds->back.compareMask & 0xFF : 0xFF, back_write_mask = stencil ? ds->back.writeMask & 0xFF : 0xFF, back_reference = stencil ? ds->back.reference & 0xFF : 0;
  n = put_words(words, n, stencil ? 1 : 0);
  n = put_words(words, n, stencil ? ds->front.compareOp : 7);
  n = put_words(words, n, stencil ? ds->front.failOp : 0);
  n = put_words(words, n, stencil ? ds->front.depthFailOp : 0);
  n = put_words(words, n, stencil ? ds->front.passOp : 0);
  p->off_compare_mask = n, n = put_words(words, n, front_compare_mask);
  p->off_write_mask = n, n = put_words(words, n, front_write_mask);
  p->off_reference = n, n = put_words(words, n, front_reference);
  p->stencil_ref = front_reference;
  /* (the optional part is always written in full: the dynamic states patch its words, and the rasterizer tag follows the blend constants) */
  {
    uint32_t compare = depth_test ? ds->depthCompareOp : VK_COMPARE_OP_LESS_OR_EQUAL;
    if (!has_blend_state && compare == VK_COMPARE_OP_LESS) compare = VK_COMPARE_OP_LESS_OR_EQUAL;   /* (the device only has "less or equal"; the difference is the pixels of equal depth) */
    bool bad = false;
    n = put_words(words, n, compare);
    n = put_words(words, n, ba && has_blend_state ? 1 : 0);   /* custom */
    n = put_words(words, n, blend_on && has_blend_state ? 1 : 0);
    n = put_words(words, n, ba ? blend_factor(ba->srcColorBlendFactor, &bad) : 1);
    n = put_words(words, n, ba ? blend_factor(ba->dstColorBlendFactor, &bad) : 0);
    n = put_words(words, n, ba ? blend_factor(ba->srcAlphaBlendFactor, &bad) : 1);
    n = put_words(words, n, ba ? blend_factor(ba->dstAlphaBlendFactor, &bad) : 0);
    n = put_words(words, n, ba ? MIN(ba->colorBlendOp, 4u) : 0);
    n = put_words(words, n, ba ? MIN(ba->alphaBlendOp, 4u) : 0);
    n = put_words(words, n, ba ? ba->colorWriteMask & 15 : 15);
    n = put_words(words, n, attr_flags & 15);   /* (per instance: the first four attributes) */
    if (bad && blend_on) {
      why = "blend constants";
      result = VK_ERROR_FEATURE_NOT_PRESENT;
      goto fail;
    }
    n = put_words(words, n, p->color_targets);
    n = put_words(words, n, 0);   /* independent blending: no */
    for (uint32_t t = 0; t < 27; ++t) n = put_words(words, n, 0);
    n = put_words(words, n, 0);   /* multisample */
    n = put_words(words, n, 0);   /* geometry shader */
    n = put_words(words, n, 0);   /* hull and domain shader */
    n = put_words(words, n, 0);
    n = put_words(words, n, 0);   /* stream output entries */
    n = put_words(words, n, p->nattrs > 4 ? p->nattrs - 4 : 0);
    for (uint32_t a = 4; a < p->nattrs; ++a) {
      n = put_words(words, n, p->attrs[a].location);
      n = put_words(words, n, p->out_format[a]);   /* (format | slot << 8: all from the one vertex buffer) */
      n = put_words(words, n, p->out_offset[a]);
    }
    n = put_words(words, n, attr_flags >> 4);   /* per instance: the others */
    n = put_words(words, n, 0);                 /* the slots of the first four */
    n = put_words(words, n, 0);                 /* strides of more slots */
    n = put_words(words, n, 0);                 /* blend states of targets 4 .. 7 */
    p->off_blend_constants = n;
    for (uint32_t c = 0; c < 4; ++c) {
      float v = cb ? cb->blendConstants[c] : 0.0f;
      if (v != v) {
        why = "a NaN blend constant";
        result = VK_ERROR_INITIALIZATION_FAILED;
        goto fail;
      }
      n = put_words(words, n, fbits(v));
    }
    const bool need_raster = rs->depthBiasEnable || stencil || fill != 0 || rs->depthClampEnable || p->dyn_depth_bias || p->dyn_stencil_compare || p->dyn_stencil_write || p->dyn_stencil_ref;
    if (need_raster) {
      if (!has_rasterizer_state) {
        why = "depth bias or stencil state";
        result = VK_ERROR_FEATURE_NOT_PRESENT;
        goto fail;
      }
      n = put_words(words, n, 0x31545352u);   /* kPipelineRasterTag ('RST1') */
      n = put_words(words, n, 16);
      n = put_words(words, n, fill);   /* fill mode: solid, wireframe or point */
      n = put_words(words, n, rs->depthClampEnable ? 0 : 1);   /* depth clip (off: depth clamped to the range) */
      p->off_bias_constant = n, n = put_words(words, n, fbits(rs->depthBiasEnable ? rs->depthBiasConstantFactor : 0.0f));
      p->off_bias_slope = n, n = put_words(words, n, fbits(rs->depthBiasEnable ? rs->depthBiasSlopeFactor : 0.0f));
      p->off_bias_clamp = n, n = put_words(words, n, fbits(rs->depthBiasEnable ? rs->depthBiasClamp : 0.0f));
      n = put_words(words, n, 0);   /* depth bias unorm bits: float depth */
      n = put_words(words, n, stencil ? 1 : 0);   /* separate back stencil */
      n = put_words(words, n, back_compare);
      n = put_words(words, n, back_fail);
      n = put_words(words, n, back_depth_fail);
      n = put_words(words, n, back_pass);
      p->off_back_compare_mask = n, n = put_words(words, n, back_compare_mask);
      p->off_back_write_mask = n, n = put_words(words, n, back_write_mask);
      n = put_words(words, n, 0);   /* logic operation off */
      n = put_words(words, n, 0);   /* logic op */
      p->off_back_reference = n, n = put_words(words, n, back_reference);
    }
  }
  p->npipe_words = n;
  if (!STATUS_OK(kmt_escape(d, words, n * 4))) {
    why = "the adapter refused the pipeline";
    result = VK_ERROR_FEATURE_NOT_PRESENT;
    goto fail;
  }
  p->pipe = words[0];
  if (!p->pipe) goto fail;
  words[0] = 2;   /* (the template keeps CreatePipeline as its operation word for dynamic variants) */
  for (uint32_t s = 0; s < 2; ++s) spv_close(stages[s].m);
  *out = p;
  return VK_SUCCESS;
fail:
  if (why) trace(why);
  for (uint32_t s = 0; s < 2; ++s)
    if (stages[s].m) spv_close(stages[s].m);
  if (p->vs) {
    uint32_t req[2] = {3, p->vs};   /* DestroyShader */
    kmt_escape(d, req, 8);
  }
  if (p->fs) {
    uint32_t req[2] = {3, p->fs};   /* DestroyShader */
    kmt_escape(d, req, 8);
  }
  vk_free(p);
  return result;
}

VKAPI VkResult VKAPI_CALL vkCreateGraphicsPipelines(VkDevice device, VkPipelineCache cache, uint32_t count, const VkGraphicsPipelineCreateInfo *infos, const VkAllocationCallbacks *alloc, VkPipeline *out) {
  (void)cache, (void)alloc;
  VkResult first_error = VK_SUCCESS;
  for (uint32_t i = 0; i < count; ++i) {
    Pipe *p = NULL;
    VkResult r = create_one_pipeline((Device *)device, &infos[i], &p);
    out[i] = r == VK_SUCCESS ? (VkPipeline)p : VK_NULL_HANDLE;
    if (r != VK_SUCCESS && first_error == VK_SUCCESS) first_error = r;
  }
  return first_error;
}
/* A compute pipeline: the kernel's compute pipeline of the translated shader (the adapter's kFeatureCompute). */
static VkResult create_one_compute_pipeline(Device *d, const VkComputePipelineCreateInfo *ci, Pipe **out) {
  const Caps *caps = &d->pd->caps;
  if (!(caps->features & FEAT_COMPUTE)) {
    trace("the adapter has no compute shaders");
    return VK_ERROR_FEATURE_NOT_PRESENT;
  }
  if (ci->stage.stage != VK_SHADER_STAGE_COMPUTE_BIT || !ci->stage.module) return VK_ERROR_INITIALIZATION_FAILED;
  Pipe *p = vk_alloc(sizeof(Pipe));
  if (!p) return VK_ERROR_OUT_OF_HOST_MEMORY;
  p->dev = d, p->layout = (PipeLayout *)ci->layout, p->compute = true;
  VkResult result = VK_ERROR_INVALID_SHADER_NV;
  const char *why = NULL;
  SpvAllocator allocator = {spv_alloc, spv_release, NULL};
  const Shader *sh = (const Shader *)ci->stage.module;
  uint32_t ids[16], values[16];
  uint32_t nspec = specialization(ci->stage.pSpecializationInfo, ids, values, 16);
  Stage stage = {spv_open(sh->words, sh->nwords, &allocator), SPV_STAGE_COMPUTE};
  const uint8_t *dxbc = NULL;
  uint32_t size = 0;
  uint32_t words[2] = {5, 0};   /* CreateComputePipeline */
  if (!stage.m || spv_reflect(stage.m, SPV_STAGE_COMPUTE, ci->stage.pName, ids, values, nspec)) {
    why = stage.m ? spv_error(stage.m) : "not a SPIR-V module";
    goto fail;
  }
  if (!assign_resources(p, &stage, 1, caps, &why)) {
    result = VK_ERROR_FEATURE_NOT_PRESENT;
    goto fail;
  }
  if (spv_emit(stage.m, &dxbc, &size)) {
    why = spv_error(stage.m);
    goto fail;
  }
  if (!create_kernel_shader(d, dxbc, size, 2, &p->vs)) {
    why = "the adapter does not take the translated compute shader (barriers in a group of more than 256 threads, or something it lacks)";
    result = VK_ERROR_FEATURE_NOT_PRESENT;
    goto fail;
  }
  words[1] = p->vs;
  if (!STATUS_OK(kmt_escape(d, words, sizeof words)) || !words[0]) {
    why = "the adapter refused the compute pipeline";
    result = VK_ERROR_FEATURE_NOT_PRESENT;
    goto fail;
  }
  p->pipe = words[0];
  spv_close(stage.m);
  *out = p;
  return VK_SUCCESS;
fail:
  if (why) trace(why);
  if (stage.m) spv_close(stage.m);
  if (p->vs) {
    uint32_t req[2] = {3, p->vs};   /* DestroyShader */
    kmt_escape(d, req, 8);
  }
  vk_free(p);
  return result;
}

VKAPI VkResult VKAPI_CALL vkCreateComputePipelines(VkDevice device, VkPipelineCache cache, uint32_t count, const VkComputePipelineCreateInfo *infos, const VkAllocationCallbacks *alloc, VkPipeline *out) {
  (void)cache, (void)alloc;
  VkResult first_error = VK_SUCCESS;
  for (uint32_t i = 0; i < count; ++i) {
    Pipe *p = NULL;
    VkResult r = create_one_compute_pipeline((Device *)device, &infos[i], &p);
    out[i] = r == VK_SUCCESS ? (VkPipeline)p : VK_NULL_HANDLE;
    if (r != VK_SUCCESS && first_error == VK_SUCCESS) first_error = r;
  }
  return first_error;
}
VKAPI void VKAPI_CALL vkDestroyPipeline(VkDevice device, VkPipeline pipeline, const VkAllocationCallbacks *alloc) {
  Pipe *p = (Pipe *)pipeline;
  (void)alloc;
  if (!p) return;
  uint32_t req[2];
  for (uint32_t i = 0; i < p->nvariants; ++i) {
    req[0] = 4, req[1] = p->variants[i].handle, kmt_escape((Device *)device, req, 8);
  }
  if (p->pipe) req[0] = 4, req[1] = p->pipe, kmt_escape((Device *)device, req, 8);   /* DestroyPipeline */
  if (p->vs) req[0] = 3, req[1] = p->vs, kmt_escape((Device *)device, req, 8);       /* DestroyShader */
  if (p->fs) req[0] = 3, req[1] = p->fs, kmt_escape((Device *)device, req, 8);
  vk_free(p);
}
