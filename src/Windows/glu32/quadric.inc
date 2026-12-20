/* GLU quadrics (sphere, disk, partial disk, cylinder) for glu32.dll (included by glu32.c). */

#define GLU_QUADRIC_CACHE 240

typedef struct GLUquadric {
  GLint normals;
  GLboolean texture_coords;
  GLint orientation;
  GLint draw_style;
  void (CALLBACK *error_callback)(GLenum);
} GLUquadric;

EXPORT GLUquadric *WINAPI gluNewQuadric(void) {
  GLUquadric *q = (GLUquadric *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*q));
  if (!q) return NULL;
  q->normals = GLU_SMOOTH;
  q->texture_coords = GL_FALSE;
  q->orientation = GLU_OUTSIDE;
  q->draw_style = GLU_FILL;
  return q;
}

EXPORT void WINAPI gluDeleteQuadric(GLUquadric *q) {
  if (q) HeapFree(GetProcessHeap(), 0, q);
}

static void quadric_error(GLUquadric *q, GLenum error) {
  if (q && q->error_callback) q->error_callback(error);
}

EXPORT void WINAPI gluQuadricCallback(GLUquadric *q, GLenum which, void (CALLBACK *fn)(void)) {
  if (!q) return;
  if (which != GLU_ERROR) {
    quadric_error(q, GLU_INVALID_ENUM);
    return;
  }
  q->error_callback = (void (CALLBACK *)(GLenum))fn;
}

EXPORT void WINAPI gluQuadricNormals(GLUquadric *q, GLenum normals) {
  if (!q) return;
  if (normals != GLU_SMOOTH && normals != GLU_FLAT && normals != GLU_NONE) {
    quadric_error(q, GLU_INVALID_ENUM);
    return;
  }
  q->normals = (GLint)normals;
}

EXPORT void WINAPI gluQuadricTexture(GLUquadric *q, GLboolean texture_coords) {
  if (q) q->texture_coords = texture_coords ? GL_TRUE : GL_FALSE;
}

EXPORT void WINAPI gluQuadricOrientation(GLUquadric *q, GLenum orientation) {
  if (!q) return;
  if (orientation != GLU_OUTSIDE && orientation != GLU_INSIDE) {
    quadric_error(q, GLU_INVALID_ENUM);
    return;
  }
  q->orientation = (GLint)orientation;
}

EXPORT void WINAPI gluQuadricDrawStyle(GLUquadric *q, GLenum draw_style) {
  if (!q) return;
  if (draw_style != GLU_POINT && draw_style != GLU_LINE && draw_style != GLU_FILL && draw_style != GLU_SILHOUETTE) {
    quadric_error(q, GLU_INVALID_ENUM);
    return;
  }
  q->draw_style = (GLint)draw_style;
}

typedef struct QuadVertex {
  GLfloat x, y, z;
  GLfloat nx, ny, nz;
  GLfloat u, v;
} QuadVertex;

static void emit_vertex(const GLUquadric *q, const QuadVertex *v) {
  if (q->normals != GLU_NONE) {
    const GLfloat sign = q->orientation == GLU_OUTSIDE ? 1.0f : -1.0f;
    glNormal3f(v->nx * sign, v->ny * sign, v->nz * sign);
  }
  if (q->texture_coords) glTexCoord2f(v->u, v->v);
  glVertex3f(v->x, v->y, v->z);
}

static void normalize_vec(GLfloat *x, GLfloat *y, GLfloat *z) {
  const GLfloat len = sqrt_float((*x) * (*x) + (*y) * (*y) + (*z) * (*z));
  if (len > 0.0f) {
    *x /= len;
    *y /= len;
    *z /= len;
  }
}

/* One triangle of a quadric surface. The positions, normals and texture coordinates of the three corners are in a, b,
 * c. Outside triangles are wound counter-clockwise from outside; inside triangles are reversed and their normals
 * negated. With GLU_FLAT the normal is the geometric face normal, computed from the outside winding. */
