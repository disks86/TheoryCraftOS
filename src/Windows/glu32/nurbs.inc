/* NURBS curves and surfaces for glu32.dll (included by glu32.c after tess.inc).
 *
 * Curves and surfaces are evaluated directly (Cox-de Boor basis, rational
 * control points where GL_MAP1/2_VERTEX_4 is used), so the renderer works
 * without the OpenGL evaluator state. Untrimmed surfaces get a uniform grid
 * chosen from the sampling property; trimmed surfaces are tessellated in
 * their (u,v) parameter domain with the polygon tessellator above and each
 * output vertex is evaluated on the surface. Normals are the normalized
 * cross product of the partial derivatives (or come from a normal map).
 * Callbacks with the GLU_NURBS_MODE_EXT tessellator mode are supported too. */

#ifndef GLU_NURBS_MODE
#define GLU_NURBS_MODE 100160
#endif
#ifndef GLU_NURBS_RENDERER
#define GLU_NURBS_RENDERER 100162
#endif
#ifndef GLU_NURBS_TESSELLATOR
#define GLU_NURBS_TESSELLATOR 100161
#endif
#ifndef GLU_NURBS_BEGIN
#define GLU_NURBS_BEGIN 100164
#define GLU_NURBS_VERTEX 100165
#define GLU_NURBS_NORMAL 100166
#define GLU_NURBS_COLOR 100167
#define GLU_NURBS_TEXTURE_COORD 100168
#define GLU_NURBS_END 100169
#define GLU_NURBS_BEGIN_DATA 100170
#define GLU_NURBS_VERTEX_DATA 100171
#define GLU_NURBS_NORMAL_DATA 100172
#define GLU_NURBS_COLOR_DATA 100173
#define GLU_NURBS_TEXTURE_COORD_DATA 100174
#define GLU_NURBS_END_DATA 100175
#endif
#ifndef GLU_NURBS_ERROR
#define GLU_NURBS_ERROR GLU_ERROR
#endif

/* SGI's GLU has eight as its largest spline order (OpenGL's original minimum
 * evaluator limit). */
#define TCOS_NURBS_MAX_ORDER 24

typedef void (CALLBACK *TcosNurbsErrorProc)(GLenum);
typedef void (CALLBACK *TcosNurbsBeginProc)(GLenum);
typedef void (CALLBACK *TcosNurbsBeginDataProc)(GLenum, void *);
typedef void (CALLBACK *TcosNurbsVertexProc)(GLfloat *);
typedef void (CALLBACK *TcosNurbsVertexDataProc)(GLfloat *, void *);
typedef void (CALLBACK *TcosNurbsNormalProc)(GLfloat *);
typedef void (CALLBACK *TcosNurbsNormalDataProc)(GLfloat *, void *);
typedef void (CALLBACK *TcosNurbsColorProc)(GLfloat *);
typedef void (CALLBACK *TcosNurbsColorDataProc)(GLfloat *, void *);
typedef void (CALLBACK *TcosNurbsTexProc)(GLfloat *);
typedef void (CALLBACK *TcosNurbsTexDataProc)(GLfloat *, void *);
typedef void (CALLBACK *TcosNurbsEndProc)(void);
typedef void (CALLBACK *TcosNurbsEndDataProc)(void *);

enum {
  NURBS_CURVE_TYPE,
  NURBS_SURFACE_TYPE,
  NURBS_TRIM_TYPE
};

enum {
  NURBS_KIND_VERTEX,
  NURBS_KIND_NORMAL,
  NURBS_KIND_COLOR,
  NURBS_KIND_TEXTURE,
  NURBS_KIND_INDEX,
  NURBS_KIND_TRIM
};

typedef struct TcosNurbsCurve {
  GLenum type;
  int kind;
  int comps;
  int rational;
  int nknots;
  int order;
  int nctl;
  double *knots;
  double *ctl;
  double umin, umax;
} TcosNurbsCurve;

typedef struct TcosNurbsSurface {
  GLenum type;
  int kind;
  int comps;
  int rational;
  int sknots_count, tknots_count;
  int sorder, torder;
  int snctl, tnctl;
  double *sknots;
  double *tknots;
  double *ctl;
  double umin, umax, vmin, vmax;
} TcosNurbsSurface;

typedef struct TcosUv {
  double u, v;
} TcosUv;

typedef struct TcosTrimLoop {
  TcosUv *p;
  int count, cap;
} TcosTrimLoop;

struct GLUnurbs {
  /* properties */
  GLint auto_load_matrix;
  GLint culling;
  GLfloat sampling_tolerance;
  GLint display_mode;
  GLfloat parametric_tolerance;
  GLint sampling_method;
  GLfloat u_step, v_step;
  GLint nurbs_mode;
  GLfloat model[16];
  GLfloat proj[16];
  GLint viewport[4];
  int matrices_loaded;
  /* callbacks */
  TcosNurbsErrorProc error;
  TcosNurbsBeginProc begin;
  TcosNurbsBeginDataProc begin_data;
  TcosNurbsVertexProc vertex;
  TcosNurbsVertexDataProc vertex_data;
  TcosNurbsNormalProc normal;
  TcosNurbsNormalDataProc normal_data;
  TcosNurbsColorProc color;
  TcosNurbsColorDataProc color_data;
  TcosNurbsTexProc tex;
  TcosNurbsTexDataProc tex_data;
  TcosNurbsEndProc end;
  TcosNurbsEndDataProc end_data;
  /* current curve block */
  int in_curve;
  TcosNurbsCurve *curves;
  int curve_count, curve_cap;
  /* current surface block */
  int in_surface;
  int in_trim;
  TcosNurbsSurface *surfaces;
  int surface_count, surface_cap;
  TcosTrimLoop *trims;
  int trim_count, trim_cap;
  /* current trim block */
  int trim_have_pwl;
  double *trim_pwl;
  int trim_pwl_count, trim_pwl_cap;
  TcosNurbsCurve *trim_curves;
  int trim_curve_count, trim_curve_cap;
};

static void tcos_nurbs_render_curve_block(GLUnurbs *n);
static void tcos_nurbs_render_surface_block(GLUnurbs *n);
EXPORT void WINAPI gluEndTrim(GLUnurbs *n);

static void *nurbs_alloc(SIZE_T size) {
  return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size ? size : 1);
}

static void nurbs_free(void *p) {
  if (p) HeapFree(GetProcessHeap(), 0, p);
}

static double nurbs_abs(double v) { return v < 0.0 ? -v : v; }

static int nurbs_grow(void **ptr, int *cap, int need, SIZE_T element) {
  if (need <= *cap) return 1;
  int next = *cap ? *cap : 8;
  while (next < need) {
    if (next > 0x3FFFFFFF) return 0;
    next *= 2;
  }
  if ((SIZE_T)next > (SIZE_T)-1 / element) return 0;
  void *grown = *ptr ? HeapReAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, *ptr, (SIZE_T)next * element)
                     : HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (SIZE_T)next * element);
  if (!grown) return 0;
  *ptr = grown;
  *cap = next;
  return 1;
}

static void nurbs_error(GLUnurbs *n, GLenum error) {
  if (n && n->error) n->error(error);
}

/* ---- Type descriptors. */

static int nurbs_curve_type_info(GLenum type, int *comps, int *rational, int *kind) {
  switch (type) {
    case GLU_MAP1_TRIM_2: *comps = 2; *rational = 0; *kind = NURBS_KIND_TRIM; return 1;
    case GLU_MAP1_TRIM_3: *comps = 3; *rational = 1; *kind = NURBS_KIND_TRIM; return 1;
    case GL_MAP1_VERTEX_3: *comps = 3; *rational = 0; *kind = NURBS_KIND_VERTEX; return 1;
    case GL_MAP1_VERTEX_4: *comps = 4; *rational = 1; *kind = NURBS_KIND_VERTEX; return 1;
    case GL_MAP1_NORMAL: *comps = 3; *rational = 0; *kind = NURBS_KIND_NORMAL; return 1;
    case GL_MAP1_COLOR_4: *comps = 4; *rational = 0; *kind = NURBS_KIND_COLOR; return 1;
    case GL_MAP1_INDEX: *comps = 1; *rational = 0; *kind = NURBS_KIND_INDEX; return 1;
    case GL_MAP1_TEXTURE_COORD_1: *comps = 1; *rational = 0; *kind = NURBS_KIND_TEXTURE; return 1;
    case GL_MAP1_TEXTURE_COORD_2: *comps = 2; *rational = 0; *kind = NURBS_KIND_TEXTURE; return 1;
    case GL_MAP1_TEXTURE_COORD_3: *comps = 3; *rational = 0; *kind = NURBS_KIND_TEXTURE; return 1;
    case GL_MAP1_TEXTURE_COORD_4: *comps = 4; *rational = 0; *kind = NURBS_KIND_TEXTURE; return 1;
    default: return 0;
  }
}

static int nurbs_surface_type_info(GLenum type, int *comps, int *rational, int *kind) {
  switch (type) {
    case GL_MAP2_VERTEX_3: *comps = 3; *rational = 0; *kind = NURBS_KIND_VERTEX; return 1;
    case GL_MAP2_VERTEX_4: *comps = 4; *rational = 1; *kind = NURBS_KIND_VERTEX; return 1;
    case GL_MAP2_NORMAL: *comps = 3; *rational = 0; *kind = NURBS_KIND_NORMAL; return 1;
    case GL_MAP2_COLOR_4: *comps = 4; *rational = 0; *kind = NURBS_KIND_COLOR; return 1;
    case GL_MAP2_INDEX: *comps = 1; *rational = 0; *kind = NURBS_KIND_INDEX; return 1;
    case GL_MAP2_TEXTURE_COORD_1: *comps = 1; *rational = 0; *kind = NURBS_KIND_TEXTURE; return 1;
    case GL_MAP2_TEXTURE_COORD_2: *comps = 2; *rational = 0; *kind = NURBS_KIND_TEXTURE; return 1;
    case GL_MAP2_TEXTURE_COORD_3: *comps = 3; *rational = 0; *kind = NURBS_KIND_TEXTURE; return 1;
    case GL_MAP2_TEXTURE_COORD_4: *comps = 4; *rational = 0; *kind = NURBS_KIND_TEXTURE; return 1;
    default: return 0;
  }
}

static void nurbs_free_curve(TcosNurbsCurve *c) {
  nurbs_free(c->knots);
  nurbs_free(c->ctl);
  memset(c, 0, sizeof(*c));
}

