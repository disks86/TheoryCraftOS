/* Polygon tessellation for glu32.dll (included by glu32.c).
 *
 * The input contours are cut at every segment intersection, the planar
 * arrangement is used to find the boundary of the region selected by the
 * winding rule, and the boundary loops are triangulated with the holes
 * bridged into their outer loops (ear clipping). Boundary-only output emits
 * the same loops as GL_LINE_LOOP. Combine callbacks create the vertices at
 * intersections, and edge flags mark the edges that lie on the boundary. */

#ifndef GLU_TESS_MAX_COORD
#define GLU_TESS_MAX_COORD 1.0e150
#endif

typedef void (CALLBACK *TcosTessBeginProc)(GLenum);
typedef void (CALLBACK *TcosTessEdgeFlagProc)(GLboolean);
typedef void (CALLBACK *TcosTessVertexProc)(void *);
typedef void (CALLBACK *TcosTessEndProc)(void);
typedef void (CALLBACK *TcosTessErrorProc)(GLenum);
typedef void (CALLBACK *TcosTessCombineProc)(GLdouble[3], void *[4], GLfloat[4], void **);
typedef void (CALLBACK *TcosTessBeginDataProc)(GLenum, void *);
typedef void (CALLBACK *TcosTessEdgeFlagDataProc)(GLboolean, void *);
typedef void (CALLBACK *TcosTessVertexDataProc)(void *, void *);
typedef void (CALLBACK *TcosTessEndDataProc)(void *);
typedef void (CALLBACK *TcosTessErrorDataProc)(GLenum, void *);
typedef void (CALLBACK *TcosTessCombineDataProc)(GLdouble[3], void *[4], GLfloat[4], void **, void *);

typedef struct TcosTessVertex {
  GLdouble p[3];
  GLdouble x, y;      /* (projected coordinates) */
  void *data;
} TcosTessVertex;

typedef struct TcosTessContour {
  int *v;
  int count;
  int cap;
} TcosTessContour;

struct GLUtesselator {
  /* properties */
  GLenum winding_rule;
  GLboolean boundary_only;
  GLdouble tolerance;
  GLdouble normal[3];
  int normal_set;
  /* callbacks */
  TcosTessBeginProc begin;
  TcosTessBeginDataProc begin_data;
  TcosTessEdgeFlagProc edge_flag;
  TcosTessEdgeFlagDataProc edge_flag_data;
  TcosTessVertexProc vertex;
  TcosTessVertexDataProc vertex_data;
  TcosTessEndProc end;
  TcosTessEndDataProc end_data;
  TcosTessErrorProc error;
  TcosTessErrorDataProc error_data;
  TcosTessCombineProc combine;
  TcosTessCombineDataProc combine_data;
  /* polygon being built */
  int polygon_started;
  int contour_started;
  int legacy;
  void *polygon_data;
  TcosTessContour *contours;
  int contour_count;
  int contour_cap;
  TcosTessVertex *verts;
  int vert_count;
  int vert_cap;
};

static void *tess_alloc(SIZE_T size) {
  return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size ? size : 1);
}

static void tess_free(void *p) {
  if (p) HeapFree(GetProcessHeap(), 0, p);
}