static void emit_triangle(const GLUquadric *q, const QuadVertex *a, const QuadVertex *b, const QuadVertex *c, int reverse) {
  GLfloat ux = b->x - a->x, uy = b->y - a->y, uz = b->z - a->z;
  GLfloat vx = c->x - a->x, vy = c->y - a->y, vz = c->z - a->z;
  GLfloat fx = uy * vz - uz * vy, fy = uz * vx - ux * vz, fz = ux * vy - uy * vx;
  if (fx == 0.0f && fy == 0.0f && fz == 0.0f) return;
  normalize_vec(&fx, &fy, &fz);
  QuadVertex p[3];
  if (reverse) {
    p[0] = *a; p[1] = *c; p[2] = *b;
  } else {
    p[0] = *a; p[1] = *b; p[2] = *c;
  }
  for (int i = 0; i < 3; ++i) {
    if (q->normals == GLU_FLAT) {
      p[i].nx = fx;
      p[i].ny = fy;
      p[i].nz = fz;
    }
    emit_vertex(q, &p[i]);
  }
}

static QuadVertex make_vertex(GLfloat x, GLfloat y, GLfloat z, GLfloat nx, GLfloat ny, GLfloat nz, GLfloat u, GLfloat v) {
  QuadVertex p;
  p.x = x; p.y = y; p.z = z;
  p.nx = nx; p.ny = ny; p.nz = nz;
  p.u = u; p.v = v;
  return p;
}

