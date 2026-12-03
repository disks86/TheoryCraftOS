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

/* The slot plans of d3d11.dll (see SlotPlan in d3d11.c): which stage's t<n> and s<n> each slot of a draw's tables shows. Part of d3d11.c. */

static void slot_variants_free(struct Shader *s) {
  for (SlotVariant *v = s->slot_variants; v;) {
    SlotVariant *next = v->next;
    mem_free(v->code);
    mem_free(v);
    v = next;
  }
  s->slot_variants = NULL;
}

/* The code `code` (of `s`: its own, or a class linkage variant's, `base` its id) with the registers renumbered: kept with the shader, made once. NULL when it
 * cannot be made. */
static const SlotVariant *slot_variant(Shader *s, const BYTE *code, SIZE_T bytes, UINT base, const BYTE *textures, const BYTE *samplers) {
  for (const SlotVariant *v = s->slot_variants; v; v = v->next)
    if (v->base == base && memcmp(v->textures, textures, PLAN_REGISTERS) == 0 && memcmp(v->samplers, samplers, PLAN_REGISTERS) == 0) return v;
  SlotVariant *v = mem_alloc(sizeof *v);
  BYTE *copy = mem_alloc(bytes ? bytes : 1);
  BYTE all_textures[DS_TEXTURES], all_samplers[DS_SAMPLERS];
  memset(all_textures, DS_KEEP, sizeof all_textures);
  memset(all_samplers, DS_KEEP, sizeof all_samplers);
  memcpy(all_textures, textures, PLAN_REGISTERS);
  memcpy(all_samplers, samplers, PLAN_REGISTERS);
  if (v && copy) memcpy(copy, code, bytes);
  if (!v || !copy || ds_remap(copy, bytes, all_textures, all_samplers) != DL_OK) {
    mem_free(copy);
    mem_free(v);
    return NULL;
  }
  memset(v, 0, sizeof *v);
  v->base = base;
  memcpy(v->textures, textures, PLAN_REGISTERS);
  memcpy(v->samplers, samplers, PLAN_REGISTERS);
  v->code = copy;
  v->id = (UINT)InterlockedIncrement(&g_next_id);
  v->next = s->slot_variants;
  s->slot_variants = v;
  return v;
}