static void nurbs_free_surface(TcosNurbsSurface *s) {
  nurbs_free(s->sknots);
  nurbs_free(s->tknots);
  nurbs_free(s->ctl);
  memset(s, 0, sizeof(*s));
}

static void nurbs_free_trim_loop(TcosTrimLoop *l) {
  nurbs_free(l->p);
  memset(l, 0, sizeof(*l));
}

static void nurbs_clear_curves(GLUnurbs *n) {
  for (int i = 0; i < n->curve_count; ++i) nurbs_free_curve(&n->curves[i]);
  n->curve_count = 0;
}

static void nurbs_clear_surfaces(GLUnurbs *n) {
  for (int i = 0; i < n->surface_count; ++i) nurbs_free_surface(&n->surfaces[i]);
  n->surface_count = 0;
}

static void nurbs_clear_trims(GLUnurbs *n) {
  for (int i = 0; i < n->trim_count; ++i) nurbs_free_trim_loop(&n->trims[i]);
  n->trim_count = 0;
}

static void nurbs_clear_trim_block(GLUnurbs *n) {
  for (int i = 0; i < n->trim_curve_count; ++i) nurbs_free_curve(&n->trim_curves[i]);
  n->trim_curve_count = 0;
  nurbs_free(n->trim_pwl);
  n->trim_pwl = NULL;
  n->trim_pwl_count = 0;
  n->trim_pwl_cap = 0;
  n->trim_have_pwl = 0;
}

static int nurbs_copy_knots(GLUnurbs *n, const GLfloat *knots, int nknots, int order, GLenum error_context,
                            double **out, int *out_nctl, double *umin, double *umax) {
  (void)error_context;
  if (!knots || nknots < order * 2) {
    nurbs_error(n, GLU_NURBS_ERROR2);
    return 0;
  }
  const int nctl = nknots - order;
  for (int i = 1; i < nknots; ++i) {
    if (knots[i] < knots[i - 1]) {
      nurbs_error(n, GLU_NURBS_ERROR4);
      return 0;
    }
  }
  const double lo = knots[order - 1], hi = knots[nctl];
  if (!(lo < hi)) {
    nurbs_error(n, GLU_NURBS_ERROR3);
    return 0;
  }
  for (int i = 0; i < nknots;) {
    int j = i + 1;
    while (j < nknots && knots[j] == knots[i]) ++j;
    if (j - i > order) {
      nurbs_error(n, GLU_NURBS_ERROR5);
      return 0;
    }
    i = j;
  }
  double *copy = (double *)nurbs_alloc((SIZE_T)nknots * sizeof(double));
  if (!copy) {
    nurbs_error(n, GLU_OUT_OF_MEMORY);
    return 0;
  }
  for (int i = 0; i < nknots; ++i) copy[i] = (double)knots[i];
  *out = copy;
  *out_nctl = nctl;
  *umin = lo;
  *umax = hi;
  return 1;
}

static int nurbs_copy_curve(GLUnurbs *n, GLint nknots, GLfloat *knot, GLint stride, GLfloat *ctlarray, GLint order,
                            GLenum type, TcosNurbsCurve *out) {
  int comps, rational, kind;
  if (!nurbs_curve_type_info(type, &comps, &rational, &kind)) {
    nurbs_error(n, GLU_NURBS_ERROR35);
    return 0;
  }
  if (order < 1) {
    nurbs_error(n, GLU_NURBS_ERROR1);
    return 0;
  }
  if (!knot || nknots < order * 2) {
    nurbs_error(n, GLU_NURBS_ERROR2);
    return 0;
  }
  if (order > TCOS_NURBS_MAX_ORDER) {
    nurbs_error(n, GLU_NURBS_ERROR1);
    return 0;
  }
  if (stride < 0) {
    nurbs_error(n, GLU_NURBS_ERROR34);
    return 0;
  }
  if (!ctlarray) {
    nurbs_error(n, GLU_NURBS_ERROR36);
    return 0;
  }
  double umin, umax;
  int nctl;
  double *knots = NULL;
  if (!nurbs_copy_knots(n, knot, nknots, order, type, &knots, &nctl, &umin, &umax)) return 0;
  double *ctl = (double *)nurbs_alloc((SIZE_T)nctl * (SIZE_T)comps * sizeof(double));
  if (!ctl) {
    nurbs_free(knots);
    nurbs_error(n, GLU_OUT_OF_MEMORY);
    return 0;
  }
  for (int i = 0; i < nctl; ++i) {
    const GLfloat *src = ctlarray + (SIZE_T)i * (SIZE_T)stride;
    for (int k = 0; k < comps; ++k) ctl[(SIZE_T)i * comps + k] = (double)src[k];
  }
  memset(out, 0, sizeof(*out));
  out->type = type;
  out->kind = kind;
  out->comps = comps;
  out->rational = rational;
  out->nknots = nknots;
  out->order = order;
  out->nctl = nctl;
  out->knots = knots;
  out->ctl = ctl;
  out->umin = umin;
  out->umax = umax;
  return 1;
}

static int nurbs_copy_surface(GLUnurbs *n, GLint sknots_count, GLfloat *sknot, GLint tknots_count, GLfloat *tknot,
                              GLint s_stride, GLint t_stride, GLfloat *ctlarray, GLint sorder, GLint torder,
                              GLenum type, TcosNurbsSurface *out) {
  int comps, rational, kind;
  if (!nurbs_surface_type_info(type, &comps, &rational, &kind)) {
    nurbs_error(n, GLU_NURBS_ERROR35);
    return 0;
  }
  if (sorder < 1 || torder < 1) {
    nurbs_error(n, GLU_NURBS_ERROR1);
    return 0;
  }
  if (!sknot || sknots_count < sorder * 2 || !tknot || tknots_count < torder * 2) {
    nurbs_error(n, GLU_NURBS_ERROR2);
    return 0;
  }
  if (sorder > TCOS_NURBS_MAX_ORDER || torder > TCOS_NURBS_MAX_ORDER) {
    nurbs_error(n, GLU_NURBS_ERROR1);
    return 0;
  }
  if (s_stride < 0 || t_stride < 0) {
    nurbs_error(n, GLU_NURBS_ERROR34);
    return 0;
  }
  if (!ctlarray) {
    nurbs_error(n, GLU_NURBS_ERROR36);
    return 0;
  }
  double umin, umax, vmin, vmax;
  int snctl, tnctl;
  double *sk = NULL, *tk = NULL;
  if (!nurbs_copy_knots(n, sknot, sknots_count, sorder, type, &sk, &snctl, &umin, &umax)) return 0;
  if (!nurbs_copy_knots(n, tknot, tknots_count, torder, type, &tk, &tnctl, &vmin, &vmax)) {
    nurbs_free(sk);
    return 0;
  }
  const SIZE_T count = (SIZE_T)snctl * (SIZE_T)tnctl * (SIZE_T)comps;
  double *ctl = (double *)nurbs_alloc(count * sizeof(double));
  if (!ctl) {
    nurbs_free(sk);
    nurbs_free(tk);
    nurbs_error(n, GLU_OUT_OF_MEMORY);
    return 0;
  }
  for (int i = 0; i < snctl; ++i) {
    for (int j = 0; j < tnctl; ++j) {
      const GLfloat *src = ctlarray + (SIZE_T)i * (SIZE_T)s_stride + (SIZE_T)j * (SIZE_T)t_stride;
      double *dst = ctl + ((SIZE_T)i * tnctl + (SIZE_T)j) * comps;
      for (int k = 0; k < comps; ++k) dst[k] = (double)src[k];
    }
  }
  memset(out, 0, sizeof(*out));
  out->type = type;
  out->kind = kind;
  out->comps = comps;
  out->rational = rational;
  out->sknots_count = sknots_count;
  out->tknots_count = tknots_count;
  out->sorder = sorder;
  out->torder = torder;
  out->snctl = snctl;
  out->tnctl = tnctl;
  out->sknots = sk;
  out->tknots = tk;
  out->ctl = ctl;
  out->umin = umin;
  out->umax = umax;
  out->vmin = vmin;
  out->vmax = vmax;
  return 1;
}

/* ---- B-spline evaluation. */

static int nurbs_find_span(int nctl, int order, const double *knots, double u) {
  const int degree = order - 1;
  if (u <= knots[degree]) return degree;
  if (u >= knots[nctl]) return nctl - 1;
  int low = degree, high = nctl;
  int mid = (low + high) / 2;
  while (u < knots[mid] || u >= knots[mid + 1]) {
    if (u < knots[mid])
      high = mid;
    else
      low = mid;
    mid = (low + high) / 2;
  }
  return mid;
}

/* Basis functions of degree d on the local span: N[0..d] for control points
 * span-d .. span. */
static void nurbs_basis(int span, double u, int degree, const double *knots, double *N) {
  if (degree == 0) {
    N[0] = 1.0;
    return;
  }
  double left[TCOS_NURBS_MAX_ORDER + 1], right[TCOS_NURBS_MAX_ORDER + 1];
  N[0] = 1.0;
  for (int j = 1; j <= degree; ++j) {
    left[j] = u - knots[span + 1 - j];
    right[j] = knots[span + j] - u;
    double saved = 0.0;
    for (int r = 0; r < j; ++r) {
      const double denom = right[r + 1] + left[j - r];
      double temp = 0.0;
      if (denom != 0.0) temp = N[r] / denom;
      N[r] = saved + right[r + 1] * temp;
      saved = left[j - r] * temp;
    }
    N[j] = saved;
  }
}

static void nurbs_basis_deriv(int span, double u, int degree, const double *knots, double *N, double *D) {
  nurbs_basis(span, u, degree, knots, N);
  if (degree == 0) {
    D[0] = 0.0;
    return;
  }
  double prev[TCOS_NURBS_MAX_ORDER + 1];
  nurbs_basis(span, u, degree - 1, knots, prev);
  for (int j = 0; j <= degree; ++j) {
    const int i = span - degree + j;
    double term1 = 0.0, term2 = 0.0;
    if (j >= 1) {
      const double den = knots[i + degree] - knots[i];
      if (den != 0.0) term1 = (double)degree * prev[j - 1] / den;
    }
    if (j <= degree - 1) {
      const double den = knots[i + degree + 1] - knots[i + 1];
      if (den != 0.0) term2 = (double)degree * prev[j] / den;
    }
    D[j] = term1 - term2;
  }
}