static int tess_grow(void **ptr, int *cap, int need, SIZE_T element) {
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

static void tess_error(GLUtesselator *t, GLenum error) {
  if (!t) return;
  if (t->error_data)
    t->error_data(error, t->polygon_data);
  else if (t->error)
    t->error(error);
}

static double tess_abs(double v) { return v < 0.0 ? -v : v; }

static void tess_clear_input(GLUtesselator *t) {
  for (int i = 0; i < t->contour_count; ++i) tess_free(t->contours[i].v);
  t->contour_count = 0;
  t->vert_count = 0;
  t->contour_started = 0;
}

static void tess_free_input(GLUtesselator *t) {
  tess_clear_input(t);
  tess_free(t->contours);
  tess_free(t->verts);
  t->contours = NULL;
  t->verts = NULL;
  t->contour_cap = 0;
  t->vert_cap = 0;
}

EXPORT GLUtesselator *WINAPI gluNewTess(void) {
  GLUtesselator *t = (GLUtesselator *)tess_alloc(sizeof(*t));
  if (!t) return NULL;
  t->winding_rule = GLU_TESS_WINDING_ODD;
  t->boundary_only = GL_FALSE;
  t->tolerance = 0.0;
  return t;
}

EXPORT void WINAPI gluDeleteTess(GLUtesselator *t) {
  if (!t) return;
  tess_free_input(t);
  tess_free(t);
}

EXPORT void WINAPI gluTessProperty(GLUtesselator *t, GLenum which, GLdouble value) {
  if (!t) return;
  switch (which) {
    case GLU_TESS_WINDING_RULE:
      if (value != GLU_TESS_WINDING_ODD && value != GLU_TESS_WINDING_NONZERO && value != GLU_TESS_WINDING_POSITIVE &&
          value != GLU_TESS_WINDING_NEGATIVE && value != GLU_TESS_WINDING_ABS_GEQ_TWO) {
        tess_error(t, GLU_INVALID_VALUE);
        return;
      }
      t->winding_rule = (GLenum)value;
      return;
    case GLU_TESS_BOUNDARY_ONLY:
      t->boundary_only = value != 0.0 ? GL_TRUE : GL_FALSE;
      return;
    case GLU_TESS_TOLERANCE:
      if (value < 0.0 || value > 1.0) {
        tess_error(t, GLU_INVALID_VALUE);
        return;
      }
      t->tolerance = value;
      return;
    default:
      tess_error(t, GLU_INVALID_ENUM);
      return;
  }
}

EXPORT void WINAPI gluGetTessProperty(GLUtesselator *t, GLenum which, GLdouble *value) {
  if (!t || !value) return;
  switch (which) {
    case GLU_TESS_WINDING_RULE: *value = (GLdouble)t->winding_rule; return;
    case GLU_TESS_BOUNDARY_ONLY: *value = t->boundary_only ? 1.0 : 0.0; return;
    case GLU_TESS_TOLERANCE: *value = t->tolerance; return;
    default: tess_error(t, GLU_INVALID_ENUM); return;
  }
}

EXPORT void WINAPI gluTessNormal(GLUtesselator *t, GLdouble x, GLdouble y, GLdouble z) {
  if (!t) return;
  t->normal[0] = x;
  t->normal[1] = y;
  t->normal[2] = z;
  t->normal_set = (x != 0.0 || y != 0.0 || z != 0.0);
}

EXPORT void WINAPI gluTessCallback(GLUtesselator *t, GLenum which, void (CALLBACK *fn)(void)) {
  if (!t) return;
  switch (which) {
    case GLU_TESS_BEGIN: t->begin = (TcosTessBeginProc)fn; break;
    case GLU_TESS_BEGIN_DATA: t->begin_data = (TcosTessBeginDataProc)fn; break;
    case GLU_TESS_EDGE_FLAG: t->edge_flag = (TcosTessEdgeFlagProc)fn; break;
    case GLU_TESS_EDGE_FLAG_DATA: t->edge_flag_data = (TcosTessEdgeFlagDataProc)fn; break;
    case GLU_TESS_VERTEX: t->vertex = (TcosTessVertexProc)fn; break;
    case GLU_TESS_VERTEX_DATA: t->vertex_data = (TcosTessVertexDataProc)fn; break;
    case GLU_TESS_END: t->end = (TcosTessEndProc)fn; break;
    case GLU_TESS_END_DATA: t->end_data = (TcosTessEndDataProc)fn; break;
    case GLU_TESS_ERROR: t->error = (TcosTessErrorProc)fn; break;
    case GLU_TESS_ERROR_DATA: t->error_data = (TcosTessErrorDataProc)fn; break;
    case GLU_TESS_COMBINE: t->combine = (TcosTessCombineProc)fn; break;
    case GLU_TESS_COMBINE_DATA: t->combine_data = (TcosTessCombineDataProc)fn; break;
    default: tess_error(t, GLU_INVALID_ENUM); break;
  }
}

EXPORT void WINAPI gluTessBeginPolygon(GLUtesselator *t, void *polygon_data) {
  if (!t) return;
  if (t->polygon_started) {
    tess_error(t, GLU_TESS_ERROR3);
    return;
  }
  tess_clear_input(t);
  t->polygon_started = 1;
  t->contour_started = 0;
  t->polygon_data = polygon_data;
  t->legacy = 0;
}

static int tess_begin_contour_internal(GLUtesselator *t) {
  if (!tess_grow((void **)&t->contours, &t->contour_cap, t->contour_count + 1, sizeof(TcosTessContour))) return 0;
  TcosTessContour *c = &t->contours[t->contour_count++];
  memset(c, 0, sizeof(*c));
  t->contour_started = 1;
  return 1;
}

EXPORT void WINAPI gluTessBeginContour(GLUtesselator *t) {
  if (!t) return;
  if (!t->polygon_started) {
    tess_error(t, GLU_TESS_ERROR1);
    return;
  }
  if (t->contour_started) {
    tess_error(t, GLU_TESS_ERROR4);
    return;
  }
  if (!tess_begin_contour_internal(t)) tess_error(t, GLU_OUT_OF_MEMORY);
}

EXPORT void WINAPI gluTessEndContour(GLUtesselator *t) {
  if (!t || !t->contour_started) return;
  t->contour_started = 0;
}

EXPORT void WINAPI gluTessVertex(GLUtesselator *t, GLdouble coords[3], void *data) {
  if (!t) return;
  if (!t->contour_started) {
    if (t->legacy && t->polygon_started) {
      if (!tess_begin_contour_internal(t)) {
        tess_error(t, GLU_OUT_OF_MEMORY);
        return;
      }
    } else {
      tess_error(t, GLU_TESS_ERROR2);
      return;
    }
  }
  if (!coords) return;
  const GLdouble x = coords[0], y = coords[1], z = coords[2];
  if (!(x >= -GLU_TESS_MAX_COORD && x <= GLU_TESS_MAX_COORD) || !(y >= -GLU_TESS_MAX_COORD && y <= GLU_TESS_MAX_COORD) ||
      !(z >= -GLU_TESS_MAX_COORD && z <= GLU_TESS_MAX_COORD)) {
    tess_error(t, GLU_TESS_COORD_TOO_LARGE);
    return;
  }
  if (!tess_grow((void **)&t->verts, &t->vert_cap, t->vert_count + 1, sizeof(TcosTessVertex))) {
    tess_error(t, GLU_OUT_OF_MEMORY);
    return;
  }
  const int vi = t->vert_count++;
  TcosTessVertex *v = &t->verts[vi];
  v->p[0] = x;
  v->p[1] = y;
  v->p[2] = z;
  v->data = data;
  TcosTessContour *c = &t->contours[t->contour_count - 1];
  if (!tess_grow((void **)&c->v, &c->cap, c->count + 1, sizeof(int))) {
    tess_error(t, GLU_OUT_OF_MEMORY);
    t->vert_count--;
    return;
  }
  c->v[c->count++] = vi;
}

/* ---- Legacy GLU 1.0 polygon interface. */
EXPORT void WINAPI gluBeginPolygon(GLUtesselator *t) {
  if (!t) return;
  gluTessBeginPolygon(t, NULL);
  t->legacy = 1;
}

EXPORT void WINAPI gluNextContour(GLUtesselator *t, GLenum type) {
  (void)type;
  if (!t) return;
  if (!t->polygon_started) {
    tess_error(t, GLU_TESS_ERROR1);
    return;
  }
  if (t->contour_started) {
    TcosTessContour *c = &t->contours[t->contour_count - 1];
    if (c->count == 0) return;
  }
  if (!tess_begin_contour_internal(t)) tess_error(t, GLU_OUT_OF_MEMORY);
}

EXPORT void WINAPI gluEndPolygon(GLUtesselator *t) {
  if (!t) return;
  gluTessEndPolygon(t);
}

/* ---- Tessellation core. */

typedef struct TessWork {
  GLUtesselator *t;
  double origin[3];
  double axis_u[3], axis_v[3], normal[3];
  int nverts;
  int vert_cap;
  double scale;
  double eps;
  double merge_eps;
  double ox, oy;      /* (projection origin in projected space is 0) */
} TessWork;

typedef struct TessEdge {
  int a, b;
} TessEdge;

typedef struct TessSplit {
  double t;
  int vertex;
} TessSplit;

typedef struct TessSplits {
  TessSplit *p;
  int count, cap;
} TessSplits;

typedef struct TessSubEdge {
  int a, b;
  unsigned long long key;
} TessSubEdge;

typedef struct TessLoop {
  int *v;
  int count, cap;
  double area;
} TessLoop;

typedef struct TessLoopList {
  TessLoop *p;
  int count, cap;
} TessLoopList;

typedef struct TessBoundary {
  int *a;
  int *b;
  int count, cap, cap_b;
  unsigned long long *keys;      /* (undirected pairs, sorted) */
  int key_count;
} TessBoundary;

typedef struct TessTri {
  int v[3];
} TessTri;

typedef struct TessTriList {
  TessTri *p;
  int count, cap;
} TessTriList;

static void tess_work_project(const TessWork *w, const GLdouble p[3], double *x, double *y) {
  const double dx = p[0] - w->origin[0], dy = p[1] - w->origin[1], dz = p[2] - w->origin[2];
  *x = dx * w->axis_u[0] + dy * w->axis_u[1] + dz * w->axis_u[2];
  *y = dx * w->axis_v[0] + dy * w->axis_v[1] + dz * w->axis_v[2];
}

static int tess_work_grow_verts(TessWork *w, int need) {
  GLUtesselator *t = w->t;
  if (need <= t->vert_cap) {
    if (need > w->nverts) {
      /* (only new vertices are zeroed; keep the input data) */
      for (int i = w->nverts; i < need; ++i) memset(&t->verts[i], 0, sizeof(TcosTessVertex));
      w->nverts = need;
    }
    return 1;
  }
  int old = w->nverts;
  if (!tess_grow((void **)&t->verts, &t->vert_cap, need, sizeof(TcosTessVertex))) return 0;
  /* HeapReAlloc with HEAP_ZERO_MEMORY does not zero grown bytes on all implementations. */
  for (int i = old; i < need; ++i) memset(&t->verts[i], 0, sizeof(TcosTessVertex));
  w->nverts = need;
  return 1;
}

static int tess_find_vertex_near(const TessWork *w, double x, double y, double eps) {
  const TessWork *cw = w;
  GLUtesselator *t = cw->t;
  for (int i = 0; i < w->nverts; ++i) {
    if (tess_abs(t->verts[i].x - x) <= eps && tess_abs(t->verts[i].y - y) <= eps) return i;
  }
  return -1;
}

static double tess_cross2(double ax, double ay, double bx, double by) { return ax * by - ay * bx; }

static void tess_add_split(TessSplits *s, double t, int vertex) {
  if (t < 0.0) t = 0.0;
  if (t > 1.0) t = 1.0;
  if (s->count == s->cap) {
    int next = s->cap ? s->cap * 2 : 4;
    TessSplit *grown = (TessSplit *)(s->p
                                         ? HeapReAlloc(GetProcessHeap(), 0, s->p, (SIZE_T)next * sizeof(TessSplit))
                                         : HeapAlloc(GetProcessHeap(), 0, (SIZE_T)next * sizeof(TessSplit)));
    if (!grown) return;
    s->p = grown;
    s->cap = next;
  }
  s->p[s->count].t = t;
  s->p[s->count].vertex = vertex;
  s->count++;
}

static void tess_sort_splits(TessSplits *s) {
  for (int i = 1; i < s->count; ++i) {
    TessSplit key = s->p[i];
    int j = i - 1;
    while (j >= 0 && (s->p[j].t > key.t || (s->p[j].t == key.t && s->p[j].vertex > key.vertex))) {
      s->p[j + 1] = s->p[j];
      --j;
    }
    s->p[j + 1] = key;
  }
}

static void tess_dedup_splits(TessSplits *s, const TessWork *w, double eps) {
  if (s->count <= 1) return;
  tess_sort_splits(s);
  int out = 0;
  for (int i = 0; i < s->count; ++i) {
    if (out > 0) {
      TessSplit *prev = &s->p[out - 1];
      const TcosTessVertex *a = &w->t->verts[prev->vertex];
      const TcosTessVertex *b = &w->t->verts[s->p[i].vertex];
      if (prev->vertex == s->p[i].vertex ||
          (tess_abs(prev->t - s->p[i].t) <= 1e-12 && tess_abs(a->x - b->x) <= eps && tess_abs(a->y - b->y) <= eps))
        continue;
    }
    s->p[out++] = s->p[i];
  }
  s->count = out;
}

static int tess_subedge_cmp(const TessSubEdge *a, const TessSubEdge *b) {
  if (a->key < b->key) return -1;
  if (a->key > b->key) return 1;
  return 0;
}

static void tess_sort_subedges(TessSubEdge *arr, int left, int right) {
  while (left < right) {
    int i = left, j = right;
    TessSubEdge pivot = arr[left + (right - left) / 2];
    while (i <= j) {
      while (tess_subedge_cmp(&arr[i], &pivot) < 0) ++i;
      while (tess_subedge_cmp(&arr[j], &pivot) > 0) --j;
      if (i <= j) {
        TessSubEdge tmp = arr[i];
        arr[i] = arr[j];
        arr[j] = tmp;
        ++i;
        --j;
      }
    }
    if (right - i < j - left) {
      if (left < j) tess_sort_subedges(arr, left, j);
      left = i;
    } else {
      if (i < right) tess_sort_subedges(arr, i, right);
      right = j;
    }
  }
}

static unsigned long long tess_edge_key(int a, int b) {
  unsigned int lo = (unsigned int)(a < b ? a : b), hi = (unsigned int)(a < b ? b : a);
  return ((unsigned long long)lo << 32) | (unsigned long long)hi;
}

static int tess_key_search(const unsigned long long *keys, int count, unsigned long long key) {
  int lo = 0, hi = count - 1;
  while (lo <= hi) {
    int mid = lo + (hi - lo) / 2;
    if (keys[mid] == key) return mid;
    if (keys[mid] < key)
      lo = mid + 1;
    else
      hi = mid - 1;
  }
  return -1;
}

static int tess_winding_at(const TessWork *w, const TessEdge *edges, int edge_count, double px, double py) {
  const GLUtesselator *t = w->t;
  int wn = 0;
  for (int i = 0; i < edge_count; ++i) {
    const TcosTessVertex *a = &t->verts[edges[i].a];
    const TcosTessVertex *b = &t->verts[edges[i].b];
    const double ay = a->y, by = b->y;
    if (ay <= py) {
      if (by > py && tess_cross2(b->x - a->x, by - ay, px - a->x, py - ay) > 0.0) ++wn;
    } else {
      if (by <= py && tess_cross2(b->x - a->x, by - ay, px - a->x, py - ay) < 0.0) --wn;
    }
  }
  return wn;
}

static int tess_rule_inside(GLenum rule, int wn) {
  switch (rule) {
    case GLU_TESS_WINDING_NONZERO: return wn != 0;
    case GLU_TESS_WINDING_POSITIVE: return wn > 0;
    case GLU_TESS_WINDING_NEGATIVE: return wn < 0;
    case GLU_TESS_WINDING_ABS_GEQ_TWO: return wn >= 2 || wn <= -2;
    case GLU_TESS_WINDING_ODD:
    default: return (wn & 1) != 0;
  }
}

static int tess_point_in_loop(const TessWork *w, const int *v, int n, double px, double py) {
  const GLUtesselator *t = w->t;
  int inside = 0;
  const double eps = w->eps;
  for (int i = 0, j = n - 1; i < n; j = i++) {
    const TcosTessVertex *a = &t->verts[v[i]];
    const TcosTessVertex *b = &t->verts[v[j]];
    const int straddles = ((a->y > py) != (b->y > py));
    if (straddles) {
      const double x = a->x + (b->x - a->x) * (py - a->y) / (b->y - a->y);
      if (px < x - eps) inside = !inside;
    }
  }
  return inside;
}

static int tess_segments_intersect(const TessWork *w, double ax, double ay, double bx, double by, double cx, double cy,
                                   double dx, double dy, int ignore_shared) {
  const double eps = w->eps;
  const double rx = bx - ax, ry = by - ay, sx = dx - cx, sy = dy - cy;
  const double den = tess_cross2(rx, ry, sx, sy);
  const double lenr = tess_abs(rx) + tess_abs(ry), lens = tess_abs(sx) + tess_abs(sy);
  if (lenr <= eps || lens <= eps) return 0;
  if (tess_abs(den) > 1e-12 * lenr * lens) {
    const double t = tess_cross2(cx - ax, cy - ay, sx, sy) / den;
    const double u = tess_cross2(cx - ax, cy - ay, rx, ry) / den;
    const double tol = 1e-9;
    if (t < -tol || t > 1.0 + tol || u < -tol || u > 1.0 + tol) return 0;
    if (ignore_shared) {
      if (tess_abs(t) <= tol || tess_abs(t - 1.0) <= tol || tess_abs(u) <= tol || tess_abs(u - 1.0) <= tol) return 0;
    }
    return 1;
  }
  /* Collinear: check for overlap (including touching) when not ignoring shared endpoints. */
  if (tess_abs(tess_cross2(cx - ax, cy - ay, rx, ry)) > eps * lenr) return 0;
  if (tess_abs(tess_cross2(dx - ax, dy - ay, rx, ry)) > eps * lenr) return 0;
  const double rr = rx * rx + ry * ry;
  if (rr == 0.0) return 0;
  double t0 = ((cx - ax) * rx + (cy - ay) * ry) / rr;
  double t1 = ((dx - ax) * rx + (dy - ay) * ry) / rr;
  if (t0 > t1) {
    double tmp = t0;
    t0 = t1;
    t1 = tmp;
  }
  const double tol = 1e-9;
  if (t1 < -tol || t0 > 1.0 + tol) return 0;
  if (ignore_shared) {
    if (t1 <= tol || t0 >= 1.0 - tol) return 0;
  }
  return 1;
}

static int tess_loop_add_vertex(TessLoop *loop, int vertex) {
  if (!tess_grow((void **)&loop->v, &loop->cap, loop->count + 1, sizeof(int))) return 0;
  loop->v[loop->count++] = vertex;
  return 1;
}

static int tess_loop_list_add(TessLoopList *list, TessLoop *loop) {
  if (!tess_grow((void **)&list->p, &list->cap, list->count + 1, sizeof(TessLoop))) return 0;
  list->p[list->count++] = *loop;
  memset(loop, 0, sizeof(*loop));
  return 1;
}

static int tess_tri_list_add(TessTriList *list, int a, int b, int c) {
  if (!tess_grow((void **)&list->p, &list->cap, list->count + 1, sizeof(TessTri))) return 0;
  list->p[list->count].v[0] = a;
  list->p[list->count].v[1] = b;
  list->p[list->count].v[2] = c;
  list->count++;
  return 1;
}

static int tess_boundary_add(TessBoundary *boundary, int a, int b) {
  if (!tess_grow((void **)&boundary->a, &boundary->cap, boundary->count + 1, sizeof(int))) return 0;
  if (!tess_grow((void **)&boundary->b, &boundary->cap_b, boundary->count + 1, sizeof(int))) return 0;
  boundary->a[boundary->count] = a;
  boundary->b[boundary->count] = b;
  boundary->count++;
  return 1;
}

/* Add a new vertex made by the combine callback at the crossing of edges
 * (a0,a1) at t and (b0,b1) at u. */
static int tess_combine_vertex(TessWork *w, double px, double py, const GLdouble p3[3], int a0, int a1, double ta,
                               int b0, int b1, double ua) {
  GLUtesselator *t = w->t;
  if (!t->combine && !t->combine_data) {
    tess_error(t, GLU_TESS_NEED_COMBINE_CALLBACK);
    return -1;
  }
  if (!tess_work_grow_verts(w, w->nverts + 1)) {
    tess_error(t, GLU_OUT_OF_MEMORY);
    return -1;
  }
  const int vi = w->nverts - 1;
  TcosTessVertex *v = &t->verts[vi];
  v->p[0] = p3[0];
  v->p[1] = p3[1];
  v->p[2] = p3[2];
  v->x = px;
  v->y = py;
  GLdouble coords[3] = {p3[0], p3[1], p3[2]};
  void *data[4] = {t->verts[b1].data, t->verts[b0].data, t->verts[a1].data, t->verts[a0].data};
  GLfloat weight[4];
  weight[0] = (GLfloat)(0.5 * ua);
  weight[1] = (GLfloat)(0.5 * (1.0 - ua));
  weight[2] = (GLfloat)(0.5 * ta);
  weight[3] = (GLfloat)(0.5 * (1.0 - ta));
  void *out = NULL;
  if (t->combine_data)
    t->combine_data(coords, data, weight, &out, t->polygon_data);
  else
    t->combine(coords, data, weight, &out);
  v->data = out;
  return vi;
}

static int tess_make_intersection(TessWork *w, int a0, int a1, double ta, int b0, int b1, double ua) {
  GLUtesselator *t = w->t;
  const double tol = 1e-9;
  if (ta <= tol) return a0;
  if (ta >= 1.0 - tol) return a1;
  if (ua <= tol) return b0;
  if (ua >= 1.0 - tol) return b1;
  const TcosTessVertex *va = &t->verts[a0];
  const TcosTessVertex *vb = &t->verts[a1];
  GLdouble p3[3];
  for (int k = 0; k < 3; ++k) p3[k] = va->p[k] + ta * (vb->p[k] - va->p[k]);
  double x, y;
  tess_work_project(w, p3, &x, &y);
  int existing = tess_find_vertex_near(w, x, y, w->merge_eps);
  if (existing >= 0) return existing;
  return tess_combine_vertex(w, x, y, p3, a0, a1, ta, b0, b1, ua);
}

static void tess_intersect_pair(TessWork *w, const TessEdge *edges, TessSplits *splits, int i, int j, int *failed) {
  if (*failed) return;
  GLUtesselator *t = w->t;
  const TessEdge *e = &edges[i], *f = &edges[j];
  const TcosTessVertex *a = &t->verts[e->a], *b = &t->verts[e->b];
  const TcosTessVertex *c = &t->verts[f->a], *d = &t->verts[f->b];
  const double ax = a->x, ay = a->y, bx = b->x, by = b->y;
  const double cx = c->x, cy = c->y, dx = d->x, dy = d->y;
  const double rx = bx - ax, ry = by - ay, sx = dx - cx, sy = dy - cy;
  const double rr = rx * rx + ry * ry, ss = sx * sx + sy * sy;
  if (rr <= w->eps * w->eps || ss <= w->eps * w->eps) return;
  const double lenr = sqrt(rr), lens = sqrt(ss);
  const double den = tess_cross2(rx, ry, sx, sy);
  const double tol = 1e-9;
  if (tess_abs(den) > 1e-12 * lenr * lens) {
    const double tt = tess_cross2(cx - ax, cy - ay, sx, sy) / den;
    const double uu = tess_cross2(cx - ax, cy - ay, rx, ry) / den;
    if (tt < -tol || tt > 1.0 + tol || uu < -tol || uu > 1.0 + tol) return;
    double tpar = tt, upar = uu;
    if (tpar < 0.0) tpar = 0.0;
    if (tpar > 1.0) tpar = 1.0;
    if (upar < 0.0) upar = 0.0;
    if (upar > 1.0) upar = 1.0;
    const int vid = tess_make_intersection(w, e->a, e->b, tpar, f->a, f->b, upar);
    if (vid < 0) {
      *failed = 1;
      return;
    }
    tess_add_split(&splits[i], tpar, vid);
    tess_add_split(&splits[j], upar, vid);
    return;
  }
  /* Parallel: check collinearity. */
  if (tess_abs(tess_cross2(cx - ax, cy - ay, rx, ry)) > w->eps * lenr) return;
  if (tess_abs(tess_cross2(dx - ax, dy - ay, rx, ry)) > w->eps * lenr) return;
  const double tc = ((cx - ax) * rx + (cy - ay) * ry) / rr;
  const double td = ((dx - ax) * rx + (dy - ay) * ry) / rr;
  const double lo = tc < td ? tc : td, hi = tc > td ? tc : td;
  if (hi < -tol || lo > 1.0 + tol) return;
  /* Each endpoint of either edge that lies on the other edge splits it. */
  if (tc >= -tol && tc <= 1.0 + tol) {
    double p = tc < 0.0 ? 0.0 : (tc > 1.0 ? 1.0 : tc);
    tess_add_split(&splits[i], p, f->a);
    tess_add_split(&splits[j], 0.0, f->a);
  }
  if (td >= -tol && td <= 1.0 + tol) {
    double p = td < 0.0 ? 0.0 : (td > 1.0 ? 1.0 : td);
    tess_add_split(&splits[i], p, f->b);
    tess_add_split(&splits[j], 1.0, f->b);
  }
  const double ua = ((ax - cx) * sx + (ay - cy) * sy) / ss;
  const double ub = ((bx - cx) * sx + (by - cy) * sy) / ss;
  if (ua >= -tol && ua <= 1.0 + tol) {
    double p = ua < 0.0 ? 0.0 : (ua > 1.0 ? 1.0 : ua);
    tess_add_split(&splits[j], p, e->a);
    tess_add_split(&splits[i], 0.0, e->a);
  }
  if (ub >= -tol && ub <= 1.0 + tol) {
    double p = ub < 0.0 ? 0.0 : (ub > 1.0 ? 1.0 : ub);
    tess_add_split(&splits[j], p, e->b);
    tess_add_split(&splits[i], 1.0, e->b);
  }
}

static int tess_visible_bridge(const TessWork *w, const GLUtesselator *t, const int *poly, int pn, int from_hole,
                               int to_poly, const TessLoopList *loops, int first_unmerged) {
  const TcosTessVertex *h = &t->verts[from_hole];
  const TcosTessVertex *o = &t->verts[to_poly];
  const double hx = h->x, hy = h->y, ox = o->x, oy = o->y;
  /* The bridge must not cross an edge of the polygon built so far. */
  for (int i = 0; i < pn; ++i) {
    const int a = poly[i], b = poly[(i + 1) % pn];
    if (a == to_poly || b == to_poly) continue;
    if (tess_segments_intersect(w, hx, hy, ox, oy, t->verts[a].x, t->verts[a].y, t->verts[b].x, t->verts[b].y, 0))
      return 0;
  }
  /* Nor an edge of a hole that has not been bridged yet. */
  for (int li = first_unmerged; li < loops->count; ++li) {
    const TessLoop *loop = &loops->p[li];
    for (int i = 0; i < loop->count; ++i) {
      const int a = loop->v[i], b = loop->v[(i + 1) % loop->count];
      if (a == from_hole || b == from_hole) continue;
      if (tess_segments_intersect(w, hx, hy, ox, oy, t->verts[a].x, t->verts[a].y, t->verts[b].x, t->verts[b].y, 0))
        return 0;
    }
  }
  /* The midpoint must be inside the current polygon. */
  const double mx = 0.5 * (hx + ox), my = 0.5 * (hy + oy);
  return tess_point_in_loop(w, poly, pn, mx, my);
}

static int tess_insert_hole(TessWork *w, int **poly_ptr, int *pn_ptr, int *pcap_ptr, const TessLoop *hole,
                            int first_unmerged, const TessLoopList *loops) {
  GLUtesselator *t = w->t;
  int *poly = *poly_ptr;
  const int pn = *pn_ptr;
  if (hole->count < 3) return 1;
  int hpos = 0;
  for (int i = 1; i < hole->count; ++i) {
    if (t->verts[hole->v[i]].x > t->verts[hole->v[hpos]].x) hpos = i;
  }
  /* Find the closest visible pair; the rightmost hole vertex is tried first. */
  int best_h = hpos, best_p = -1;
  double best_d = 0.0;
  for (int hi = 0; hi < hole->count; ++hi) {
    int h = (hpos + hi) % hole->count;
    const int hv = hole->v[h];
    const TcosTessVertex *hp = &t->verts[hv];
    for (int pi = 0; pi < pn; ++pi) {
      const int pv = poly[pi];
      const TcosTessVertex *pp = &t->verts[pv];
      const double dx = hp->x - pp->x, dy = hp->y - pp->y;
      const double dist = dx * dx + dy * dy;
      if (best_p >= 0 && dist >= best_d) continue;
      if (hv == pv) continue;
      if (!tess_visible_bridge(w, t, poly, pn, hv, pv, loops, first_unmerged)) continue;
      best_h = h;
      best_p = pi;
      best_d = dist;
      if (dist == 0.0) break;
    }
  }
  if (best_p < 0) {
    /* Fallback: connect the rightmost hole vertex to the nearest outer vertex. */
    const int hv = hole->v[hpos];
    const TcosTessVertex *hp = &t->verts[hv];
    best_p = 0;
    double fallback = -1.0;
    for (int pi = 0; pi < pn; ++pi) {
      const TcosTessVertex *pp = &t->verts[poly[pi]];
      const double dx = hp->x - pp->x, dy = hp->y - pp->y;
      const double dist = dx * dx + dy * dy;
      if (fallback < 0.0 || dist < fallback) {
        fallback = dist;
        best_p = pi;
      }
    }
  }
  const int need = pn + hole->count + 2;
  if (!tess_grow((void **)poly_ptr, pcap_ptr, need, sizeof(int))) {
    poly = *poly_ptr;
    return 0;
  }
  poly = *poly_ptr;
  int *merged = (int *)tess_alloc((SIZE_T)need * sizeof(int));
  if (!merged) return 0;
  int out = 0;
  const int hv = hole->v[best_h];
  for (int i = 0; i <= best_p; ++i) merged[out++] = poly[i];
  for (int i = 0; i < hole->count; ++i) merged[out++] = hole->v[(best_h + i) % hole->count];
  merged[out++] = hv;
  merged[out++] = poly[best_p];
  for (int i = best_p + 1; i < pn; ++i) merged[out++] = poly[i];
  /* Copy back with room. */
  for (int i = 0; i < out; ++i) poly[i] = merged[i];
  tess_free(merged);
  *pn_ptr = out;
  poly = *poly_ptr;
  /* Drop consecutive duplicates created by coincident vertices. */
  int dst = 0;
  for (int i = 0; i < out; ++i) {
    if (dst > 0 && poly[i] == poly[dst - 1]) continue;
    poly[dst++] = poly[i];
  }
  if (dst > 1 && poly[0] == poly[dst - 1]) --dst;
  *pn_ptr = dst;
  return 1;
}

static int tess_point_in_triangle(const TessWork *w, int a, int b, int c, int q) {
  const GLUtesselator *t = w->t;
  const double ax = t->verts[a].x, ay = t->verts[a].y;
  const double bx = t->verts[b].x, by = t->verts[b].y;
  const double cx = t->verts[c].x, cy = t->verts[c].y;
  const double qx = t->verts[q].x, qy = t->verts[q].y;
  const double d1 = tess_cross2(bx - ax, by - ay, qx - ax, qy - ay);
  const double d2 = tess_cross2(cx - bx, cy - by, qx - bx, qy - by);
  const double d3 = tess_cross2(ax - cx, ay - cy, qx - cx, qy - cy);
  const double eps = w->eps * (tess_abs(bx - ax) + tess_abs(by - ay) + 1.0);
  return d1 >= -eps && d2 >= -eps && d3 >= -eps;
}

static int tess_same_point(const TessWork *w, int a, int b) {
  const GLUtesselator *t = w->t;
  return tess_abs(t->verts[a].x - t->verts[b].x) <= w->eps && tess_abs(t->verts[a].y - t->verts[b].y) <= w->eps;
}

static int tess_ear_clip_polygon(TessWork *w, int *poly, int pn, TessTriList *tris) {
  const GLUtesselator *t = w->t;
  int *work = (int *)tess_alloc((SIZE_T)(pn > 0 ? pn : 1) * sizeof(int));
  if (!work) return 0;
  int n = 0;
  for (int i = 0; i < pn; ++i) {
    if (n > 0 && tess_same_point(w, work[n - 1], poly[i])) continue;
    work[n++] = poly[i];
  }
  while (n > 1 && tess_same_point(w, work[0], work[n - 1])) --n;

  while (n > 3) {
    /* Remove duplicate and collinear vertices first. */
    int removed = 0;
    for (int i = 0; i < n && n > 3; ++i) {
      const int prev = work[(i + n - 1) % n], cur = work[i], next = work[(i + 1) % n];
      if (tess_same_point(w, prev, cur)) {
        for (int j = i; j < n - 1; ++j) work[j] = work[j + 1];
        --n;
        removed = 1;
        break;
      }
      const double ax = t->verts[prev].x, ay = t->verts[prev].y;
      const double bx = t->verts[cur].x, by = t->verts[cur].y;
      const double cx = t->verts[next].x, cy = t->verts[next].y;
      const double cr = tess_cross2(bx - ax, by - ay, cx - bx, cy - by);
      if (tess_abs(cr) <= w->eps * (tess_abs(cx - ax) + tess_abs(cy - ay) + 1.0)) {
        const double dot = (bx - ax) * (cx - bx) + (by - ay) * (cy - by);
        if (dot >= 0.0) {
          for (int j = i; j < n - 1; ++j) work[j] = work[j + 1];
          --n;
          removed = 1;
          break;
        }
      }
    }
    if (removed) continue;
    int ear = -1;
    for (int i = 0; i < n; ++i) {
      const int prev = work[(i + n - 1) % n], cur = work[i], next = work[(i + 1) % n];
      const double ax = t->verts[prev].x, ay = t->verts[prev].y;
      const double bx = t->verts[cur].x, by = t->verts[cur].y;
      const double cx = t->verts[next].x, cy = t->verts[next].y;
      const double cr = tess_cross2(bx - ax, by - ay, cx - bx, cy - by);
      if (cr <= 0.0) continue;
      int contains = 0;
      for (int j = 0; j < n; ++j) {
        const int q = work[j];
        if (q == prev || q == cur || q == next) continue;
        if (tess_same_point(w, q, prev) || tess_same_point(w, q, cur) || tess_same_point(w, q, next)) continue;
        if (tess_point_in_triangle(w, prev, cur, next, q)) {
          contains = 1;
          break;
        }
      }
      if (!contains) {
        ear = i;
        break;
      }
    }
    if (ear < 0) {
      /* Degenerate fallback: clip the first convex vertex, or the first vertex. */
      for (int i = 0; i < n; ++i) {
        const int prev = work[(i + n - 1) % n], cur = work[i], next = work[(i + 1) % n];
        const double cr = tess_cross2(t->verts[cur].x - t->verts[prev].x, t->verts[cur].y - t->verts[prev].y,
                                      t->verts[next].x - t->verts[cur].x, t->verts[next].y - t->verts[cur].y);
        if (cr > 0.0) {
          ear = i;
          break;
        }
      }
      if (ear < 0) ear = 0;
    }
    const int prev = work[(ear + n - 1) % n], cur = work[ear], next = work[(ear + 1) % n];
    if (!tess_tri_list_add(tris, prev, cur, next)) {
      tess_free(work);
      return 0;
    }
    for (int j = ear; j < n - 1; ++j) work[j] = work[j + 1];
    --n;
  }
  if (n == 3) {
    const double cr = tess_cross2(t->verts[work[1]].x - t->verts[work[0]].x, t->verts[work[1]].y - t->verts[work[0]].y,
                                  t->verts[work[2]].x - t->verts[work[1]].x, t->verts[work[2]].y - t->verts[work[1]].y);
    if (tess_abs(cr) > 1e-20 && !tess_same_point(w, work[0], work[1]) && !tess_same_point(w, work[1], work[2]) &&
        !tess_same_point(w, work[2], work[0])) {
      if (!tess_tri_list_add(tris, work[0], work[1], work[2])) {
        tess_free(work);
        return 0;
      }
    }
  }
  tess_free(work);
  return 1;
}

static void tess_emit_begin(GLUtesselator *t, GLenum mode) {
  if (t->begin_data)
    t->begin_data(mode, t->polygon_data);
  else if (t->begin)
    t->begin(mode);
}

static void tess_emit_end(GLUtesselator *t) {
  if (t->end_data)
    t->end_data(t->polygon_data);
  else if (t->end)
    t->end();
}

static void tess_emit_vertex(GLUtesselator *t, void *data) {
  if (t->vertex_data)
    t->vertex_data(data, t->polygon_data);
  else if (t->vertex)
    t->vertex(data);
}

static void tess_emit_edge_flag(GLUtesselator *t, GLboolean flag) {
  if (t->edge_flag_data)
    t->edge_flag_data(flag, t->polygon_data);
  else if (t->edge_flag)
    t->edge_flag(flag);
}

static void tess_run(GLUtesselator *t) {
  TessWork w;
  memset(&w, 0, sizeof(w));
  w.t = t;
  const int input_verts = t->vert_count;
  w.nverts = input_verts;
  w.vert_cap = t->vert_cap;

  /* Bound the input for tolerance scaling. */
  double minx = 0, maxx = 0, miny = 0, maxy = 0, minz = 0, maxz = 0;
  int have = 0;
  for (int i = 0; i < input_verts; ++i) {
    const double x = t->verts[i].p[0], y = t->verts[i].p[1], z = t->verts[i].p[2];
    if (!have) {
      minx = maxx = x;
      miny = maxy = y;
      minz = maxz = z;
      have = 1;
    } else {
      if (x < minx) minx = x;
      if (x > maxx) maxx = x;
      if (y < miny) miny = y;
      if (y > maxy) maxy = y;
      if (z < minz) minz = z;
      if (z > maxz) maxz = z;
    }
  }
  double scale = 1.0;
  if (have) {
    double dx = maxx - minx, dy = maxy - miny, dz = maxz - minz;
    scale = dx > dy ? dx : dy;
    if (dz > scale) scale = dz;
    if (!(scale > 0.0)) scale = 1.0;
  }
  w.scale = scale;
  w.eps = scale * 1e-9;
  if (w.eps < 1e-12) w.eps = 1e-12;
  w.merge_eps = scale * (t->tolerance > 0.0 ? t->tolerance : 1e-12);
  if (w.merge_eps < w.eps) w.merge_eps = w.eps;
  if (input_verts > 0) {
    w.origin[0] = t->verts[0].p[0];
    w.origin[1] = t->verts[0].p[1];
    w.origin[2] = t->verts[0].p[2];
  }

  /* Choose the projection plane and its orientation. */
  double n[3] = {0.0, 0.0, 0.0};
  if (t->normal_set) {
    n[0] = t->normal[0];
    n[1] = t->normal[1];
    n[2] = t->normal[2];
  } else {
    /* Newell's method over the first contour with enough vertices to define a normal. */
    for (int ci = 0; ci < t->contour_count && n[0] == 0.0 && n[1] == 0.0 && n[2] == 0.0; ++ci) {
      const TcosTessContour *c = &t->contours[ci];
      if (c->count < 3) continue;
      for (int i = 0; i < c->count; ++i) {
        const TcosTessVertex *a = &t->verts[c->v[i]];
        const TcosTessVertex *b = &t->verts[c->v[(i + 1) % c->count]];
        n[0] += (a->p[1] - b->p[1]) * (a->p[2] + b->p[2]);
        n[1] += (a->p[2] - b->p[2]) * (a->p[0] + b->p[0]);
        n[2] += (a->p[0] - b->p[0]) * (a->p[1] + b->p[1]);
      }
    }
  }
  double nlen = sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
  if (!(nlen > 0.0)) {
    n[0] = 0.0;
    n[1] = 0.0;
    n[2] = 1.0;
    nlen = 1.0;
  }
  n[0] /= nlen;
  n[1] /= nlen;
  n[2] /= nlen;
  double ref[3];
  if (tess_abs(n[0]) < tess_abs(n[1]) && tess_abs(n[0]) < tess_abs(n[2])) {
    ref[0] = 1.0;
    ref[1] = 0.0;
    ref[2] = 0.0;
  } else if (tess_abs(n[1]) < tess_abs(n[2])) {
    ref[0] = 0.0;
    ref[1] = 1.0;
    ref[2] = 0.0;
  } else {
    ref[0] = 0.0;
    ref[1] = 0.0;
    ref[2] = 1.0;
  }
  /* u = normalize(cross(ref, n)), v = cross(n, u) */
  double u[3] = {ref[1] * n[2] - ref[2] * n[1], ref[2] * n[0] - ref[0] * n[2], ref[0] * n[1] - ref[1] * n[0]};
  double ulen = sqrt(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
  if (ulen > 0.0) {
    u[0] /= ulen;
    u[1] /= ulen;
    u[2] /= ulen;
  }
  double v[3] = {n[1] * u[2] - n[2] * u[1], n[2] * u[0] - n[0] * u[2], n[0] * u[1] - n[1] * u[0]};
  for (int i = 0; i < 3; ++i) {
    w.normal[i] = n[i];
    w.axis_u[i] = u[i];
    w.axis_v[i] = v[i];
  }
  for (int i = 0; i < input_verts; ++i) tess_work_project(&w, t->verts[i].p, &t->verts[i].x, &t->verts[i].y);

  /* Merge coincident input vertices so shared points join the same edges. */
  int *remap = (int *)tess_alloc((SIZE_T)(input_verts > 0 ? input_verts : 1) * sizeof(int));
  if (!remap) {
    tess_error(t, GLU_OUT_OF_MEMORY);
    return;
  }
  for (int i = 0; i < input_verts; ++i) {
    remap[i] = i;
    for (int j = 0; j < i; ++j) {
      const double dx = t->verts[i].x - t->verts[j].x, dy = t->verts[i].y - t->verts[j].y;
      if (dx * dx + dy * dy <= w.merge_eps * w.merge_eps) {
        remap[i] = remap[j];
        break;
      }
    }
  }
  for (int ci = 0; ci < t->contour_count; ++ci) {
    TcosTessContour *c = &t->contours[ci];
    for (int i = 0; i < c->count; ++i) c->v[i] = remap[c->v[i]];
  }

  /* Build the directed original edges. */
  int edge_cap = 0, edge_count = 0;
  TessEdge *edges = NULL;
  for (int ci = 0; ci < t->contour_count; ++ci) {
    const TcosTessContour *c = &t->contours[ci];
    if (c->count < 2) continue;
    for (int i = 0; i < c->count; ++i) {
      int a = c->v[i], b = c->v[(i + 1) % c->count];
      if (a == b) continue;
      if (tess_abs(t->verts[a].x - t->verts[b].x) <= w.eps &&
          tess_abs(t->verts[a].y - t->verts[b].y) <= w.eps)
        continue;
      if (!tess_grow((void **)&edges, &edge_cap, edge_count + 1, sizeof(TessEdge))) {
        tess_error(t, GLU_OUT_OF_MEMORY);
        goto cleanup_early;
      }
      edges[edge_count].a = a;
      edges[edge_count].b = b;
      edge_count++;
    }
  }
  if (edge_count == 0) goto cleanup_early;

  TessSplits *splits = (TessSplits *)tess_alloc((SIZE_T)edge_count * sizeof(TessSplits));
  if (!splits) {
    tess_error(t, GLU_OUT_OF_MEMORY);
    goto cleanup_early;
  }
  for (int i = 0; i < edge_count; ++i) {
    tess_add_split(&splits[i], 0.0, edges[i].a);
    tess_add_split(&splits[i], 1.0, edges[i].b);
  }
  int failed = 0;
  for (int i = 0; i < edge_count && !failed; ++i) {
    for (int j = i + 1; j < edge_count && !failed; ++j) {
      tess_intersect_pair(&w, edges, splits, i, j, &failed);
      if (failed) break;
    }
  }
  if (failed) goto cleanup_splits;

  /* Split each original edge into subedges. */
  int sub_count = 0, sub_cap = 0;
  TessSubEdge *subs = NULL;
  for (int i = 0; i < edge_count; ++i) {
    tess_dedup_splits(&splits[i], &w, w.eps);
    for (int k = 0; k + 1 < splits[i].count; ++k) {
      const int a = splits[i].p[k].vertex, b = splits[i].p[k + 1].vertex;
      if (a == b) continue;
      const double dx = t->verts[a].x - t->verts[b].x, dy = t->verts[a].y - t->verts[b].y;
      if (dx * dx + dy * dy <= w.eps * w.eps) continue;
      if (!tess_grow((void **)&subs, &sub_cap, sub_count + 1, sizeof(TessSubEdge))) {
        tess_error(t, GLU_OUT_OF_MEMORY);
        goto cleanup_subs;
      }
      int lo = a < b ? a : b, hi = a < b ? b : a;
      subs[sub_count].a = lo;
      subs[sub_count].b = hi;
      subs[sub_count].key = tess_edge_key(lo, hi);
      sub_count++;
    }
  }
  if (sub_count > 1) tess_sort_subedges(subs, 0, sub_count - 1);
  int unique_sub_count = 0;
  for (int i = 0; i < sub_count; ++i) {
    if (unique_sub_count > 0 && subs[i].key == subs[unique_sub_count - 1].key) continue;
    subs[unique_sub_count++] = subs[i];
  }
  sub_count = unique_sub_count;

  /* Classify both sides of every subedge and keep the boundary edges,
   * oriented with the inside on their left. */
  TessBoundary boundary;
  memset(&boundary, 0, sizeof(boundary));
  for (int i = 0; i < sub_count; ++i) {
    const int a = subs[i].a, b = subs[i].b;
    const TcosTessVertex *va = &t->verts[a], *vb = &t->verts[b];
    const double mx = 0.5 * (va->x + vb->x), my = 0.5 * (va->y + vb->y);
    const double dx = vb->x - va->x, dy = vb->y - va->y;
    const double len = sqrt(dx * dx + dy * dy);
    if (!(len > 0.0)) continue;
    double offset = len * 1e-5;
    const double min_offset = scale * 1e-9;
    if (offset < min_offset) offset = min_offset;
    const double lx = -dy / len, ly = dx / len;
    const int wl = tess_winding_at(&w, edges, edge_count, mx + lx * offset, my + ly * offset);
    const int wr = tess_winding_at(&w, edges, edge_count, mx - lx * offset, my - ly * offset);
    const int il = tess_rule_inside(t->winding_rule, wl);
    const int ir = tess_rule_inside(t->winding_rule, wr);
    if (il == ir) continue;
    int from = il ? a : b, to = il ? b : a;
    if (!tess_boundary_add(&boundary, from, to)) {
      tess_error(t, GLU_OUT_OF_MEMORY);
      goto cleanup_boundary;
    }
  }
  if (boundary.count == 0) goto cleanup_boundary;

  /* Sort the undirected boundary keys for edge-flag tests. */
  boundary.keys = (unsigned long long *)tess_alloc((SIZE_T)boundary.count * sizeof(unsigned long long));
  if (!boundary.keys) {
    tess_error(t, GLU_OUT_OF_MEMORY);
    goto cleanup_boundary;
  }
  boundary.key_count = boundary.count;
  for (int i = 0; i < boundary.count; ++i) boundary.keys[i] = tess_edge_key(boundary.a[i], boundary.b[i]);
  {
    TessSubEdge *tmp = (TessSubEdge *)tess_alloc((SIZE_T)boundary.count * sizeof(TessSubEdge));
    if (!tmp) {
      tess_error(t, GLU_OUT_OF_MEMORY);
      goto cleanup_boundary;
    }
    for (int i = 0; i < boundary.count; ++i) {
      tmp[i].key = boundary.keys[i];
      tmp[i].a = tmp[i].b = 0;
    }
    if (boundary.count > 1) tess_sort_subedges(tmp, 0, boundary.count - 1);
    for (int i = 0; i < boundary.count; ++i) boundary.keys[i] = tmp[i].key;
    tess_free(tmp);
  }

  /* Build the outgoing adjacency for boundary chaining. */
  int *head = (int *)tess_alloc((SIZE_T)(w.nverts > 0 ? w.nverts : 1) * sizeof(int));
  int *next = (int *)tess_alloc((SIZE_T)boundary.count * sizeof(int));
  unsigned char *used = (unsigned char *)tess_alloc((SIZE_T)boundary.count);
  if (!head || !next || !used) {
    tess_free(head);
    tess_free(next);
    tess_free(used);
    tess_error(t, GLU_OUT_OF_MEMORY);
    goto cleanup_boundary;
  }
  for (int i = 0; i < w.nverts; ++i) head[i] = -1;
  for (int i = boundary.count - 1; i >= 0; --i) {
    next[i] = head[boundary.a[i]];
    head[boundary.a[i]] = i;
  }

  TessLoopList loops;
  memset(&loops, 0, sizeof(loops));
  for (int start = 0; start < boundary.count; ++start) {
    if (used[start]) continue;
    TessLoop loop;
    memset(&loop, 0, sizeof(loop));
    int e = start;
    const int start_vertex = boundary.a[start];
    int current = start_vertex;
    int guard = boundary.count + 2;
    while (guard-- > 0) {
      if (used[e]) break;
      used[e] = 1;
      if (!tess_loop_add_vertex(&loop, boundary.a[e])) {
        tess_error(t, GLU_OUT_OF_MEMORY);
        tess_free(loop.v);
        e = -1;
        break;
      }
      const int at = boundary.b[e];
      if (at == start_vertex) {
        e = -1;      /* closed */
        break;
      }
      /* Choose the outgoing edge just clockwise from the reverse of the incoming edge. */
      const TcosTessVertex *vp = &t->verts[at];
      const TcosTessVertex *vu = &t->verts[boundary.a[e]];
      const double rx = vu->x - vp->x, ry = vu->y - vp->y;
      int chosen = -1;
      double best = -1.0;
      int candidates = 0, only = -1;
      for (int c = head[at]; c != -1; c = next[c]) {
        if (used[c]) continue;
        const TcosTessVertex *vn = &t->verts[boundary.b[c]];
        const double dx = vn->x - vp->x, dy = vn->y - vp->y;
        if (dx * dx + dy * dy <= w.eps * w.eps) continue;
        candidates++;
        only = c;
        const double cr = rx * dy - ry * dx;
        const double dt = rx * dx + ry * dy;
        double angle = atan2(cr, dt);
        if (angle <= 0.0) angle += 2.0 * M_PI;
        if (angle > best) {
          best = angle;
          chosen = c;
        }
      }
      if (candidates == 1) chosen = only;
      if (chosen < 0) {
        e = -1;
        break;
      }
      current = boundary.b[e];
      (void)current;
      e = chosen;
    }
    if (loop.count >= 3) {
      double area = 0.0;
      for (int i = 0; i < loop.count; ++i) {
        const TcosTessVertex *a = &t->verts[loop.v[i]];
        const TcosTessVertex *b = &t->verts[loop.v[(i + 1) % loop.count]];
        area += a->x * b->y - b->x * a->y;
      }
      loop.area = 0.5 * area;
      if (tess_abs(loop.area) > w.eps * scale) {
        if (!tess_loop_list_add(&loops, &loop)) {
          tess_error(t, GLU_OUT_OF_MEMORY);
          tess_free(loop.v);
          break;
        }
      } else {
        tess_free(loop.v);
      }
    } else {
      tess_free(loop.v);
    }
  }

  if (t->boundary_only) {
    for (int li = 0; li < loops.count; ++li) {
      const TessLoop *loop = &loops.p[li];
      tess_emit_begin(t, GL_LINE_LOOP);
      for (int i = 0; i < loop->count; ++i) tess_emit_vertex(t, t->verts[loop->v[i]].data);
      tess_emit_end(t);
    }
  } else {
    /* Outer loops have positive area; holes negative. */
    TessTriList tris;
    memset(&tris, 0, sizeof(tris));
    unsigned char *hole_done = (unsigned char *)tess_alloc((SIZE_T)(loops.count > 0 ? loops.count : 1));
    if (!hole_done) {
      tess_error(t, GLU_OUT_OF_MEMORY);
    } else {
      for (int oi = 0; oi < loops.count; ++oi) {
        TessLoop *outer = &loops.p[oi];
        if (outer->area <= 0.0) continue;
        int *poly = (int *)tess_alloc((SIZE_T)outer->count * sizeof(int));
        if (!poly) {
          tess_error(t, GLU_OUT_OF_MEMORY);
          continue;
        }
        int pn = outer->count, pcap = outer->count;
        for (int i = 0; i < pn; ++i) poly[i] = outer->v[i];
        /* Insert every hole whose first point lies in this outer loop. */
        for (int hi = 0; hi < loops.count; ++hi) {
          if (hi == oi || hole_done[hi]) continue;
          TessLoop *hole = &loops.p[hi];
          if (hole->area >= 0.0) continue;
          /* A hole is found by a point test; use the first hole vertex. */
          const TcosTessVertex *hp = &t->verts[hole->v[0]];
          if (!tess_point_in_loop(&w, outer->v, outer->count, hp->x, hp->y) && !tess_point_in_loop(&w, poly, pn, hp->x, hp->y))
            continue;
          if (!tess_insert_hole(&w, &poly, &pn, &pcap, hole, 0, &loops)) {
            tess_error(t, GLU_OUT_OF_MEMORY);
            break;
          }
          hole_done[hi] = 1;
        }
        /* Triangulate the outer loop with its holes. */
        if (!tess_ear_clip_polygon(&w, poly, pn, &tris)) tess_error(t, GLU_OUT_OF_MEMORY);
        tess_free(poly);
      }
      tess_free(hole_done);

      if (tris.count > 0) {
        tess_emit_begin(t, GL_TRIANGLES);
        int last_flag = 1;
        const unsigned char have_edge_flags = (t->edge_flag != NULL || t->edge_flag_data != NULL);
        for (int ti = 0; ti < tris.count; ++ti) {
          for (int k = 0; k < 3; ++k) {
            const int cu = tris.p[ti].v[k], nx = tris.p[ti].v[(k + 1) % 3];
            if (have_edge_flags) {
              const int flag = tess_key_search(boundary.keys, boundary.key_count, tess_edge_key(cu, nx)) >= 0;
              if (flag != last_flag) {
                tess_emit_edge_flag(t, flag ? GL_TRUE : GL_FALSE);
                last_flag = flag;
              }
            }
            tess_emit_vertex(t, t->verts[cu].data);
          }
        }
        tess_emit_end(t);
      }
      tess_free(tris.p);
    }
  }

  for (int li = 0; li < loops.count; ++li) tess_free(loops.p[li].v);
  tess_free(loops.p);
  tess_free(head);
  tess_free(next);
  tess_free(used);

cleanup_boundary:
  tess_free(boundary.a);
  tess_free(boundary.b);
  tess_free(boundary.keys);
cleanup_subs:
  tess_free(subs);
cleanup_splits:
  for (int i = 0; i < edge_count; ++i) tess_free(splits[i].p);
  tess_free(splits);
cleanup_early:
  tess_free(edges);
  tess_free(remap);
}

EXPORT void WINAPI gluTessEndPolygon(GLUtesselator *t) {
  if (!t) return;
  if (!t->polygon_started) {
    tess_error(t, GLU_TESS_ERROR1);
    return;
  }
  t->contour_started = 0;
  t->polygon_started = 0;
  tess_run(t);
  /* Free the input of this polygon, but keep the object and its properties. */
  tess_free_input(t);
  t->polygon_data = NULL;
  t->legacy = 0;
}