/* The plan of the context's shaders (NULL: a shader's code cannot be had - a class instance of a type it does not know). */
static const SlotPlan *plan_get(Dev *d, Ctx *c) {
  Shader *const shaders[5] = {c->vs, c->ps, c->gs && !c->gs->so_only ? c->gs : NULL, c->hs, c->ds};
  const BYTE *code[5] = {NULL, NULL, NULL, NULL, NULL};
  SIZE_T bytes[5] = {0, 0, 0, 0, 0};
  UINT base[5] = {0, 0, 0, 0, 0};
  for (UINT k = 0; k < 5; ++k) {
    Variant *variant;
    if (shaders[k] && !shader_code(d, c, k, shaders[k], &code[k], &bytes[k], &base[k], &variant)) return NULL;
  }
  /* (the plan of the draw before, when this one has the same shaders - most have -: found without looking through all that are kept) */
  if (d->plan_last && d->plan_last->made && memcmp(d->plan_last->base, base, sizeof base) == 0) {
    d->plan_last->last_used = ++d->plan_clock;
    return d->plan_last;
  }
  SlotPlan *oldest = &d->plans[0];
  for (UINT i = 0; i < PLAN_SLOTS; ++i) {
    SlotPlan *p = &d->plans[i];
    if (p->made && memcmp(p->base, base, sizeof base) == 0) {
      p->last_used = ++d->plan_clock;
      d->plan_last = p;
      return p;
    }
    if (!p->made || (oldest->made && p->last_used < oldest->last_used)) oldest = p;
  }
  SlotPlan *p = oldest;
  memset(p, 0, sizeof *p);
  memcpy(p->base, base, sizeof base);
  memset(p->tex_stage, PLAN_NONE, sizeof p->tex_stage);
  memset(p->smp_stage, PLAN_NONE, sizeof p->smp_stage);
  for (UINT k = 0; k < 5; ++k) p->code[k] = code[k], p->bytes[k] = bytes[k], p->id[k] = base[k];
  /* the pixel shader's registers first, then the other stages': each where its number is free ... */
  static const UINT order[5] = {1, 0, 2, 3, 4};
  BYTE textures[5][PLAN_REGISTERS], samplers[5][PLAN_REGISTERS];
  memset(textures, DS_KEEP, sizeof textures);
  memset(samplers, DS_KEEP, sizeof samplers);
  BOOL moved[5] = {FALSE, FALSE, FALSE, FALSE, FALSE};
  for (UINT n = 0; n < 5; ++n) {
    const UINT k = order[n];
    if (!shaders[k]) continue;
    for (UINT r = 0; r < PLAN_REGISTERS; ++r) {
      if (shaders[k]->tex_kind[r] != 0xFF && p->tex_stage[r] == PLAN_NONE) p->tex_stage[r] = (BYTE)k, p->tex_register[r] = (BYTE)r;
      if ((shaders[k]->smp_mask >> r & 1) && p->smp_stage[r] == PLAN_NONE) p->smp_stage[r] = (BYTE)k, p->smp_register[r] = (BYTE)r;
    }
  }
  /* ... and the registers of a stage whose number another stage has, at the lowest slots that are left (none left: the two stages share the slot) */
  for (UINT n = 0; n < 5; ++n) {
    const UINT k = order[n];
    if (!shaders[k]) continue;
    for (UINT r = 0; r < PLAN_REGISTERS; ++r) {
      if (shaders[k]->tex_kind[r] != 0xFF && p->tex_stage[r] != k) {
        for (UINT f = 0; f < PLAN_REGISTERS; ++f) {
          if (p->tex_stage[f] != PLAN_NONE) continue;
          p->tex_stage[f] = (BYTE)k, p->tex_register[f] = (BYTE)r;
          textures[k][r] = (BYTE)f;
          moved[k] = TRUE;
          break;
        }
      }
      if ((shaders[k]->smp_mask >> r & 1) && p->smp_stage[r] != k) {
        for (UINT f = 0; f < PLAN_REGISTERS; ++f) {
          if (p->smp_stage[f] != PLAN_NONE) continue;
          p->smp_stage[f] = (BYTE)k, p->smp_register[f] = (BYTE)r;
          samplers[k][r] = (BYTE)f;
          moved[k] = TRUE;
          break;
        }
      }
    }
  }
  for (UINT k = 0; k < 5 && !p->shared; ++k) {
    if (!moved[k]) continue;
    const SlotVariant *v = slot_variant(shaders[k], code[k], bytes[k], base[k], textures[k], samplers[k]);
    if (!v) {      /* (a program the renumbering does not take: the draw's stages share their slots, as they did before there were plans) */
      p->shared = TRUE;
      for (UINT j = 0; j < 5; ++j) p->code[j] = code[j], p->bytes[j] = bytes[j], p->id[j] = base[j];
      break;
    }
    p->code[k] = v->code;
    p->id[k] = v->id;
  }
  for (UINT k = 0; k < 5; ++k) if (shaders[k] && shaders[k]->wide) p->wide = TRUE;
  if (!p->shared)
    for (UINT r = TEXTURE_SLOTS; r < PLAN_REGISTERS; ++r) if (p->tex_stage[r] != PLAN_NONE) p->wide = TRUE;
  p->made = TRUE;
  p->last_used = ++d->plan_clock;
  return p;
}

/* The views and samplers bound to stage `k` (0 vertex, 1 pixel, 2 geometry, 3 hull, 4 domain). */
static View *stage_view(const Ctx *c, UINT k, UINT r) {
  static const UINT of[5] = {SRV_VS, 0, SRV_GS, SRV_HS, SRV_DS};
  return k == 1 ? c->srv[r] : c->stage_srv[of[k]][r];
}
static Sampler *stage_sampler_of(const Ctx *c, UINT k, UINT r) {
  static const UINT of[5] = {SRV_VS, 0, SRV_GS, SRV_HS, SRV_DS};
  return k == 1 ? c->sampler[r] : c->stage_sampler[of[k]][r];
}
static const Shader *stage_shader_of(const Ctx *c, UINT k) { return k == 0 ? c->vs : k == 1 ? c->ps : k == 2 ? c->gs : k == 3 ? c->hs : c->ds; }