static void nurbs_curve_eval_values(const TcosNurbsCurve *c, double u, double *out) {
  if (u < c->umin) u = c->umin;
  if (u > c->umax) u = c->umax;
  const int degree = c->order - 1;
  const int span = nurbs_find_span(c->nctl, c->order, c->knots, u);
  double N[TCOS_NURBS_MAX_ORDER + 1];
  nurbs_basis(span, u, degree, c->knots, N);
  for (int k = 0; k < c->comps; ++k) out[k] = 0.0;
  for (int j = 0; j <= degree; ++j) {
    const int idx = span - degree + j;
    const double coeff = N[j];
    const double *p = c->ctl + (SIZE_T)idx * c->comps;
    for (int k = 0; k < c->comps; ++k) out[k] += coeff * p[k];
  }
}

static void nurbs_curve_eval_geometry(const TcosNurbsCurve *c, double u, double pos[3], double *w_out) {
  if (c->rational) {
    double raw[4];
    nurbs_curve_eval_values(c, u, raw);
    const double w = raw[3];
    const double inv = w != 0.0 ? 1.0 / w : 0.0;
    pos[0] = raw[0] * inv;
    pos[1] = raw[1] * inv;
    pos[2] = raw[2] * inv;
    if (w_out) *w_out = w;
  } else {
    double raw[4];
    nurbs_curve_eval_values(c, u, raw);
    pos[0] = raw[0];
    pos[1] = raw[1];
    pos[2] = raw[2];
    if (w_out) *w_out = 1.0;
  }
}

static void nurbs_curve_eval_trim(const TcosNurbsCurve *c, double u, double *tu, double *tv) {
  double raw[4] = {0.0, 0.0, 0.0, 0.0};
  nurbs_curve_eval_values(c, u, raw);
  if (c->rational) {
    /* TRIM_3 stores the weight in component 3; VERTEX_4 in component 4. */
    const double w = c->comps >= 4 ? raw[3] : (c->comps >= 3 ? raw[2] : 1.0);
    const double inv = w != 0.0 ? 1.0 / w : 0.0;
    *tu = raw[0] * inv;
    *tv = c->comps >= 2 ? raw[1] * inv : 0.0;
  } else {
    *tu = raw[0];
    *tv = c->comps >= 2 ? raw[1] : 0.0;
  }
}

static void nurbs_surface_eval_values(const TcosNurbsSurface *s, double u, double v, double *out) {
  if (u < s->umin) u = s->umin;
  if (u > s->umax) u = s->umax;
  if (v < s->vmin) v = s->vmin;
  if (v > s->vmax) v = s->vmax;
  const int du = s->sorder - 1, dv = s->torder - 1;
  const int su = nurbs_find_span(s->snctl, s->sorder, s->sknots, u);
  const int sv = nurbs_find_span(s->tnctl, s->torder, s->tknots, v);
  double Nu[TCOS_NURBS_MAX_ORDER + 1], Nv[TCOS_NURBS_MAX_ORDER + 1];
  nurbs_basis(su, u, du, s->sknots, Nu);
  nurbs_basis(sv, v, dv, s->tknots, Nv);
  for (int k = 0; k < s->comps; ++k) out[k] = 0.0;
  for (int i = 0; i <= du; ++i) {
    const int si = su - du + i;
    for (int j = 0; j <= dv; ++j) {
      const int tj = sv - dv + j;
      const double coeff = Nu[i] * Nv[j];
      const double *p = s->ctl + ((SIZE_T)si * s->tnctl + (SIZE_T)tj) * s->comps;
      for (int k = 0; k < s->comps; ++k) out[k] += coeff * p[k];
    }
  }
}

/* Position and first partial derivatives of a vertex surface. */
static void nurbs_surface_eval_geometry(const TcosNurbsSurface *s, double u, double v, double pos[3], double duv[3],
                                        double dvv[3]) {
  if (u < s->umin) u = s->umin;
  if (u > s->umax) u = s->umax;
  if (v < s->vmin) v = s->vmin;
  if (v > s->vmax) v = s->vmax;
  const int du = s->sorder - 1, dv = s->torder - 1;
  const int su = nurbs_find_span(s->snctl, s->sorder, s->sknots, u);
  const int sv = nurbs_find_span(s->tnctl, s->torder, s->tknots, v);
  double Nu[TCOS_NURBS_MAX_ORDER + 1], Nv[TCOS_NURBS_MAX_ORDER + 1];
  double Du[TCOS_NURBS_MAX_ORDER + 1], Dv[TCOS_NURBS_MAX_ORDER + 1];
  nurbs_basis_deriv(su, u, du, s->sknots, Nu, Du);
  nurbs_basis_deriv(sv, v, dv, s->tknots, Nv, Dv);
  double A[4] = {0, 0, 0, 0}, Au[4] = {0, 0, 0, 0}, Av[4] = {0, 0, 0, 0};
  const int comps = s->comps;
  for (int i = 0; i <= du; ++i) {
    const int si = su - du + i;
    for (int j = 0; j <= dv; ++j) {
      const int tj = sv - dv + j;
      const double *p = s->ctl + ((SIZE_T)si * s->tnctl + (SIZE_T)tj) * comps;
      const double n = Nu[i] * Nv[j];
      const double nu = Du[i] * Nv[j];
      const double nv = Nu[i] * Dv[j];
      for (int k = 0; k < comps; ++k) {
        A[k] += n * p[k];
        Au[k] += nu * p[k];
        Av[k] += nv * p[k];
      }
    }
  }
  if (s->rational) {
    const int coords = comps - 1;
    const double w = A[coords], wu = Au[coords], wv = Av[coords];
    const double inv = w != 0.0 ? 1.0 / w : 0.0;
    for (int k = 0; k < coords; ++k) {
      pos[k] = A[k] * inv;
      if (duv) duv[k] = (Au[k] * w - A[k] * wu) * inv * inv;
      if (dvv) dvv[k] = (Av[k] * w - A[k] * wv) * inv * inv;
    }
    if (coords < 3) {
      for (int k = coords; k < 3; ++k) {
        pos[k] = 0.0;
        if (duv) duv[k] = 0.0;
        if (dvv) dvv[k] = 0.0;
      }
    }
  } else {
    for (int k = 0; k < 3; ++k) {
      pos[k] = k < comps ? A[k] : 0.0;
      if (duv) duv[k] = k < comps ? Au[k] : 0.0;
      if (dvv) dvv[k] = k < comps ? Av[k] : 0.0;
    }
  }
}

/* ---- Matrix helpers for sampling and culling. */

static void nurbs_get_matrices(GLUnurbs *n, GLfloat model[16], GLfloat proj[16], GLint viewport[4]) {
  if (n->auto_load_matrix) {
    glGetFloatv(GL_MODELVIEW_MATRIX, model);
    glGetFloatv(GL_PROJECTION_MATRIX, proj);
    glGetIntegerv(GL_VIEWPORT, viewport);
  } else {
    for (int i = 0; i < 16; ++i) {
      model[i] = n->model[i];
      proj[i] = n->proj[i];
    }
    for (int i = 0; i < 4; ++i) viewport[i] = n->viewport[i];
  }
}

static void nurbs_transform_point(const GLfloat m[16], const double in[4], double out[4]) {
  for (int i = 0; i < 4; ++i)
    out[i] = in[0] * m[i] + in[1] * m[4 + i] + in[2] * m[8 + i] + in[3] * m[12 + i];
}

static int nurbs_project_pixels(const GLfloat model[16], const GLfloat proj[16], const GLint viewport[4],
                                const double pos[3], double w, double *px, double *py) {
  double in[4] = {pos[0] * w, pos[1] * w, pos[2] * w, w}, tmp[4], out[4];
  if (w == 1.0) {
    in[0] = pos[0];
    in[1] = pos[1];
    in[2] = pos[2];
    in[3] = 1.0;
  }
  nurbs_transform_point(model, in, tmp);
  nurbs_transform_point(proj, tmp, out);
  if (out[3] == 0.0) {
    *px = 1e30;
    *py = 1e30;
    return 0;
  }
  const double nx = out[0] / out[3], ny = out[1] / out[3];
  *px = (nx * 0.5 + 0.5) * viewport[2] + viewport[0];
  *py = (ny * 0.5 + 0.5) * viewport[3] + viewport[1];
  return out[3] > 0.0;
}

static double nurbs_pixel_distance(double ax, double ay, double bx, double by) {
  const double dx = ax - bx, dy = ay - by;
  return sqrt(dx * dx + dy * dy);
}

/* ---- Callback / GL emission. */

static void nurbs_emit_begin(GLUnurbs *n, GLenum mode) {
  if (n->nurbs_mode == GLU_NURBS_TESSELLATOR) {
    if (n->begin_data)
      n->begin_data(mode, NULL);
    else if (n->begin)
      n->begin(mode);
  } else {
    glBegin(mode);
  }
}

static void nurbs_emit_end(GLUnurbs *n) {
  if (n->nurbs_mode == GLU_NURBS_TESSELLATOR) {
    if (n->end_data)
      n->end_data(NULL);
    else if (n->end)
      n->end();
  } else {
    glEnd();
  }
}

static void nurbs_emit_vertex(GLUnurbs *n, const double pos[4], int ncoords, const double *normal, const double *color,
                              const double *tex) {
  GLfloat pf[4] = {(GLfloat)pos[0], (GLfloat)pos[1], (GLfloat)pos[2], ncoords > 3 ? (GLfloat)pos[3] : 1.0f};
  if (n->nurbs_mode == GLU_NURBS_TESSELLATOR) {
    if (normal) {
      GLfloat nf[3] = {(GLfloat)normal[0], (GLfloat)normal[1], (GLfloat)normal[2]};
      if (n->normal_data)
        n->normal_data(nf, NULL);
      else if (n->normal)
        n->normal(nf);
    }
    if (color) {
      GLfloat cf[4] = {(GLfloat)color[0], (GLfloat)color[1], (GLfloat)color[2], (GLfloat)color[3]};
      if (n->color_data)
        n->color_data(cf, NULL);
      else if (n->color)
        n->color(cf);
    }
    if (tex) {
      GLfloat tf[4] = {(GLfloat)tex[0], (GLfloat)tex[1], (GLfloat)tex[2], (GLfloat)tex[3]};
      if (n->tex_data)
        n->tex_data(tf, NULL);
      else if (n->tex)
        n->tex(tf);
    }
    if (n->vertex_data)
      n->vertex_data(pf, NULL);
    else if (n->vertex)
      n->vertex(pf);
  } else {
    if (normal) glNormal3f((GLfloat)normal[0], (GLfloat)normal[1], (GLfloat)normal[2]);
    if (color) glColor4f((GLfloat)color[0], (GLfloat)color[1], (GLfloat)color[2], (GLfloat)color[3]);
    if (tex) glTexCoord4f((GLfloat)tex[0], (GLfloat)tex[1], (GLfloat)tex[2], (GLfloat)tex[3]);
    if (ncoords > 3)
      glVertex4f(pf[0], pf[1], pf[2], pf[3]);
    else
      glVertex3f(pf[0], pf[1], pf[2]);
  }
}