/* ---- Cylinder: base at z = 0, top at z = height, around the z axis. */
EXPORT void WINAPI gluCylinder(GLUquadric *q, GLdouble base_radius, GLdouble top_radius, GLdouble height,
                               GLint slices, GLint stacks) {
  if (!q) return;
  if (slices >= GLU_QUADRIC_CACHE) slices = GLU_QUADRIC_CACHE - 1;
  if (slices < 2 || stacks < 1 || base_radius < 0.0 || top_radius < 0.0 || height < 0.0) {
    quadric_error(q, GLU_INVALID_VALUE);
    return;
  }
  const GLdouble delta_radius = base_radius - top_radius;
  const GLdouble length = sqrt(delta_radius * delta_radius + height * height);
  if (length == 0.0) {
    quadric_error(q, GLU_INVALID_VALUE);
    return;
  }
  GLfloat sin_cache[GLU_QUADRIC_CACHE], cos_cache[GLU_QUADRIC_CACHE];
  for (GLint i = 0; i < slices; ++i) {
    const double angle = 2.0 * M_PI * i / slices;
    sin_cache[i] = sin_float((float)angle);
    cos_cache[i] = cos_float((float)angle);
  }
  sin_cache[slices] = sin_cache[0];
  cos_cache[slices] = cos_cache[0];
  const GLfloat z_normal = (GLfloat)(delta_radius / length);
  const GLfloat xy_ratio = (GLfloat)(height / length);

  if (q->draw_style == GLU_FILL) {
    glBegin(GL_TRIANGLES);
    for (GLint j = 0; j < stacks; ++j) {
      const GLfloat z_low = (GLfloat)(j * height / stacks);
      const GLfloat z_high = (GLfloat)((j + 1) * height / stacks);
      const GLfloat r_low = (GLfloat)(base_radius - delta_radius * ((double)j / stacks));
      const GLfloat r_high = (GLfloat)(base_radius - delta_radius * ((double)(j + 1) / stacks));
      for (GLint i = 0; i < slices; ++i) {
        QuadVertex low0 = make_vertex(r_low * sin_cache[i], r_low * cos_cache[i], z_low,
                                      sin_cache[i] * xy_ratio, cos_cache[i] * xy_ratio, z_normal,
                                      1.0f - (GLfloat)i / slices, (GLfloat)j / stacks);
        QuadVertex low1 = make_vertex(r_low * sin_cache[i + 1], r_low * cos_cache[i + 1], z_low,
                                      sin_cache[i + 1] * xy_ratio, cos_cache[i + 1] * xy_ratio, z_normal,
                                      1.0f - (GLfloat)(i + 1) / slices, (GLfloat)j / stacks);
        QuadVertex high0 = make_vertex(r_high * sin_cache[i], r_high * cos_cache[i], z_high,
                                       sin_cache[i] * xy_ratio, cos_cache[i] * xy_ratio, z_normal,
                                       1.0f - (GLfloat)i / slices, (GLfloat)(j + 1) / stacks);
        QuadVertex high1 = make_vertex(r_high * sin_cache[i + 1], r_high * cos_cache[i + 1], z_high,
                                       sin_cache[i + 1] * xy_ratio, cos_cache[i + 1] * xy_ratio, z_normal,
                                       1.0f - (GLfloat)(i + 1) / slices, (GLfloat)(j + 1) / stacks);
        const int reverse = q->orientation == GLU_INSIDE;
        emit_triangle(q, &low0, &high0, &low1, reverse);
        emit_triangle(q, &low1, &high0, &high1, reverse);
      }
    }
    glEnd();
  } else if (q->draw_style == GLU_POINT) {
    glBegin(GL_POINTS);
    for (GLint i = 0; i < slices; ++i) {
      for (GLint j = 0; j <= stacks; ++j) {
        const GLfloat z = (GLfloat)(j * height / stacks);
        const GLfloat r = (GLfloat)(base_radius - delta_radius * ((double)j / stacks));
        QuadVertex p = make_vertex(r * sin_cache[i], r * cos_cache[i], z,
                                   sin_cache[i] * xy_ratio, cos_cache[i] * xy_ratio, z_normal,
                                   1.0f - (GLfloat)i / slices, (GLfloat)j / stacks);
        emit_vertex(q, &p);
      }
    }
    glEnd();
  } else {
    /* GLU_LINE draws every stack ring and the vertical lines; GLU_SILHOUETTE the two end rings and the verticals. */
    if (q->draw_style == GLU_LINE) {
      for (GLint j = 1; j < stacks; ++j) {
        const GLfloat z = (GLfloat)(j * height / stacks);
        const GLfloat r = (GLfloat)(base_radius - delta_radius * ((double)j / stacks));
        glBegin(GL_LINE_STRIP);
        for (GLint i = 0; i <= slices; ++i) {
          QuadVertex p = make_vertex(r * sin_cache[i], r * cos_cache[i], z,
                                     sin_cache[i] * xy_ratio, cos_cache[i] * xy_ratio, z_normal,
                                     1.0f - (GLfloat)i / slices, (GLfloat)j / stacks);
          emit_vertex(q, &p);
        }
        glEnd();
      }
    }
    for (GLint j = 0; j <= stacks; j += stacks) {
      const GLfloat z = (GLfloat)(j * height / stacks);
      const GLfloat r = (GLfloat)(base_radius - delta_radius * ((double)j / stacks));
      glBegin(GL_LINE_STRIP);
      for (GLint i = 0; i <= slices; ++i) {
        QuadVertex p = make_vertex(r * sin_cache[i], r * cos_cache[i], z,
                                   sin_cache[i] * xy_ratio, cos_cache[i] * xy_ratio, z_normal,
                                   1.0f - (GLfloat)i / slices, (GLfloat)j / stacks);
        emit_vertex(q, &p);
      }
      glEnd();
    }
    for (GLint i = 0; i < slices; ++i) {
      glBegin(GL_LINE_STRIP);
      for (GLint j = 0; j <= stacks; ++j) {
        const GLfloat z = (GLfloat)(j * height / stacks);
        const GLfloat r = (GLfloat)(base_radius - delta_radius * ((double)j / stacks));
        QuadVertex p = make_vertex(r * sin_cache[i], r * cos_cache[i], z,
                                   sin_cache[i] * xy_ratio, cos_cache[i] * xy_ratio, z_normal,
                                   1.0f - (GLfloat)i / slices, (GLfloat)j / stacks);
        emit_vertex(q, &p);
      }
      glEnd();
    }
  }
}

/* ---- Disk and partial disk in the z = 0 plane, normal +z outside. */
static void disk_vertex(const GLUquadric *q, GLfloat radius, GLfloat outer_radius, GLfloat sin_a, GLfloat cos_a,
                        GLfloat u, GLfloat v, int reverse) {
  (void)q;
  (void)outer_radius;
  (void)reverse;
  /* The caller emits the current normal before glBegin for point and line styles. */
  if (q->texture_coords) glTexCoord2f(u, v);
  glVertex3f(radius * sin_a, radius * cos_a, 0.0f);
}