/* ---- Property and callback API. */

EXPORT GLUnurbs *WINAPI gluNewNurbsRenderer(void) {
  GLUnurbs *n = (GLUnurbs *)nurbs_alloc(sizeof(*n));
  if (!n) return NULL;
  n->auto_load_matrix = 1;
  n->culling = 0;
  n->sampling_tolerance = 50.0f;
  n->display_mode = GLU_FILL;
  n->parametric_tolerance = 0.5f;
  n->sampling_method = GLU_PATH_LENGTH;
  n->u_step = 100.0f;
  n->v_step = 100.0f;
  n->nurbs_mode = GLU_NURBS_RENDERER;
  for (int i = 0; i < 16; ++i) {
    n->model[i] = (i % 5 == 0) ? 1.0f : 0.0f;
    n->proj[i] = (i % 5 == 0) ? 1.0f : 0.0f;
  }
  n->viewport[0] = 0;
  n->viewport[1] = 0;
  n->viewport[2] = 1;
  n->viewport[3] = 1;
  return n;
}

EXPORT void WINAPI gluDeleteNurbsRenderer(GLUnurbs *n) {
  if (!n) return;
  nurbs_clear_curves(n);
  nurbs_clear_surfaces(n);
  nurbs_clear_trims(n);
  nurbs_clear_trim_block(n);
  nurbs_free(n->curves);
  nurbs_free(n->surfaces);
  nurbs_free(n->trims);
  nurbs_free(n->trim_curves);
  nurbs_free(n);
}

EXPORT void WINAPI gluLoadSamplingMatrices(GLUnurbs *n, const GLfloat modelMatrix[16], const GLfloat projMatrix[16],
                                           const GLint viewport[4]) {
  if (!n) return;
  if (modelMatrix)
    for (int i = 0; i < 16; ++i) n->model[i] = modelMatrix[i];
  if (projMatrix)
    for (int i = 0; i < 16; ++i) n->proj[i] = projMatrix[i];
  if (viewport)
    for (int i = 0; i < 4; ++i) n->viewport[i] = viewport[i];
  n->matrices_loaded = 1;
}

EXPORT void WINAPI gluNurbsCallback(GLUnurbs *n, GLenum which, void (CALLBACK *fn)(void)) {
  if (!n) return;
  switch (which) {
    case GLU_NURBS_ERROR: n->error = (TcosNurbsErrorProc)fn; break;
    case GLU_NURBS_BEGIN: n->begin = (TcosNurbsBeginProc)fn; break;
    case GLU_NURBS_BEGIN_DATA: n->begin_data = (TcosNurbsBeginDataProc)fn; break;
    case GLU_NURBS_VERTEX: n->vertex = (TcosNurbsVertexProc)fn; break;
    case GLU_NURBS_VERTEX_DATA: n->vertex_data = (TcosNurbsVertexDataProc)fn; break;
    case GLU_NURBS_NORMAL: n->normal = (TcosNurbsNormalProc)fn; break;
    case GLU_NURBS_NORMAL_DATA: n->normal_data = (TcosNurbsNormalDataProc)fn; break;
    case GLU_NURBS_COLOR: n->color = (TcosNurbsColorProc)fn; break;
    case GLU_NURBS_COLOR_DATA: n->color_data = (TcosNurbsColorDataProc)fn; break;
    case GLU_NURBS_TEXTURE_COORD: n->tex = (TcosNurbsTexProc)fn; break;
    case GLU_NURBS_TEXTURE_COORD_DATA: n->tex_data = (TcosNurbsTexDataProc)fn; break;
    case GLU_NURBS_END: n->end = (TcosNurbsEndProc)fn; break;
    case GLU_NURBS_END_DATA: n->end_data = (TcosNurbsEndDataProc)fn; break;
    default: nurbs_error(n, GLU_INVALID_ENUM); break;
  }
}

EXPORT void WINAPI gluNurbsProperty(GLUnurbs *n, GLenum property, GLfloat value) {
  if (!n) return;
  switch (property) {
    case GLU_AUTO_LOAD_MATRIX: n->auto_load_matrix = value != 0.0f; return;
    case GLU_CULLING: n->culling = value != 0.0f; return;
    case GLU_SAMPLING_TOLERANCE: n->sampling_tolerance = value; return;
    case GLU_DISPLAY_MODE:
      if (value != GLU_FILL && value != GLU_OUTLINE_POLYGON && value != GLU_OUTLINE_PATCH) {
        nurbs_error(n, GLU_INVALID_VALUE);
        return;
      }
      n->display_mode = (GLint)value;
      return;
    case GLU_PARAMETRIC_TOLERANCE: n->parametric_tolerance = value; return;
    case GLU_SAMPLING_METHOD:
      if (value != GLU_PATH_LENGTH && value != GLU_PARAMETRIC_ERROR && value != GLU_DOMAIN_DISTANCE) {
        nurbs_error(n, GLU_INVALID_VALUE);
        return;
      }
      n->sampling_method = (GLint)value;
      return;
    case GLU_U_STEP: n->u_step = value; return;
    case GLU_V_STEP: n->v_step = value; return;
    case GLU_NURBS_MODE:
      if (value != GLU_NURBS_RENDERER && value != GLU_NURBS_TESSELLATOR) {
        nurbs_error(n, GLU_INVALID_ENUM);
        return;
      }
      n->nurbs_mode = (GLint)value;
      return;
    default: nurbs_error(n, GLU_INVALID_ENUM); return;
  }
}

EXPORT void WINAPI gluGetNurbsProperty(GLUnurbs *n, GLenum property, GLfloat *value) {
  if (!n || !value) return;
  switch (property) {
    case GLU_AUTO_LOAD_MATRIX: *value = (GLfloat)n->auto_load_matrix; return;
    case GLU_CULLING: *value = (GLfloat)n->culling; return;
    case GLU_SAMPLING_TOLERANCE: *value = n->sampling_tolerance; return;
    case GLU_DISPLAY_MODE: *value = (GLfloat)n->display_mode; return;
    case GLU_PARAMETRIC_TOLERANCE: *value = n->parametric_tolerance; return;
    case GLU_SAMPLING_METHOD: *value = (GLfloat)n->sampling_method; return;
    case GLU_U_STEP: *value = n->u_step; return;
    case GLU_V_STEP: *value = n->v_step; return;
    case GLU_NURBS_MODE: *value = (GLfloat)n->nurbs_mode; return;
    default: nurbs_error(n, GLU_INVALID_ENUM); return;
  }
}

/* ---- Curve/surface input API. */

EXPORT void WINAPI gluBeginCurve(GLUnurbs *n) {
  if (!n) return;
  if (n->in_curve || n->in_surface) {
    nurbs_error(n, GLU_NURBS_ERROR6);
    return;
  }
  nurbs_clear_curves(n);
  n->in_curve = 1;
}

EXPORT void WINAPI gluEndCurve(GLUnurbs *n) {
  if (!n) return;
  if (!n->in_curve) {
    nurbs_error(n, GLU_NURBS_ERROR7);
    return;
  }
  n->in_curve = 0;
  tcos_nurbs_render_curve_block(n);
  nurbs_clear_curves(n);
}

EXPORT void WINAPI gluNurbsCurve(GLUnurbs *n, GLint nknots, GLfloat *knot, GLint stride, GLfloat *ctlarray,
                                 GLint order, GLenum type) {
  if (!n) return;
  if (n->in_trim) {
    int comps, rational, kind;
    if (!nurbs_curve_type_info(type, &comps, &rational, &kind)) {
      nurbs_error(n, GLU_NURBS_ERROR35);
      return;
    }
    /* Mesa accepts any valid curve map type as a trim curve and mixes PWL and
     * NURBS trim curves in one loop; it does not emit ERROR14, ERROR21 or
     * ERROR24 here. The control points are used as 2D (u,v) trim coordinates. */
    TcosNurbsCurve c;
    if (!nurbs_copy_curve(n, nknots, knot, stride, ctlarray, order, type, &c)) return;
    if (!nurbs_grow((void **)&n->trim_curves, &n->trim_curve_cap, n->trim_curve_count + 1, sizeof(TcosNurbsCurve))) {
      nurbs_free_curve(&c);
      nurbs_error(n, GLU_OUT_OF_MEMORY);
      return;
    }
    n->trim_curves[n->trim_curve_count++] = c;
    return;
  }
  int comps, rational, kind;
  if (!nurbs_curve_type_info(type, &comps, &rational, &kind)) {
    nurbs_error(n, GLU_NURBS_ERROR35);
    return;
  }
  if (kind == NURBS_KIND_TRIM && n->in_curve) {
    nurbs_error(n, GLU_NURBS_ERROR14);
    return;
  }
  TcosNurbsCurve c;
  if (!nurbs_copy_curve(n, nknots, knot, stride, ctlarray, order, type, &c)) return;
  if (!n->in_curve) {
    nurbs_free_curve(&c);
    return;
  }
  for (int i = 0; i < n->curve_count; ++i) {
    if (n->curves[i].kind == kind) {
      nurbs_free_curve(&c);
      return;
    }
  }
  if (!nurbs_grow((void **)&n->curves, &n->curve_cap, n->curve_count + 1, sizeof(TcosNurbsCurve))) {
    nurbs_free_curve(&c);
    nurbs_error(n, GLU_OUT_OF_MEMORY);
    return;
  }
  n->curves[n->curve_count++] = c;
}

EXPORT void WINAPI gluBeginSurface(GLUnurbs *n) {
  if (!n) return;
  if (n->in_surface || n->in_curve) {
    nurbs_error(n, GLU_NURBS_ERROR27);
    return;
  }
  nurbs_clear_surfaces(n);
  nurbs_clear_trims(n);
  n->in_surface = 1;
  n->in_trim = 0;
}

EXPORT void WINAPI gluEndSurface(GLUnurbs *n) {
  if (!n) return;
  if (!n->in_surface) {
    nurbs_error(n, GLU_NURBS_ERROR13);
    return;
  }
  if (n->in_trim) {
    nurbs_error(n, GLU_NURBS_ERROR12);
    gluEndTrim(n);
    return;
  }
  n->in_surface = 0;
  tcos_nurbs_render_surface_block(n);
  nurbs_clear_surfaces(n);
  nurbs_clear_trims(n);
}

EXPORT void WINAPI gluNurbsSurface(GLUnurbs *n, GLint sknot_count, GLfloat *sknot, GLint tknot_count, GLfloat *tknot,
                                   GLint s_stride, GLint t_stride, GLfloat *ctlarray, GLint sorder, GLint torder,
                                   GLenum type) {
  if (!n) return;
  if (!n->in_surface) {
    /* Validate first so malformed data reports its own error; a valid surface
     * outside a block is accepted silently. */
    TcosNurbsSurface tmp;
    if (nurbs_copy_surface(n, sknot_count, sknot, tknot_count, tknot, s_stride, t_stride, ctlarray, sorder, torder, type, &tmp))
      nurbs_free_surface(&tmp);
    return;
  }
  int comps, rational, kind;
  if (!nurbs_surface_type_info(type, &comps, &rational, &kind)) {
    nurbs_error(n, GLU_NURBS_ERROR35);
    return;
  }
  TcosNurbsSurface s;
  if (!nurbs_copy_surface(n, sknot_count, sknot, tknot_count, tknot, s_stride, t_stride, ctlarray, sorder, torder, type, &s))
    return;
  for (int i = 0; i < n->surface_count; ++i) {
    if (n->surfaces[i].kind == kind) {
      nurbs_free_surface(&s);
      return;
    }
  }
  if (!nurbs_grow((void **)&n->surfaces, &n->surface_cap, n->surface_count + 1, sizeof(TcosNurbsSurface))) {
    nurbs_free_surface(&s);
    nurbs_error(n, GLU_OUT_OF_MEMORY);
    return;
  }
  n->surfaces[n->surface_count++] = s;
}

EXPORT void WINAPI gluBeginTrim(GLUnurbs *n) {
  if (!n) return;
  if (!n->in_surface) {
    nurbs_error(n, GLU_NURBS_ERROR15);
    if (!n->in_trim) {
      nurbs_clear_trim_block(n);
      n->in_trim = 1;
    }
    return;
  }
  if (n->in_trim) {
    nurbs_error(n, GLU_NURBS_ERROR16);
    return;
  }
  nurbs_clear_trim_block(n);
  n->in_trim = 1;
}

EXPORT void WINAPI gluPwlCurve(GLUnurbs *n, GLint count, GLfloat *array, GLint stride, GLenum type) {
  if (!n) return;
  if (type != GLU_MAP1_TRIM_2 && type != GLU_MAP1_TRIM_3) {
    nurbs_error(n, GLU_NURBS_ERROR22);
    return;
  }
  if (!n->in_trim) {
    nurbs_error(n, GLU_NURBS_ERROR19);
    return;
  }
  if (count < 0) {
    nurbs_error(n, GLU_NURBS_ERROR33);
    return;
  }
  if (stride < 0) {
    nurbs_error(n, GLU_NURBS_ERROR34);
    return;
  }
  if (!array && count > 0) {
    nurbs_error(n, GLU_NURBS_ERROR36);
    return;
  }
  /* Mesa appends PWL trim curves without reporting ERROR20 or ERROR21. */
  if (count > 0) {
    const int old = n->trim_have_pwl ? n->trim_pwl_count : 0;
    if (count > 0x1FFFFFFF - old) {
      nurbs_error(n, GLU_OUT_OF_MEMORY);
      return;
    }
    const int total = old + count;
    if (!nurbs_grow((void **)&n->trim_pwl, &n->trim_pwl_cap, total * 2, sizeof(double))) {
      nurbs_error(n, GLU_OUT_OF_MEMORY);
      return;
    }
    for (int i = 0; i < count; ++i) {
      const GLfloat *src = array + (SIZE_T)i * (SIZE_T)stride;
      double u = src[0], v = src[1];
      if (type == GLU_MAP1_TRIM_3) {
        const double w = src[2];
        if (w != 0.0) {
          u /= w;
          v /= w;
        }
      }
      n->trim_pwl[(old + i) * 2] = u;
      n->trim_pwl[(old + i) * 2 + 1] = v;
    }
    n->trim_pwl_count = total;
  } else if (!n->trim_have_pwl) {
    n->trim_pwl_count = 0;
  }
  n->trim_have_pwl = 1;
}

EXPORT void WINAPI gluEndTrim(GLUnurbs *n) {
  if (!n) return;
  if (!n->in_trim) {
    nurbs_error(n, GLU_NURBS_ERROR17);
    return;
  }
  n->in_trim = 0;
  TcosTrimLoop loop;
  memset(&loop, 0, sizeof(loop));
  int ok = 1;
  const double close_tol = 1e-4;
  if (!n->trim_have_pwl && n->trim_curve_count == 0) {
    nurbs_error(n, GLU_NURBS_ERROR18);
    ok = 0;
  }
  if (ok && n->trim_have_pwl) {
    if (n->trim_pwl_count < 3) {
      nurbs_error(n, GLU_NURBS_ERROR18);
      ok = 0;
    } else {
      for (int i = 0; i < n->trim_pwl_count; ++i) {
        if (loop.count > 0) {
          const TcosUv *last = &loop.p[loop.count - 1];
          if (nurbs_abs(last->u - n->trim_pwl[i * 2]) <= close_tol &&
              nurbs_abs(last->v - n->trim_pwl[i * 2 + 1]) <= close_tol)
            continue;
        }
        if (!nurbs_grow((void **)&loop.p, &loop.cap, loop.count + 1, sizeof(TcosUv))) {
          nurbs_error(n, GLU_OUT_OF_MEMORY);
          ok = 0;
          break;
        }
        loop.p[loop.count].u = n->trim_pwl[i * 2];
        loop.p[loop.count].v = n->trim_pwl[i * 2 + 1];
        loop.count++;
      }
    }
  }
  if (ok && n->trim_curve_count > 0) {
    /* Sample each NURBS trim curve adaptively in parameter space and join them. */
    for (int ci = 0; ci < n->trim_curve_count && ok; ++ci) {
      const TcosNurbsCurve *c = &n->trim_curves[ci];
      const double span = c->umax - c->umin;
      double tol = span * 1e-4;
      if (tol < 1e-8) tol = 1e-8;
      /* Recursive subdivision with an explicit stack (u0, u1, p0, p1, depth). */
      typedef struct TrimSeg {
        double u0, u1;
        double x0, y0, x1, y1;
        int depth;
      } TrimSeg;
      TrimSeg stack[64];
      int sp = 0;
      double x0, y0, x1, y1;
      nurbs_curve_eval_trim(c, c->umin, &x0, &y0);
      nurbs_curve_eval_trim(c, c->umax, &x1, &y1);
      /* Add the start unless it joins the previous curve's end. */
      if (loop.count == 0 ||
          nurbs_abs(loop.p[loop.count - 1].u - x0) > close_tol ||
          nurbs_abs(loop.p[loop.count - 1].v - y0) > close_tol) {
        /* Mesa joins trim pieces in call order and does not emit ERROR31 for
         * an endpoint that does not match the previous piece. */
        if (!nurbs_grow((void **)&loop.p, &loop.cap, loop.count + 1, sizeof(TcosUv))) {
          nurbs_error(n, GLU_OUT_OF_MEMORY);
          ok = 0;
          break;
        }
        loop.p[loop.count].u = x0;
        loop.p[loop.count].v = y0;
        loop.count++;
      }
      stack[sp].u0 = c->umin;
      stack[sp].u1 = c->umax;
      stack[sp].x0 = x0;
      stack[sp].y0 = y0;
      stack[sp].x1 = x1;
      stack[sp].y1 = y1;
      stack[sp].depth = 0;
      sp++;
      while (sp > 0 && ok) {
        TrimSeg seg = stack[--sp];
        if (seg.depth < 10) {
          const double um = 0.5 * (seg.u0 + seg.u1);
          double xm, ym;
          nurbs_curve_eval_trim(c, um, &xm, &ym);
          const double dx = seg.x1 - seg.x0, dy = seg.y1 - seg.y0;
          const double len = sqrt(dx * dx + dy * dy);
          double dev = 1e30;
          if (len > 0.0) {
            const double dist = nurbs_abs((xm - seg.x0) * dy - (ym - seg.y0) * dx) / len;
            dev = dist;
          } else {
            dev = sqrt((xm - seg.x0) * (xm - seg.x0) + (ym - seg.y0) * (ym - seg.y0));
          }
          if (dev > tol) {
            if (sp + 2 > 64) {
              /* Too deep: accept the segment. */
            } else {
              TrimSeg right;
              right.u0 = um;
              right.u1 = seg.u1;
              right.x0 = xm;
              right.y0 = ym;
              right.x1 = seg.x1;
              right.y1 = seg.y1;
              right.depth = seg.depth + 1;
              seg.u1 = um;
              seg.x1 = xm;
              seg.y1 = ym;
              seg.depth++;
              stack[sp++] = right;
              stack[sp++] = seg;
              continue;
            }
          }
        }
        if (loop.count > 0) {
          const TcosUv *last = &loop.p[loop.count - 1];
          if (nurbs_abs(last->u - seg.x1) <= 1e-10 && nurbs_abs(last->v - seg.y1) <= 1e-10) continue;
        }
        if (!nurbs_grow((void **)&loop.p, &loop.cap, loop.count + 1, sizeof(TcosUv))) {
          nurbs_error(n, GLU_OUT_OF_MEMORY);
          ok = 0;
          break;
        }
        loop.p[loop.count].u = seg.x1;
        loop.p[loop.count].v = seg.y1;
        loop.count++;
      }
    }
  }

  if (ok && loop.count > 1) {
    const TcosUv *a = &loop.p[0], *b = &loop.p[loop.count - 1];
    if (nurbs_abs(a->u - b->u) <= close_tol && nurbs_abs(a->v - b->v) <= close_tol) loop.count--;
  }
  if (ok && loop.count >= 3) {
    if (!nurbs_grow((void **)&n->trims, &n->trim_cap, n->trim_count + 1, sizeof(TcosTrimLoop))) {
      nurbs_error(n, GLU_OUT_OF_MEMORY);
      nurbs_free(loop.p);
    } else {
      n->trims[n->trim_count++] = loop;
    }
  } else {
    nurbs_free(loop.p);
  }
  nurbs_clear_trim_block(n);
}

/* ---- Sampling and rendering: curves. */

typedef struct DoubleArray {
  double *p;
  int count, cap;
} DoubleArray;

static int double_array_add(DoubleArray *a, double v) {
  if (!nurbs_grow((void **)&a->p, &a->cap, a->count + 1, sizeof(double))) return 0;
  a->p[a->count++] = v;
  return 1;
}