EXPORT void WINAPI gluPartialDisk(GLUquadric *q, GLdouble inner_radius, GLdouble outer_radius, GLint slices,
                                  GLint loops, GLdouble start_angle, GLdouble sweep_angle) {
  if (!q) return;
  if (slices >= GLU_QUADRIC_CACHE) slices = GLU_QUADRIC_CACHE - 1;
  if (slices < 2 || loops < 1 || outer_radius <= 0.0 || inner_radius < 0.0 || inner_radius > outer_radius) {
    quadric_error(q, GLU_INVALID_VALUE);
    return;
  }
  if (sweep_angle < -360.0) sweep_angle = 360.0;
  if (sweep_angle > 360.0) sweep_angle = 360.0;
  if (sweep_angle < 0.0) {
    start_angle += sweep_angle;
    sweep_angle = -sweep_angle;
  }
  const int slices2 = sweep_angle == 360.0 ? slices : slices + 1;
  const GLdouble delta_radius = outer_radius - inner_radius;
  const GLdouble angle_offset = start_angle / 180.0 * M_PI;
  GLfloat sin_cache[GLU_QUADRIC_CACHE], cos_cache[GLU_QUADRIC_CACHE];
  for (GLint i = 0; i <= slices; ++i) {
    const double angle = angle_offset + (M_PI * sweep_angle / 180.0) * i / slices;
    sin_cache[i] = sin_float((float)angle);
    cos_cache[i] = cos_float((float)angle);
  }
  if (sweep_angle == 360.0) {
    sin_cache[slices] = sin_cache[0];
    cos_cache[slices] = cos_cache[0];
  }

  if (q->draw_style == GLU_FILL) {
    const int reverse = q->orientation == GLU_INSIDE;
    if (q->normals != GLU_NONE) {
      const GLfloat sign = q->orientation == GLU_OUTSIDE ? 1.0f : -1.0f;
      glNormal3f(0.0f, 0.0f, sign);
    }
    if (inner_radius == 0.0) {
      const int finish = loops - 1;
      const GLfloat rim_radius = (GLfloat)(outer_radius - delta_radius * ((double)(loops - 1) / loops));
      const GLfloat tex_rim = rim_radius / (GLfloat)outer_radius / 2.0f;
      glBegin(GL_TRIANGLES);
      QuadVertex center = make_vertex(0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.5f, 0.5f);
      for (GLint i = 0; i < slices; ++i) {
        QuadVertex rim0 = make_vertex(rim_radius * sin_cache[i], rim_radius * cos_cache[i], 0.0f,
                                      0.0f, 0.0f, 1.0f,
                                      tex_rim * sin_cache[i] + 0.5f, tex_rim * cos_cache[i] + 0.5f);
        QuadVertex rim1 = make_vertex(rim_radius * sin_cache[i + 1], rim_radius * cos_cache[i + 1], 0.0f,
                                      0.0f, 0.0f, 1.0f,
                                      tex_rim * sin_cache[i + 1] + 0.5f, tex_rim * cos_cache[i + 1] + 0.5f);
        emit_triangle(q, &center, &rim1, &rim0, reverse);
      }
      for (GLint j = 0; j < finish; ++j) {
        const GLfloat r_low = (GLfloat)(outer_radius - delta_radius * ((double)j / loops));
        const GLfloat r_high = (GLfloat)(outer_radius - delta_radius * ((double)(j + 1) / loops));
        const GLfloat t_low = r_low / (GLfloat)outer_radius / 2.0f;
        const GLfloat t_high = r_high / (GLfloat)outer_radius / 2.0f;
        for (GLint i = 0; i < slices; ++i) {
          QuadVertex low0 = make_vertex(r_low * sin_cache[i], r_low * cos_cache[i], 0.0f,
                                        0.0f, 0.0f, 1.0f,
                                        t_low * sin_cache[i] + 0.5f, t_low * cos_cache[i] + 0.5f);
          QuadVertex low1 = make_vertex(r_low * sin_cache[i + 1], r_low * cos_cache[i + 1], 0.0f,
                                        0.0f, 0.0f, 1.0f,
                                        t_low * sin_cache[i + 1] + 0.5f, t_low * cos_cache[i + 1] + 0.5f);
          QuadVertex high0 = make_vertex(r_high * sin_cache[i], r_high * cos_cache[i], 0.0f,
                                         0.0f, 0.0f, 1.0f,
                                         t_high * sin_cache[i] + 0.5f, t_high * cos_cache[i] + 0.5f);
          QuadVertex high1 = make_vertex(r_high * sin_cache[i + 1], r_high * cos_cache[i + 1], 0.0f,
                                         0.0f, 0.0f, 1.0f,
                                         t_high * sin_cache[i + 1] + 0.5f, t_high * cos_cache[i + 1] + 0.5f);
          emit_triangle(q, &low0, &high0, &high1, reverse);
          emit_triangle(q, &low0, &high1, &low1, reverse);
        }
      }
      glEnd();
    } else {
      glBegin(GL_TRIANGLES);
      for (GLint j = 0; j < loops; ++j) {
        const GLfloat r_outer = (GLfloat)(outer_radius - delta_radius * ((double)j / loops));
        const GLfloat r_inner = (GLfloat)(outer_radius - delta_radius * ((double)(j + 1) / loops));
        const GLfloat t_outer = r_outer / (GLfloat)outer_radius / 2.0f;
        const GLfloat t_inner = r_inner / (GLfloat)outer_radius / 2.0f;
        for (GLint i = 0; i < slices; ++i) {
          QuadVertex outer0 = make_vertex(r_outer * sin_cache[i], r_outer * cos_cache[i], 0.0f,
                                          0.0f, 0.0f, 1.0f,
                                          t_outer * sin_cache[i] + 0.5f, t_outer * cos_cache[i] + 0.5f);
          QuadVertex outer1 = make_vertex(r_outer * sin_cache[i + 1], r_outer * cos_cache[i + 1], 0.0f,
                                          0.0f, 0.0f, 1.0f,
                                          t_outer * sin_cache[i + 1] + 0.5f, t_outer * cos_cache[i + 1] + 0.5f);
          QuadVertex inner0 = make_vertex(r_inner * sin_cache[i], r_inner * cos_cache[i], 0.0f,
                                          0.0f, 0.0f, 1.0f,
                                          t_inner * sin_cache[i] + 0.5f, t_inner * cos_cache[i] + 0.5f);
          QuadVertex inner1 = make_vertex(r_inner * sin_cache[i + 1], r_inner * cos_cache[i + 1], 0.0f,
                                          0.0f, 0.0f, 1.0f,
                                          t_inner * sin_cache[i + 1] + 0.5f, t_inner * cos_cache[i + 1] + 0.5f);
          emit_triangle(q, &outer0, &inner0, &inner1, reverse);
          emit_triangle(q, &outer0, &inner1, &outer1, reverse);
        }
      }
      glEnd();
    }
  } else if (q->draw_style == GLU_POINT) {
    if (q->normals != GLU_NONE) {
      const GLfloat sign = q->orientation == GLU_OUTSIDE ? 1.0f : -1.0f;
      glNormal3f(0.0f, 0.0f, sign);
    }
    glBegin(GL_POINTS);
    for (GLint i = 0; i < slices2; ++i) {
      for (GLint j = 0; j <= loops; ++j) {
        const GLfloat r = (GLfloat)(outer_radius - delta_radius * ((double)j / loops));
        const GLfloat t = r / (GLfloat)outer_radius / 2.0f;
        disk_vertex(q, r, (GLfloat)outer_radius, sin_cache[i], cos_cache[i],
                    t * sin_cache[i] + 0.5f, t * cos_cache[i] + 0.5f, 0);
      }
    }
    glEnd();
  } else if (q->draw_style == GLU_LINE) {
    if (q->normals != GLU_NONE) {
      const GLfloat sign = q->orientation == GLU_OUTSIDE ? 1.0f : -1.0f;
      glNormal3f(0.0f, 0.0f, sign);
    }
    if (inner_radius == outer_radius) {
      glBegin(GL_LINE_STRIP);
      for (GLint i = 0; i <= slices; ++i) {
        disk_vertex(q, (GLfloat)inner_radius, (GLfloat)outer_radius, sin_cache[i], cos_cache[i],
                    sin_cache[i] / 2.0f + 0.5f, cos_cache[i] / 2.0f + 0.5f, 0);
      }
      glEnd();
    } else {
      for (GLint j = 0; j <= loops; ++j) {
        const GLfloat r = (GLfloat)(outer_radius - delta_radius * ((double)j / loops));
        const GLfloat t = r / (GLfloat)outer_radius / 2.0f;
        glBegin(GL_LINE_STRIP);
        for (GLint i = 0; i <= slices; ++i)
          disk_vertex(q, r, (GLfloat)outer_radius, sin_cache[i], cos_cache[i],
                      t * sin_cache[i] + 0.5f, t * cos_cache[i] + 0.5f, 0);
        glEnd();
      }
      for (GLint i = 0; i < slices2; ++i) {
        glBegin(GL_LINE_STRIP);
        for (GLint j = 0; j <= loops; ++j) {
          const GLfloat r = (GLfloat)(outer_radius - delta_radius * ((double)j / loops));
          const GLfloat t = r / (GLfloat)outer_radius / 2.0f;
          disk_vertex(q, r, (GLfloat)outer_radius, sin_cache[i], cos_cache[i],
                      t * sin_cache[i] + 0.5f, t * cos_cache[i] + 0.5f, 0);
        }
        glEnd();
      }
    }
  } else {      /* GLU_SILHOUETTE */
    if (q->normals != GLU_NONE) {
      const GLfloat sign = q->orientation == GLU_OUTSIDE ? 1.0f : -1.0f;
      glNormal3f(0.0f, 0.0f, sign);
    }
    if (sweep_angle < 360.0) {
      for (GLint i = 0; i <= slices; i += slices) {
        glBegin(GL_LINE_STRIP);
        for (GLint j = 0; j <= loops; ++j) {
          const GLfloat r = (GLfloat)(outer_radius - delta_radius * ((double)j / loops));
          const GLfloat t = r / (GLfloat)outer_radius / 2.0f;
          disk_vertex(q, r, (GLfloat)outer_radius, sin_cache[i], cos_cache[i],
                      t * sin_cache[i] + 0.5f, t * cos_cache[i] + 0.5f, 0);
        }
        glEnd();
      }
    }
    for (GLint j = 0; j <= loops; j += loops) {
      const GLfloat r = (GLfloat)(outer_radius - delta_radius * ((double)j / loops));
      const GLfloat t = r / (GLfloat)outer_radius / 2.0f;
      glBegin(GL_LINE_STRIP);
      for (GLint i = 0; i <= slices; ++i)
        disk_vertex(q, r, (GLfloat)outer_radius, sin_cache[i], cos_cache[i],
                    t * sin_cache[i] + 0.5f, t * cos_cache[i] + 0.5f, 0);
      glEnd();
      if (inner_radius == outer_radius) break;
    }
  }
}