static int nurbs_curve_sample_rec(GLUnurbs *n, const TcosNurbsCurve *c, GLfloat model[16], GLfloat proj[16],
                                  GLint viewport[4], double tol, double u0, const double p0[3], double w0, double u1,
                                  const double p1[3], double w1, int depth, DoubleArray *samples) {
  if (depth >= 10) return double_array_add(samples, u1);
  const double um = 0.5 * (u0 + u1);
  double pm[3], wm = 1.0;
  nurbs_curve_eval_geometry(c, um, pm, &wm);
  double x0, y0, x1, y1, xm, ym;
  const int v0 = nurbs_project_pixels(model, proj, viewport, p0, w0, &x0, &y0);
  const int v1 = nurbs_project_pixels(model, proj, viewport, p1, w1, &x1, &y1);
  const int vm = nurbs_project_pixels(model, proj, viewport, pm, wm, &xm, &ym);
  double chord = 1e30, dev = 1e30;
  if (v0 && v1 && vm) {
    chord = nurbs_pixel_distance(x0, y0, x1, y1);
    dev = nurbs_pixel_distance(xm, ym, 0.5 * (x0 + x1), 0.5 * (y0 + y1));
  }
  if (depth > 0 && chord <= tol * 0.5 && dev <= tol * 0.5) return double_array_add(samples, u1);
  if (!nurbs_curve_sample_rec(n, c, model, proj, viewport, tol, u0, p0, w0, um, pm, wm, depth + 1, samples)) return 0;
  return nurbs_curve_sample_rec(n, c, model, proj, viewport, tol, um, pm, wm, u1, p1, w1, depth + 1, samples);
}

static int nurbs_cull_curve_control_points(const TcosNurbsCurve *c, const GLfloat model[16], const GLfloat proj[16]) {
  if (c->nctl <= 0) return 1;
  int all_left = 1, all_right = 1, all_bottom = 1, all_top = 1, all_near = 1, all_far = 1, all_behind = 1;
  for (int i = 0; i < c->nctl; ++i) {
    const double *p = c->ctl + (SIZE_T)i * c->comps;
    double in[4] = {p[0], p[1], p[2], c->rational ? p[3] : 1.0}, tmp[4], clip[4];
    if (c->rational) {
      /* (the control point is homogeneous: transform its row directly) */
      in[0] = p[0];
      in[1] = p[1];
      in[2] = p[2];
      in[3] = p[3];
    }
    nurbs_transform_point(model, in, tmp);
    nurbs_transform_point(proj, tmp, clip);
    const double w = clip[3];
    if (!(clip[0] < -w)) all_left = 0;
    if (!(clip[0] > w)) all_right = 0;
    if (!(clip[1] < -w)) all_bottom = 0;
    if (!(clip[1] > w)) all_top = 0;
    if (!(clip[2] < -w)) all_near = 0;
    if (!(clip[2] > w)) all_far = 0;
    if (w > 0.0) all_behind = 0;
  }
  return all_left || all_right || all_bottom || all_top || all_near || all_far || all_behind;
}

static void tcos_nurbs_render_curve_block(GLUnurbs *n) {
  const TcosNurbsCurve *vertex = NULL, *normal = NULL, *color = NULL, *tex = NULL;
  for (int i = 0; i < n->curve_count; ++i) {
    switch (n->curves[i].kind) {
      case NURBS_KIND_VERTEX: vertex = &n->curves[i]; break;
      case NURBS_KIND_NORMAL: normal = &n->curves[i]; break;
      case NURBS_KIND_COLOR: color = &n->curves[i]; break;
      case NURBS_KIND_TEXTURE: tex = &n->curves[i]; break;
      default: break;
    }
  }
  if (!vertex) {
    if (n->curve_count == 0) {
      nurbs_error(n, GLU_NURBS_ERROR9);
      return;
    }
    nurbs_emit_begin(n, GL_LINE_STRIP);
    nurbs_emit_end(n);
    return;
  }
  GLfloat model[16], proj[16];
  GLint viewport[4];
  nurbs_get_matrices(n, model, proj, viewport);
  if (n->culling && nurbs_cull_curve_control_points(vertex, model, proj)) return;

  DoubleArray samples;
  memset(&samples, 0, sizeof(samples));
  const double domain = vertex->umax - vertex->umin;
  if (n->sampling_method == GLU_DOMAIN_DISTANCE) {
    double steps_d = domain * nurbs_abs((double)n->u_step);
    if (steps_d < 1.0) steps_d = 1.0;
    if (steps_d > 4096.0) steps_d = 4096.0;
    const int steps = (int)(steps_d + 0.999999);
    for (int i = 0; i <= steps; ++i) {
      if (!double_array_add(&samples, vertex->umin + domain * ((double)i / steps))) break;
    }
  } else if (n->sampling_method == GLU_PARAMETRIC_ERROR) {
    double tol = nurbs_abs((double)n->parametric_tolerance);
    if (tol < 1e-4) tol = 1e-4;
    double steps_d = domain / tol;
    if (steps_d < 1.0) steps_d = 1.0;
    if (steps_d > 4096.0) steps_d = 4096.0;
    const int steps = (int)(steps_d + 0.999999);
    for (int i = 0; i <= steps; ++i) {
      if (!double_array_add(&samples, vertex->umin + domain * ((double)i / steps))) break;
    }
  } else {
    double tol = (double)n->sampling_tolerance;
    if (!(tol > 1e-6)) tol = 1.0;
    double p0[3], p1[3], w0 = 1.0, w1 = 1.0;
    nurbs_curve_eval_geometry(vertex, vertex->umin, p0, &w0);
    nurbs_curve_eval_geometry(vertex, vertex->umax, p1, &w1);
    if (!double_array_add(&samples, vertex->umin) ||
        !nurbs_curve_sample_rec(n, vertex, model, proj, viewport, tol, vertex->umin, p0, w0, vertex->umax, p1, w1, 0,
                                &samples))
      samples.count = 0;
  }
  if (samples.count < 2) {
    nurbs_free(samples.p);
    return;
  }
  nurbs_emit_begin(n, GL_LINE_STRIP);
  for (int i = 0; i < samples.count; ++i) {
    const double u = samples.p[i];
    double pos[4] = {0, 0, 0, 0};
    const int ncoords = 3;
    double p3[3], w = 1.0;
    nurbs_curve_eval_geometry(vertex, u, p3, &w);
    pos[0] = p3[0];
    pos[1] = p3[1];
    pos[2] = p3[2];
    double nvec[3], cvec[4], tvec[4] = {0, 0, 0, 0};
    int have_n = 0, have_c = 0, have_t = 0;
    if (normal) {
      double raw[4];
      nurbs_curve_eval_values(normal, u, raw);
      nvec[0] = raw[0];
      nvec[1] = raw[1];
      nvec[2] = raw[2];
      const double len = sqrt(nvec[0] * nvec[0] + nvec[1] * nvec[1] + nvec[2] * nvec[2]);
      if (len > 0.0) {
        nvec[0] /= len;
        nvec[1] /= len;
        nvec[2] /= len;
      }
      have_n = 1;
    }
    if (color) {
      double raw[4];
      nurbs_curve_eval_values(color, u, raw);
      for (int k = 0; k < 4; ++k) cvec[k] = raw[k];
      have_c = 1;
    }
    if (tex) {
      double raw[4] = {0, 0, 0, 0};
      nurbs_curve_eval_values(tex, u, raw);
      for (int k = 0; k < tex->comps && k < 4; ++k) tvec[k] = raw[k];
      have_t = 1;
    }
    nurbs_emit_vertex(n, pos, ncoords, have_n ? nvec : NULL, have_c ? cvec : NULL, have_t ? tvec : NULL);
  }
  nurbs_emit_end(n);
  nurbs_free(samples.p);
}

/* ---- Sampling and rendering: surfaces. */

static void nurbs_surface_vertex_emission(GLUnurbs *n, const TcosNurbsSurface *vertex, const TcosNurbsSurface *nm,
                                          const TcosNurbsSurface *cm, const TcosNurbsSurface *tm, double u, double v) {
  double pos[4] = {0, 0, 0, 0}, du[3], dv[3], geom[3];
  nurbs_surface_eval_geometry(vertex, u, v, geom, du, dv);
  const int ncoords = 3;
  pos[0] = geom[0];
  pos[1] = geom[1];
  pos[2] = geom[2];
  double nvec[3];
  int have_n = 0;
  if (nm) {
    double raw[4];
    nurbs_surface_eval_values(nm, u, v, raw);
    nvec[0] = raw[0];
    nvec[1] = raw[1];
    nvec[2] = raw[2];
    const double len = sqrt(nvec[0] * nvec[0] + nvec[1] * nvec[1] + nvec[2] * nvec[2]);
    if (len > 0.0) {
      nvec[0] /= len;
      nvec[1] /= len;
      nvec[2] /= len;
    }
    have_n = 1;
  } else {
    const double cx = du[1] * dv[2] - du[2] * dv[1];
    const double cy = du[2] * dv[0] - du[0] * dv[2];
    const double cz = du[0] * dv[1] - du[1] * dv[0];
    const double len = sqrt(cx * cx + cy * cy + cz * cz);
    if (len > 0.0) {
      nvec[0] = cx / len;
      nvec[1] = cy / len;
      nvec[2] = cz / len;
    } else {
      nvec[0] = 0.0;
      nvec[1] = 0.0;
      nvec[2] = 1.0;
    }
    have_n = 1;
  }
  double cvec[4] = {1, 1, 1, 1}, tvec[4] = {0, 0, 0, 0};
  int have_c = 0, have_t = 0;
  if (cm) {
    double raw[4];
    nurbs_surface_eval_values(cm, u, v, raw);
    for (int k = 0; k < 4; ++k) cvec[k] = raw[k];
    have_c = 1;
  }
  if (tm) {
    double raw[4] = {0, 0, 0, 0};
    nurbs_surface_eval_values(tm, u, v, raw);
    for (int k = 0; k < tm->comps && k < 4; ++k) tvec[k] = raw[k];
    have_t = 1;
  }
  nurbs_emit_vertex(n, pos, ncoords, have_n ? nvec : NULL, have_c ? cvec : NULL, have_t ? tvec : NULL);
}