EXPORT void WINAPI gluDisk(GLUquadric *q, GLdouble inner_radius, GLdouble outer_radius, GLint slices, GLint loops) {
  gluPartialDisk(q, inner_radius, outer_radius, slices, loops, 0.0, 360.0);
}

/* ---- Sphere: poles on the z axis, from +radius at stack 0 to -radius at stack stacks. */
EXPORT void WINAPI gluSphere(GLUquadric *q, GLdouble radius, GLint slices, GLint stacks) {
  if (!q) return;
  if (slices >= GLU_QUADRIC_CACHE) slices = GLU_QUADRIC_CACHE - 1;
  if (stacks >= GLU_QUADRIC_CACHE) stacks = GLU_QUADRIC_CACHE - 1;
  if (slices < 2 || stacks < 1 || radius < 0.0) {
    quadric_error(q, GLU_INVALID_VALUE);
    return;
  }
  GLfloat sin_slice[GLU_QUADRIC_CACHE], cos_slice[GLU_QUADRIC_CACHE];
  GLfloat sin_stack[GLU_QUADRIC_CACHE], cos_stack[GLU_QUADRIC_CACHE];
  for (GLint i = 0; i < slices; ++i) {
    const double angle = 2.0 * M_PI * i / slices;
    sin_slice[i] = sin_float((float)angle);
    cos_slice[i] = cos_float((float)angle);
  }
  sin_slice[slices] = sin_slice[0];
  cos_slice[slices] = cos_slice[0];
  for (GLint j = 0; j <= stacks; ++j) {
    const double angle = M_PI * j / stacks;
    sin_stack[j] = sin_float((float)angle);
    cos_stack[j] = cos_float((float)angle);
  }
  sin_stack[0] = 0.0f;
  sin_stack[stacks] = 0.0f;

  const int reverse = q->orientation == GLU_INSIDE;

  if (q->draw_style == GLU_FILL) {
    glBegin(GL_TRIANGLES);
    for (GLint j = 0; j < stacks; ++j) {
      const GLfloat z_high = (GLfloat)(radius * cos_stack[j]);
      const GLfloat z_low = (GLfloat)(radius * cos_stack[j + 1]);
      const GLfloat r_high = (GLfloat)(radius * sin_stack[j]);
      const GLfloat r_low = (GLfloat)(radius * sin_stack[j + 1]);
      for (GLint i = 0; i < slices; ++i) {
        QuadVertex top0 = make_vertex(r_high * sin_slice[i], r_high * cos_slice[i], z_high,
                                      sin_stack[j] * sin_slice[i], sin_stack[j] * cos_slice[i], cos_stack[j],
                                      1.0f - (GLfloat)i / slices, 1.0f - (GLfloat)j / stacks);
        QuadVertex top1 = make_vertex(r_high * sin_slice[i + 1], r_high * cos_slice[i + 1], z_high,
                                      sin_stack[j] * sin_slice[i + 1], sin_stack[j] * cos_slice[i + 1], cos_stack[j],
                                      1.0f - (GLfloat)(i + 1) / slices, 1.0f - (GLfloat)j / stacks);
        QuadVertex bottom0 = make_vertex(r_low * sin_slice[i], r_low * cos_slice[i], z_low,
                                         sin_stack[j + 1] * sin_slice[i], sin_stack[j + 1] * cos_slice[i],
                                         cos_stack[j + 1], 1.0f - (GLfloat)i / slices,
                                         1.0f - (GLfloat)(j + 1) / stacks);
        QuadVertex bottom1 = make_vertex(r_low * sin_slice[i + 1], r_low * cos_slice[i + 1], z_low,
                                         sin_stack[j + 1] * sin_slice[i + 1],
                                         sin_stack[j + 1] * cos_slice[i + 1], cos_stack[j + 1],
                                         1.0f - (GLfloat)(i + 1) / slices, 1.0f - (GLfloat)(j + 1) / stacks);
        /* The same winding as the cylinder, with phi along the stack. */
        emit_triangle(q, &top0, &top1, &bottom0, reverse);
        emit_triangle(q, &bottom0, &top1, &bottom1, reverse);
      }
    }
    glEnd();
  } else if (q->draw_style == GLU_POINT) {
    glBegin(GL_POINTS);
    for (GLint j = 0; j <= stacks; ++j) {
      const GLfloat z = (GLfloat)(radius * cos_stack[j]);
      const GLfloat r = (GLfloat)(radius * sin_stack[j]);
      for (GLint i = 0; i < slices; ++i) {
        QuadVertex p = make_vertex(r * sin_slice[i], r * cos_slice[i], z,
                                   sin_stack[j] * sin_slice[i], sin_stack[j] * cos_slice[i],
                                   cos_stack[j], 1.0f - (GLfloat)i / slices, 1.0f - (GLfloat)j / stacks);
        emit_vertex(q, &p);
      }
    }
    glEnd();
  } else {
    for (GLint j = 1; j < stacks; ++j) {
      const GLfloat z = (GLfloat)(radius * cos_stack[j]);
      const GLfloat r = (GLfloat)(radius * sin_stack[j]);
      glBegin(GL_LINE_STRIP);
      for (GLint i = 0; i <= slices; ++i) {
        QuadVertex p = make_vertex(r * sin_slice[i], r * cos_slice[i], z,
                                   sin_stack[j] * sin_slice[i], sin_stack[j] * cos_slice[i],
                                   cos_stack[j], 1.0f - (GLfloat)i / slices, 1.0f - (GLfloat)j / stacks);
        emit_vertex(q, &p);
      }
      glEnd();
    }
    for (GLint i = 0; i < slices; ++i) {
      glBegin(GL_LINE_STRIP);
      for (GLint j = 0; j <= stacks; ++j) {
        const GLfloat z = (GLfloat)(radius * cos_stack[j]);
        const GLfloat r = (GLfloat)(radius * sin_stack[j]);
        QuadVertex p = make_vertex(r * sin_slice[i], r * cos_slice[i], z,
                                   sin_stack[j] * sin_slice[i], sin_stack[j] * cos_slice[i],
                                   cos_stack[j], 1.0f - (GLfloat)i / slices, 1.0f - (GLfloat)j / stacks);
        emit_vertex(q, &p);
      }
      glEnd();
    }
  }
}