static int nurbs_cull_surface_control_points(const TcosNurbsSurface *s, const GLfloat model[16],
                                             const GLfloat proj[16]) {
  if (s->snctl <= 0 || s->tnctl <= 0) return 1;
  int all_left = 1, all_right = 1, all_bottom = 1, all_top = 1, all_near = 1, all_far = 1, all_behind = 1;
  for (int i = 0; i < s->snctl; ++i) {
    for (int j = 0; j < s->tnctl; ++j) {
      const double *p = s->ctl + ((SIZE_T)i * s->tnctl + (SIZE_T)j) * s->comps;
      double in[4] = {p[0], p[1], p[2], s->rational ? p[3] : 1.0}, tmp[4], clip[4];
      nurbs_transform_point(model, in, tmp);
      nurbs_transform_point(proj, tmp, clip);
      const double w = clip[3];
      if (!(clip[0] < -w)) all_left = 0;
      if (!(clip[0] > w)) all_right = 0;
      if (!(clip[1] < -w)) all_bottom = 0;
      if (!(clip[1] > w)) all_top = 0;
      if (!(clip[2] < -w)) all_near = 0;
      if (!(clip[2] > w)) all_far = 0;
      if (w > 0.0) all_behind = 0;
    }
  }
  return all_left || all_right || all_bottom || all_top || all_near || all_far || all_behind;
}

static int nurbs_surface_grid_steps(GLUnurbs *n, const TcosNurbsSurface *v, const GLfloat model[16],
                                    const GLfloat proj[16], const GLint viewport[4], int *out_nu, int *out_nv) {
  const double du = v->umax - v->umin, dv = v->vmax - v->vmin;
  int nu = 1, nv = 1;
  if (n->sampling_method == GLU_DOMAIN_DISTANCE) {
    double su = du * nurbs_abs((double)n->u_step);
    double sv = dv * nurbs_abs((double)n->v_step);
    if (su < 1.0) su = 1.0;
    if (sv < 1.0) sv = 1.0;
    if (su > 512.0) su = 512.0;
    if (sv > 512.0) sv = 512.0;
    *out_nu = (int)(su + 0.999999);
    *out_nv = (int)(sv + 0.999999);
    return 1;
  }
  if (n->sampling_method == GLU_PARAMETRIC_ERROR) {
    double tol = nurbs_abs((double)n->parametric_tolerance);
    if (tol < 1e-4) tol = 1e-4;
    double su = du / tol, sv = dv / tol;
    if (su < 1.0) su = 1.0;
    if (sv < 1.0) sv = 1.0;
    if (su > 512.0) su = 512.0;
    if (sv > 512.0) sv = 512.0;
    *out_nu = (int)(su + 0.999999);
    *out_nv = (int)(sv + 0.999999);
    return 1;
  }
  double tol = (double)n->sampling_tolerance;
  if (!(tol > 1e-6)) tol = 1.0;
  for (int iter = 0; iter < 10; ++iter) {
    int need_u = 0, need_v = 0;
    /* Check iso-lines in u. */
    for (int j = 0; j <= nv && !need_u; ++j) {
      const double vv = v->vmin + dv * ((double)j / nv);
      for (int i = 0; i < nu && !need_u; ++i) {
        const double u0 = v->umin + du * ((double)i / nu);
        const double u1 = v->umin + du * ((double)(i + 1) / nu);
        const double um = 0.5 * (u0 + u1);
        double p0[3], p1[3], pm[3];
        nurbs_surface_eval_geometry(v, u0, vv, p0, NULL, NULL);
        nurbs_surface_eval_geometry(v, u1, vv, p1, NULL, NULL);
        nurbs_surface_eval_geometry(v, um, vv, pm, NULL, NULL);
        double x0, y0, x1, y1, xm, ym;
        if (!nurbs_project_pixels(model, proj, viewport, p0, 1.0, &x0, &y0) ||
            !nurbs_project_pixels(model, proj, viewport, p1, 1.0, &x1, &y1) ||
            !nurbs_project_pixels(model, proj, viewport, pm, 1.0, &xm, &ym)) {
          need_u = 1;
          break;
        }
        if (nurbs_pixel_distance(x0, y0, x1, y1) > tol * 2.0 ||
            nurbs_pixel_distance(xm, ym, 0.5 * (x0 + x1), 0.5 * (y0 + y1)) > tol * 0.75) {
          need_u = 1;
          break;
        }
      }
    }
    for (int i = 0; i <= nu && !need_v; ++i) {
      const double uu = v->umin + du * ((double)i / nu);
      for (int j = 0; j < nv && !need_v; ++j) {
        const double v0 = v->vmin + dv * ((double)j / nv);
        const double v1 = v->vmin + dv * ((double)(j + 1) / nv);
        const double vm = 0.5 * (v0 + v1);
        double p0[3], p1[3], pm[3];
        nurbs_surface_eval_geometry(v, uu, v0, p0, NULL, NULL);
        nurbs_surface_eval_geometry(v, uu, v1, p1, NULL, NULL);
        nurbs_surface_eval_geometry(v, uu, vm, pm, NULL, NULL);
        double x0, y0, x1, y1, xm, ym;
        if (!nurbs_project_pixels(model, proj, viewport, p0, 1.0, &x0, &y0) ||
            !nurbs_project_pixels(model, proj, viewport, p1, 1.0, &x1, &y1) ||
            !nurbs_project_pixels(model, proj, viewport, pm, 1.0, &xm, &ym)) {
          need_v = 1;
          break;
        }
        if (nurbs_pixel_distance(x0, y0, x1, y1) > tol * 2.0 ||
            nurbs_pixel_distance(xm, ym, 0.5 * (x0 + x1), 0.5 * (y0 + y1)) > tol * 0.75) {
          need_v = 1;
          break;
        }
      }
    }
    /* Check cell centers for diagonal curvature. */
    for (int j = 0; j < nv && !need_u && !need_v; ++j) {
      const double v0 = v->vmin + dv * ((double)j / nv);
      const double v1 = v->vmin + dv * ((double)(j + 1) / nv);
      for (int i = 0; i < nu && !need_u && !need_v; ++i) {
        const double u0 = v->umin + du * ((double)i / nu);
        const double u1 = v->umin + du * ((double)(i + 1) / nu);
        double p00[3], p10[3], p11[3], p01[3], pc[3];
        nurbs_surface_eval_geometry(v, u0, v0, p00, NULL, NULL);
        nurbs_surface_eval_geometry(v, u1, v0, p10, NULL, NULL);
        nurbs_surface_eval_geometry(v, u1, v1, p11, NULL, NULL);
        nurbs_surface_eval_geometry(v, u0, v1, p01, NULL, NULL);
        nurbs_surface_eval_geometry(v, 0.5 * (u0 + u1), 0.5 * (v0 + v1), pc, NULL, NULL);
        double x00, y00, x10, y10, x11, y11, x01, y01, xc, yc;
        if (!nurbs_project_pixels(model, proj, viewport, p00, 1.0, &x00, &y00) ||
            !nurbs_project_pixels(model, proj, viewport, p10, 1.0, &x10, &y10) ||
            !nurbs_project_pixels(model, proj, viewport, p11, 1.0, &x11, &y11) ||
            !nurbs_project_pixels(model, proj, viewport, p01, 1.0, &x01, &y01) ||
            !nurbs_project_pixels(model, proj, viewport, pc, 1.0, &xc, &yc)) {
          need_u = 1;
          break;
        }
        const double ax = 0.25 * (x00 + x10 + x11 + x01), ay = 0.25 * (y00 + y10 + y11 + y01);
        if (nurbs_pixel_distance(xc, yc, ax, ay) > tol * 0.75) need_u = 1;
      }
    }
    if (!need_u && !need_v) break;
    if (need_u && nu < 256) nu *= 2;
    if (need_v && nv < 256) nv *= 2;
    if ((need_u && nu >= 256) || (need_v && nv >= 256)) {
      if (nu >= 256) need_u = 0;
      if (nv >= 256) need_v = 0;
      if (!need_u && !need_v) break;
    }
  }
  *out_nu = nu;
  *out_nv = nv;
  return 1;
}

/* Collector for the internal tessellator used by trimmed surfaces. */
typedef struct NurbsTessPrim {
  GLenum mode;
  int start;
  int count;
} NurbsTessPrim;

typedef struct NurbsTessCollector {
  GLUnurbs *nobj;
  const TcosNurbsSurface *vertex, *nm, *cm, *tm;
  TcosUv *verts;
  int vcount, vcap;
  NurbsTessPrim *prims;
  int pcount, pcap;
  int cur_start;
  GLenum cur_mode;
  void **owned;
  int owned_count, owned_cap;
} NurbsTessCollector;

static int nurbs_collector_own(NurbsTessCollector *c, void *p) {
  if (!nurbs_grow((void **)&c->owned, &c->owned_cap, c->owned_count + 1, sizeof(void *))) return 0;
  c->owned[c->owned_count++] = p;
  return 1;
}

static void CALLBACK nurbs_tess_begin_data_cb(GLenum mode, void *data) {
  NurbsTessCollector *c = (NurbsTessCollector *)data;
  c->cur_start = c->vcount;
  c->cur_mode = mode;
}

static void CALLBACK nurbs_tess_vertex_data_cb(void *vertex, void *data) {
  NurbsTessCollector *c = (NurbsTessCollector *)data;
  const TcosUv *p = (const TcosUv *)vertex;
  if (!nurbs_grow((void **)&c->verts, &c->vcap, c->vcount + 1, sizeof(TcosUv))) return;
  c->verts[c->vcount++] = *p;
}

static void CALLBACK nurbs_tess_end_cb(void *data) {
  NurbsTessCollector *c = (NurbsTessCollector *)data;
  if (!nurbs_grow((void **)&c->prims, &c->pcap, c->pcount + 1, sizeof(NurbsTessPrim))) return;
  c->prims[c->pcount].mode = c->cur_mode;
  c->prims[c->pcount].start = c->cur_start;
  c->prims[c->pcount].count = c->vcount - c->cur_start;
  c->pcount++;
}
static void CALLBACK nurbs_tess_combine_cb(GLdouble coords[3], void *data[4], GLfloat weight[4], void **out,
                                           void *user) {
  (void)data;
  (void)weight;
  NurbsTessCollector *c = (NurbsTessCollector *)user;
  TcosUv *p = (TcosUv *)nurbs_alloc(sizeof(TcosUv));
  if (p) {
    p->u = coords[0];
    p->v = coords[1];
    if (!nurbs_collector_own(c, p)) {
      nurbs_free(p);
      p = NULL;
    }
  }
  *out = p;
}

static void nurbs_render_trimmed(GLUnurbs *n, const TcosNurbsSurface *v, const TcosNurbsSurface *nm,
                                 const TcosNurbsSurface *cm, const TcosNurbsSurface *tm) {
  GLUtesselator *tess = gluNewTess();
  if (!tess) return;
  NurbsTessCollector col;
  memset(&col, 0, sizeof(col));
  col.nobj = n;
  col.vertex = v;
  col.nm = nm;
  col.cm = cm;
  col.tm = tm;

  gluTessProperty(tess, GLU_TESS_WINDING_RULE, GLU_TESS_WINDING_NONZERO);
  gluTessProperty(tess, GLU_TESS_BOUNDARY_ONLY, n->display_mode == GLU_OUTLINE_PATCH ? 1.0 : 0.0);
  gluTessCallback(tess, GLU_TESS_BEGIN_DATA, (void (CALLBACK *)(void))nurbs_tess_begin_data_cb);
  gluTessCallback(tess, GLU_TESS_VERTEX_DATA, (void (CALLBACK *)(void))nurbs_tess_vertex_data_cb);
  gluTessCallback(tess, GLU_TESS_END_DATA, (void (CALLBACK *)(void))nurbs_tess_end_cb);
  gluTessCallback(tess, GLU_TESS_COMBINE_DATA, (void (CALLBACK *)(void))nurbs_tess_combine_cb);

  gluTessBeginPolygon(tess, &col);
  for (int li = 0; li < n->trim_count; ++li) {
    const TcosTrimLoop *loop = &n->trims[li];
    gluTessBeginContour(tess);
    for (int i = 0; i < loop->count; ++i) {
      GLdouble coords[3] = {loop->p[i].u, loop->p[i].v, 0.0};
      /* The tessellator only holds the pointer until EndPolygon; store the
       * coordinate pair in the loop's own memory (const cast avoided by
       * copying into a temporary array of points). */
      TcosUv *pt = (TcosUv *)nurbs_alloc(sizeof(TcosUv));
      if (!pt) break;
      *pt = loop->p[i];
      if (!nurbs_collector_own(&col, pt)) {
        nurbs_free(pt);
        break;
      }
      gluTessVertex(tess, coords, pt);
    }
    gluTessEndContour(tess);
  }
  gluTessEndPolygon(tess);
  gluDeleteTess(tess);

  if (n->display_mode == GLU_OUTLINE_PATCH) {
    for (int pi = 0; pi < col.pcount; ++pi) {
      const NurbsTessPrim *prim = &col.prims[pi];
      if (prim->count < 2) continue;
      nurbs_emit_begin(n, GL_LINE_LOOP);
      for (int k = 0; k < prim->count; ++k) {
        const TcosUv *p = &col.verts[prim->start + k];
        nurbs_surface_vertex_emission(n, v, nm, cm, tm, p->u, p->v);
      }
      nurbs_emit_end(n);
    }
  } else if (n->display_mode == GLU_OUTLINE_POLYGON) {
    for (int pi = 0; pi < col.pcount; ++pi) {
      const NurbsTessPrim *prim = &col.prims[pi];
      if (prim->mode != GL_TRIANGLES) continue;
      for (int k = 0; k + 2 < prim->count; k += 3) {
        nurbs_emit_begin(n, GL_LINE_LOOP);
        for (int q = 0; q < 3; ++q) {
          const TcosUv *p = &col.verts[prim->start + k + q];
          nurbs_surface_vertex_emission(n, v, nm, cm, tm, p->u, p->v);
        }
        nurbs_emit_end(n);
      }
    }
  } else {
    int any = 0;
    for (int pi = 0; pi < col.pcount; ++pi)
      if (col.prims[pi].mode == GL_TRIANGLES && col.prims[pi].count >= 3) any = 1;
    if (any) {
      nurbs_emit_begin(n, GL_TRIANGLES);
      for (int pi = 0; pi < col.pcount; ++pi) {
        const NurbsTessPrim *prim = &col.prims[pi];
        if (prim->mode != GL_TRIANGLES) continue;
        for (int k = 0; k + 2 < prim->count; k += 3) {
          const TcosUv *a = &col.verts[prim->start + k];
          const TcosUv *b = &col.verts[prim->start + k + 1];
          const TcosUv *c = &col.verts[prim->start + k + 2];
          const double area = (b->u - a->u) * (c->v - a->v) - (c->u - a->u) * (b->v - a->v);
          if (area >= 0.0) {
            nurbs_surface_vertex_emission(n, v, nm, cm, tm, a->u, a->v);
            nurbs_surface_vertex_emission(n, v, nm, cm, tm, b->u, b->v);
            nurbs_surface_vertex_emission(n, v, nm, cm, tm, c->u, c->v);
          } else {
            nurbs_surface_vertex_emission(n, v, nm, cm, tm, a->u, a->v);
            nurbs_surface_vertex_emission(n, v, nm, cm, tm, c->u, c->v);
            nurbs_surface_vertex_emission(n, v, nm, cm, tm, b->u, b->v);
          }
        }
      }
      nurbs_emit_end(n);
    }
  }
  for (int i = 0; i < col.owned_count; ++i) nurbs_free(col.owned[i]);
  nurbs_free(col.owned);
  nurbs_free(col.verts);
  nurbs_free(col.prims);
}

static void tcos_nurbs_render_surface_block(GLUnurbs *n) {
  const TcosNurbsSurface *vertex = NULL, *normal = NULL, *color = NULL, *tex = NULL;
  for (int i = 0; i < n->surface_count; ++i) {
    switch (n->surfaces[i].kind) {
      case NURBS_KIND_VERTEX: vertex = &n->surfaces[i]; break;
      case NURBS_KIND_NORMAL: normal = &n->surfaces[i]; break;
      case NURBS_KIND_COLOR: color = &n->surfaces[i]; break;
      case NURBS_KIND_TEXTURE: tex = &n->surfaces[i]; break;
      default: break;
    }
  }
  GLfloat model[16], proj[16];
  GLint viewport[4];
  nurbs_get_matrices(n, model, proj, viewport);
  if (!vertex) {
    if (n->surface_count == 0) return;
    if (n->display_mode == GLU_OUTLINE_PATCH) {
      nurbs_emit_begin(n, GL_LINE_LOOP);
      nurbs_emit_end(n);
    } else {
      nurbs_emit_begin(n, n->display_mode == GLU_OUTLINE_POLYGON ? GL_LINE_LOOP : GL_TRIANGLES);
      nurbs_emit_end(n);
    }
    return;
  }
  if (n->culling && nurbs_cull_surface_control_points(vertex, model, proj)) return;

  if (n->display_mode == GLU_OUTLINE_PATCH && n->trim_count > 0) {
    for (int li = 0; li < n->trim_count; ++li) {
      const TcosTrimLoop *loop = &n->trims[li];
      if (loop->count < 2) continue;
      nurbs_emit_begin(n, GL_LINE_LOOP);
      for (int i = 0; i < loop->count; ++i)
        nurbs_surface_vertex_emission(n, vertex, normal, color, tex, loop->p[i].u, loop->p[i].v);
      nurbs_emit_end(n);
    }
    return;
  }
  if (n->display_mode == GLU_OUTLINE_PATCH) {
    int nu = 1, nv = 1;
    nurbs_surface_grid_steps(n, vertex, model, proj, viewport, &nu, &nv);
    const double du = vertex->umax - vertex->umin, dv = vertex->vmax - vertex->vmin;
    /* Four boundary loops. */
    nurbs_emit_begin(n, GL_LINE_LOOP);
    for (int i = 0; i < nu; ++i)
      nurbs_surface_vertex_emission(n, vertex, normal, color, tex, vertex->umin + du * ((double)i / nu), vertex->vmin);
    for (int j = 0; j < nv; ++j)
      nurbs_surface_vertex_emission(n, vertex, normal, color, tex, vertex->umax, vertex->vmin + dv * ((double)j / nv));
    for (int i = nu; i >= 1; --i)
      nurbs_surface_vertex_emission(n, vertex, normal, color, tex, vertex->umin + du * ((double)i / nu), vertex->vmax);
    for (int j = nv; j >= 1; --j)
      nurbs_surface_vertex_emission(n, vertex, normal, color, tex, vertex->umin, vertex->vmin + dv * ((double)j / nv));
    nurbs_emit_end(n);
    return;
  }

  if (n->trim_count > 0) {
    nurbs_render_trimmed(n, vertex, normal, color, tex);
    return;
  }

  int nu = 1, nv = 1;
  nurbs_surface_grid_steps(n, vertex, model, proj, viewport, &nu, &nv);
  const double du = vertex->umax - vertex->umin, dv = vertex->vmax - vertex->vmin;
  if (n->display_mode == GLU_OUTLINE_POLYGON) {
    for (int j = 0; j < nv; ++j) {
      const double v0 = vertex->vmin + dv * ((double)j / nv);
      const double v1 = vertex->vmin + dv * ((double)(j + 1) / nv);
      for (int i = 0; i < nu; ++i) {
        const double u0 = vertex->umin + du * ((double)i / nu);
        const double u1 = vertex->umin + du * ((double)(i + 1) / nu);
        nurbs_emit_begin(n, GL_LINE_LOOP);
        nurbs_surface_vertex_emission(n, vertex, normal, color, tex, u0, v0);
        nurbs_surface_vertex_emission(n, vertex, normal, color, tex, u1, v0);
        nurbs_surface_vertex_emission(n, vertex, normal, color, tex, u1, v1);
        nurbs_surface_vertex_emission(n, vertex, normal, color, tex, u0, v1);
        nurbs_emit_end(n);
      }
    }
    return;
  }
  nurbs_emit_begin(n, GL_TRIANGLES);
  for (int j = 0; j < nv; ++j) {
    const double v0 = vertex->vmin + dv * ((double)j / nv);
    const double v1 = vertex->vmin + dv * ((double)(j + 1) / nv);
    for (int i = 0; i < nu; ++i) {
      const double u0 = vertex->umin + du * ((double)i / nu);
      const double u1 = vertex->umin + du * ((double)(i + 1) / nu);
      /* Counter-clockwise from the side of S_u x S_v. */
      nurbs_surface_vertex_emission(n, vertex, normal, color, tex, u0, v0);
      nurbs_surface_vertex_emission(n, vertex, normal, color, tex, u1, v0);
      nurbs_surface_vertex_emission(n, vertex, normal, color, tex, u1, v1);
      nurbs_surface_vertex_emission(n, vertex, normal, color, tex, u0, v0);
      nurbs_surface_vertex_emission(n, vertex, normal, color, tex, u1, v1);
      nurbs_surface_vertex_emission(n, vertex, normal, color, tex, u0, v1);
    }
  }
  nurbs_emit_end(n);
}
