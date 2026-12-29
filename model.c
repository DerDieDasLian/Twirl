// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Lian (whirlybyte). Additional terms: see NOTICE
#define CGLTF_IMPLEMENTATION
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wstringop-overflow"
#include "third_party/cgltf.h"
#include "third_party/stb_image.h"
#pragma GCC diagnostic pop
#include "model.h"
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { MAX_TRI = 200000, MAX_VERT = 300000, TEX = 256 };
typedef struct { float m[16]; } mat4; // column major
struct trs { float t[3], r[4], s[3]; };
struct track { int node, path, interp, n, comps; float *time, *val; }; // path 0 translation, 1 rotation, 2 scale
struct clip { char *name; double len; struct track *tr; int ntr; };
struct tex { int w, h; uint8_t *px; };
struct prim { int node, skin, nv, ni; float *pos, *nrm, *uv, *col, *wgt; uint16_t *jnt; uint32_t *idx; float base[4]; int tex, cutout, unlit; float *spos, *snrm; };
struct skin { int n; int *joint; float *ibm; mat4 *mat; };
struct model { cgltf_data *d; int nn; int *parent, *order; struct trs *base, *cur; mat4 *world; struct clip *clip; int nclip; struct prim *pr; int npr; struct skin *sk; int nsk; struct tex *tx; int ntx; double lo[3], hi[3]; };

static float *unpack(const cgltf_accessor *a, int comps) {
    float *f = calloc(a->count * comps, sizeof *f); if (!f) return NULL;
    if ((int)cgltf_num_components(a->type) == comps) cgltf_accessor_unpack_floats(a, f, a->count * comps);
    else for (size_t i = 0; i < a->count; i++) { float v[16] = { 0, 0, 0, 1 }; cgltf_accessor_read_float(a, i, v, 16); memcpy(f + i * comps, v, comps * sizeof *f); }
    return f;
}
static void load_tex(struct tex *t, const cgltf_image *im) {
    if (!im || !im->buffer_view) return;
    const uint8_t *src = cgltf_buffer_view_data(im->buffer_view); int w, h, c; if (!src || im->buffer_view->size > INT32_MAX) return;
    if (!stbi_info_from_memory(src, (int)im->buffer_view->size, &w, &h, &c) || w > 8192 || h > 8192) return;
    uint8_t *p = stbi_load_from_memory(src, (int)im->buffer_view->size, &w, &h, &c, 4); if (!p) return;
    t->w = w < TEX ? w : TEX; t->h = h < TEX ? h : TEX; t->px = malloc((size_t)t->w * t->h * 4); // averaged down: the cursor is tiny
    for (int y = 0; t->px && y < t->h; y++) for (int x = 0; x < t->w; x++) {
        int xa = x * w / t->w, xb = (x + 1) * w / t->w, ya = y * h / t->h, yb = (y + 1) * h / t->h; uint32_t s[4] = { 0 }, n = 0; if (xb <= xa) xb = xa + 1; if (yb <= ya) yb = ya + 1;
        for (int j = ya; j < yb; j++) for (int i = xa; i < xb; i++, n++) for (int q = 0; q < 4; q++) s[q] += p[((size_t)j * w + i) * 4 + q];
        for (int q = 0; q < 4; q++) t->px[(y * t->w + x) * 4 + q] = s[q] / n;
    }
    stbi_image_free(p);
}
static int fail(char *err, size_t n, const char *msg) { if (err) snprintf(err, n, "%s", msg); return 0; }
static void visit(struct model *m, const cgltf_node *n, int *k, int depth) {
    if (depth > 256 || *k >= m->nn) return;
    m->order[(*k)++] = (int)(n - m->d->nodes); for (size_t i = 0; i < n->children_count; i++) visit(m, n->children[i], k, depth + 1);
}
static int build(struct model *m, char *err, size_t en) {
    cgltf_data *d = m->d; m->nn = (int)d->nodes_count; if (!m->nn || m->nn > 20000) return fail(err, en, "no usable nodes");
    m->parent = calloc(m->nn, sizeof(int)); m->order = calloc(m->nn, sizeof(int)); m->base = calloc(m->nn, sizeof *m->base); m->cur = calloc(m->nn, sizeof *m->cur); m->world = calloc(m->nn, sizeof *m->world);
    int k = 0; for (int i = 0; i < m->nn; i++) if (!d->nodes[i].parent) visit(m, &d->nodes[i], &k, 0);
    if (k != m->nn) return fail(err, en, "broken node hierarchy");
    for (int i = 0; i < m->nn; i++) { const cgltf_node *n = &d->nodes[i]; struct trs *b = &m->base[i]; m->parent[i] = n->parent ? (int)(n->parent - d->nodes) : -1;
        *b = (struct trs){ { 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } };
        if (n->has_matrix) { const float *a = n->matrix; for (int q = 0; q < 3; q++) { b->t[q] = a[12 + q]; b->s[q] = sqrtf(a[q * 4] * a[q * 4] + a[q * 4 + 1] * a[q * 4 + 1] + a[q * 4 + 2] * a[q * 4 + 2]); }
            float r[9]; for (int c = 0; c < 3; c++) for (int q = 0; q < 3; q++) r[c * 3 + q] = b->s[c] > 1e-9f ? a[c * 4 + q] / b->s[c] : c == q;
            float t = r[0] + r[4] + r[8], s; float *z = b->r; // matrix to quaternion
            if (t > 0) { s = sqrtf(t + 1) * 2; z[3] = s / 4; z[0] = (r[5] - r[7]) / s; z[1] = (r[6] - r[2]) / s; z[2] = (r[1] - r[3]) / s; }
            else if (r[0] > r[4] && r[0] > r[8]) { s = sqrtf(1 + r[0] - r[4] - r[8]) * 2; z[3] = (r[5] - r[7]) / s; z[0] = s / 4; z[1] = (r[3] + r[1]) / s; z[2] = (r[6] + r[2]) / s; }
            else if (r[4] > r[8]) { s = sqrtf(1 + r[4] - r[0] - r[8]) * 2; z[3] = (r[6] - r[2]) / s; z[0] = (r[3] + r[1]) / s; z[1] = s / 4; z[2] = (r[7] + r[5]) / s; }
            else { s = sqrtf(1 + r[8] - r[0] - r[4]) * 2; z[3] = (r[1] - r[3]) / s; z[0] = (r[6] + r[2]) / s; z[1] = (r[7] + r[5]) / s; z[2] = s / 4; }
        } else { if (n->has_translation) memcpy(b->t, n->translation, 12); if (n->has_rotation) memcpy(b->r, n->rotation, 16); if (n->has_scale) memcpy(b->s, n->scale, 12); } }
    m->ntx = (int)d->images_count; m->tx = calloc(m->ntx + 1, sizeof *m->tx); for (int i = 0; i < m->ntx; i++) load_tex(&m->tx[i], &d->images[i]);
    m->nsk = (int)d->skins_count; m->sk = calloc(m->nsk + 1, sizeof *m->sk);
    for (int i = 0; i < m->nsk; i++) { const cgltf_skin *s = &d->skins[i]; struct skin *t = &m->sk[i]; t->n = (int)s->joints_count; t->joint = calloc(t->n + 1, sizeof(int)); t->mat = calloc(t->n + 1, sizeof(mat4));
        for (int j = 0; j < t->n; j++) t->joint[j] = (int)(s->joints[j] - d->nodes);
        if (s->inverse_bind_matrices && (int)s->inverse_bind_matrices->count >= t->n) t->ibm = unpack(s->inverse_bind_matrices, 16); }
    int cap = 0, tris = 0, verts = 0; for (int i = 0; i < m->nn; i++) if (d->nodes[i].mesh) cap += (int)d->nodes[i].mesh->primitives_count;
    m->pr = calloc(cap + 1, sizeof *m->pr);
    for (int i = 0; i < m->nn; i++) if (d->nodes[i].mesh) for (size_t q = 0; q < d->nodes[i].mesh->primitives_count; q++) {
        const cgltf_primitive *g = &d->nodes[i].mesh->primitives[q]; const cgltf_accessor *pos = cgltf_find_accessor(g, cgltf_attribute_type_position, 0); if (g->type != cgltf_primitive_type_triangles || !pos) continue;
        if (g->has_draco_mesh_compression) return fail(err, en, "Draco compression is not supported, export without it");
        const cgltf_accessor *nr = cgltf_find_accessor(g, cgltf_attribute_type_normal, 0), *co = cgltf_find_accessor(g, cgltf_attribute_type_color, 0), *jo = cgltf_find_accessor(g, cgltf_attribute_type_joints, 0), *we = cgltf_find_accessor(g, cgltf_attribute_type_weights, 0);
        struct prim *p = &m->pr[m->npr]; p->nv = (int)pos->count; p->ni = (int)(g->indices ? g->indices->count : pos->count) / 3 * 3; verts += p->nv; tris += p->ni / 3;
        if (verts > MAX_VERT || tris > MAX_TRI) return fail(err, en, "model is too detailed (limit 200000 triangles)");
        m->npr++; p->node = i; p->skin = d->nodes[i].skin ? (int)(d->nodes[i].skin - d->skins) : -1; p->pos = unpack(pos, 3); p->tex = -1; for (int c = 0; c < 4; c++) p->base[c] = 1;
        if (nr && (int)nr->count == p->nv) p->nrm = unpack(nr, 3);
        if (co && (int)co->count == p->nv) p->col = unpack(co, 4);
        p->idx = malloc((p->ni + 1) * sizeof *p->idx);
        for (int v = 0; v < p->ni; v++) { p->idx[v] = g->indices ? (uint32_t)cgltf_accessor_read_index(g->indices, v) : (uint32_t)v; if (p->idx[v] >= (uint32_t)p->nv) return fail(err, en, "broken index data"); }
        if (p->skin >= 0 && jo && we && (int)jo->count == p->nv && (int)we->count == p->nv) { p->wgt = unpack(we, 4); p->jnt = calloc(p->nv, 8);
            for (int v = 0; v < p->nv; v++) { cgltf_uint j[4] = { 0 }; cgltf_accessor_read_uint(jo, v, j, 4); for (int c = 0; c < 4; c++) p->jnt[v * 4 + c] = j[c] < (cgltf_uint)m->sk[p->skin].n ? j[c] : 0; } }
        else p->skin = -1;
        const cgltf_material *mt = g->material; int set = 0;
        if (mt) { p->cutout = mt->alpha_mode != cgltf_alpha_mode_opaque; p->unlit = mt->unlit; const cgltf_texture_view *tv = NULL;
            if (mt->has_pbr_metallic_roughness) { memcpy(p->base, mt->pbr_metallic_roughness.base_color_factor, 16); tv = &mt->pbr_metallic_roughness.base_color_texture; }
            else if (mt->has_pbr_specular_glossiness) { memcpy(p->base, mt->pbr_specular_glossiness.diffuse_factor, 16); tv = &mt->pbr_specular_glossiness.diffuse_texture; }
            for (int c = 0; c < 3; c++) p->base[c] = powf(fmaxf(p->base[c], 0), 1 / 2.2f); // factors are linear, we shade in sRGB
            if (tv && tv->texture && tv->texture->image) { p->tex = (int)(tv->texture->image - d->images); set = tv->texcoord; } }
        const cgltf_accessor *uv = cgltf_find_accessor(g, cgltf_attribute_type_texcoord, set); if (uv && (int)uv->count == p->nv) p->uv = unpack(uv, 2);
        if (p->tex >= 0 && (!p->uv || !m->tx[p->tex].px)) p->tex = -1;
        p->spos = calloc(p->nv, 12); p->snrm = calloc(p->nv, 12);
        if (!p->pos || !p->idx || !p->spos || !p->snrm) return fail(err, en, "out of memory");
    }
    if (!m->npr) return fail(err, en, "no triangles found");
    m->nclip = (int)d->animations_count; m->clip = calloc(m->nclip + 1, sizeof *m->clip);
    for (int i = 0; i < m->nclip; i++) { const cgltf_animation *a = &d->animations[i]; struct clip *c = &m->clip[i]; char nm[32]; snprintf(nm, sizeof nm, "Animation %d", i + 1); c->name = strdup(a->name && *a->name ? a->name : nm); c->tr = calloc(a->channels_count + 1, sizeof *c->tr);
        for (size_t q = 0; q < a->channels_count; q++) { const cgltf_animation_channel *h = &a->channels[q]; int path = h->target_path == cgltf_animation_path_type_translation ? 0 : h->target_path == cgltf_animation_path_type_rotation ? 1 : h->target_path == cgltf_animation_path_type_scale ? 2 : -1;
            if (path < 0 || !h->target_node || !h->sampler->input->count) continue; struct track t = { (int)(h->target_node - d->nodes), path, h->sampler->interpolation, (int)h->sampler->input->count, path == 1 ? 4 : 3 };
            if (h->sampler->output->count < (size_t)t.n * (t.interp == cgltf_interpolation_type_cubic_spline ? 3 : 1)) continue;
            t.time = unpack(h->sampler->input, 1); t.val = unpack(h->sampler->output, t.comps); c->len = fmax(c->len, t.time[t.n - 1]); c->tr[c->ntr++] = t; } }
    return 1;
}
static void project_bounds(struct model *m);
struct model *model_load(const char *path, char *err, size_t en) {
    cgltf_options o = { 0 }; struct model *m = calloc(1, sizeof *m);
    if (cgltf_parse_file(&o, path, &m->d) != cgltf_result_success) { fail(err, en, "not a readable glTF file"); free(m); return NULL; }
    if (cgltf_load_buffers(&o, m->d, path) != cgltf_result_success || cgltf_validate(m->d) != cgltf_result_success) { fail(err, en, "damaged or incomplete glTF file"); model_free(m); return NULL; }
    if (!build(m, err, en)) { model_free(m); return NULL; }
    struct layer l = { 0, 0, 1 }; model_pose(m, &l, m->nclip ? 1 : 0, NULL, 0); project_bounds(m); return m;
}
void model_free(struct model *m) {
    if (!m) return;
    for (int i = 0; i < m->npr; i++) { struct prim *p = &m->pr[i]; free(p->pos); free(p->nrm); free(p->uv); free(p->col); free(p->wgt); free(p->jnt); free(p->idx); free(p->spos); free(p->snrm); }
    for (int i = 0; i < m->nclip; i++) { for (int q = 0; q < m->clip[i].ntr; q++) { free(m->clip[i].tr[q].time); free(m->clip[i].tr[q].val); } free(m->clip[i].tr); free(m->clip[i].name); }
    for (int i = 0; i < m->nsk; i++) { free(m->sk[i].joint); free(m->sk[i].ibm); free(m->sk[i].mat); }
    for (int i = 0; i < m->ntx; i++) free(m->tx[i].px);
    free(m->pr); free(m->clip); free(m->sk); free(m->tx); free(m->parent); free(m->order); free(m->base); free(m->cur); free(m->world); cgltf_free(m->d); free(m);
}
int model_clips(const struct model *m) { return m->nclip; }
const char *model_clip_name(const struct model *m, int i) { return m->clip[i].name; }
double model_clip_len(const struct model *m, int i) { return m->clip[i].len; }
int model_nodes(const struct model *m) { return m->nn; }
const char *model_node_name(const struct model *m, int i) { return m->d->nodes[i].name ? m->d->nodes[i].name : ""; }
int model_is_joint(const struct model *m, int i) { for (int s = 0; s < m->nsk; s++) for (int j = 0; j < m->sk[s].n; j++) if (m->sk[s].joint[j] == i) return 1; return 0; }
int model_find_clip(const struct model *m, const char *n) { for (int i = 0; i < m->nclip; i++) if (!strcmp(m->clip[i].name, n)) return i; return -1; }
int model_find_node(const struct model *m, const char *n) { for (int i = 0; i < m->nn && *n; i++) if (!strcmp(model_node_name(m, i), n)) return i; return -1; }
void model_bounds(const struct model *m, double lo[3], double hi[3]) { memcpy(lo, m->lo, sizeof m->lo); memcpy(hi, m->hi, sizeof m->hi); }

static void qnorm(float *q) { float l = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]); if (l < 1e-9f) { q[0] = q[1] = q[2] = 0; q[3] = 1; } else for (int i = 0; i < 4; i++) q[i] /= l; }
static void mixv(float *a, const float *b, float w, int comps) { // comps 4: quaternions, shortest way round
    float s = 1; if (comps == 4 && a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3] < 0) s = -1;
    for (int i = 0; i < comps; i++) a[i] += (b[i] * s - a[i]) * w;
    if (comps == 4) qnorm(a);
}
static void sample(const struct track *t, float time, float *out) {
    int lo = 0, hi = t->n - 1, c = t->comps, cubic = t->interp == cgltf_interpolation_type_cubic_spline, st = cubic ? 3 * c : c, off = cubic ? c : 0;
    if (time <= t->time[0]) { memcpy(out, t->val + off, c * 4); return; }
    if (time >= t->time[hi]) { memcpy(out, t->val + (size_t)hi * st + off, c * 4); return; }
    while (hi - lo > 1) { int mid = (lo + hi) / 2; if (t->time[mid] <= time) lo = mid; else hi = mid; }
    const float *a = t->val + (size_t)lo * st, *b = t->val + (size_t)hi * st; float dt = t->time[hi] - t->time[lo], u = dt > 0 ? (time - t->time[lo]) / dt : 0;
    memcpy(out, a + off, c * 4); if (t->interp == cgltf_interpolation_type_step) return;
    if (cubic) { float u2 = u * u, u3 = u2 * u; for (int i = 0; i < c; i++) out[i] = (2 * u3 - 3 * u2 + 1) * a[c + i] + dt * (u3 - 2 * u2 + u) * a[2 * c + i] + (3 * u2 - 2 * u3) * b[c + i] + dt * (u3 - u2) * b[i]; if (c == 4) qnorm(out); }
    else mixv(out, b, u, c);
}
static mat4 mul(const mat4 *a, const mat4 *b) { mat4 r; for (int c = 0; c < 4; c++) for (int i = 0; i < 4; i++) r.m[c * 4 + i] = a->m[i] * b->m[c * 4] + a->m[4 + i] * b->m[c * 4 + 1] + a->m[8 + i] * b->m[c * 4 + 2] + a->m[12 + i] * b->m[c * 4 + 3]; return r; }
static mat4 local(const struct trs *t) {
    float x = t->r[0], y = t->r[1], z = t->r[2], w = t->r[3], a = t->s[0], b = t->s[1], c = t->s[2];
    return (mat4){ { (1 - 2 * (y * y + z * z)) * a, 2 * (x * y + z * w) * a, 2 * (x * z - y * w) * a, 0, 2 * (x * y - z * w) * b, (1 - 2 * (x * x + z * z)) * b, 2 * (y * z + x * w) * b, 0,
        2 * (x * z + y * w) * c, 2 * (y * z - x * w) * c, (1 - 2 * (x * x + y * y)) * c, 0, t->t[0], t->t[1], t->t[2], 1 } };
}
void model_pose(struct model *m, const struct layer *l, int nl, const struct swing *sw, int ns) {
    memcpy(m->cur, m->base, m->nn * sizeof *m->cur);
    for (int i = 0; i < nl; i++) { if (l[i].clip < 0 || l[i].clip >= m->nclip || l[i].weight < .002) continue; const struct clip *c = &m->clip[l[i].clip];
        for (int q = 0; q < c->ntr; q++) { const struct track *t = &c->tr[q]; float v[4]; sample(t, (float)l[i].time, v); struct trs *n = &m->cur[t->node]; mixv(t->path == 0 ? n->t : t->path == 1 ? n->r : n->s, v, i ? (float)fmin(l[i].weight, 1) : 1, t->comps); } }
    for (int k = 0; k < m->nn; k++) { int i = m->order[k]; mat4 L = local(&m->cur[i]); m->world[i] = m->parent[i] < 0 ? L : mul(&m->world[m->parent[i]], &L);
        for (int q = 0; q < ns; q++) if (sw[q].node >= 0 && sw[q].node == i && fabs(sw[q].angle) > .001) { // turn about the side axis through the joint
            float c = cosf(sw[q].angle), s = sinf(sw[q].angle), *w = m->world[i].m, y = w[13], z = w[14];
            for (int j = 0; j < 4; j++) { float a = w[j * 4 + 1] - (j == 3 ? y : 0), b = w[j * 4 + 2] - (j == 3 ? z : 0); w[j * 4 + 1] = a * c - b * s + (j == 3 ? y : 0); w[j * 4 + 2] = a * s + b * c + (j == 3 ? z : 0); } } }
    for (int i = 0; i < m->nsk; i++) for (int j = 0; j < m->sk[i].n; j++) { mat4 ibm; if (m->sk[i].ibm) { memcpy(&ibm, m->sk[i].ibm + j * 16, 64); m->sk[i].mat[j] = mul(&m->world[m->sk[i].joint[j]], &ibm); } else m->sk[i].mat[j] = m->world[m->sk[i].joint[j]]; }
    for (int i = 0; i < m->npr; i++) { struct prim *p = &m->pr[i]; const float *M = m->world[p->node].m; float B[16];
        for (int v = 0; v < p->nv; v++) {
            if (p->skin >= 0) { memset(B, 0, sizeof B); for (int c = 0; c < 4; c++) { float w = p->wgt[v * 4 + c]; if (w > 0) { const float *J = m->sk[p->skin].mat[p->jnt[v * 4 + c]].m; for (int q = 0; q < 16; q++) B[q] += w * J[q]; } } M = B; }
            const float *a = p->pos + v * 3, *n = p->nrm ? p->nrm + v * 3 : NULL;
            for (int q = 0; q < 3; q++) { p->spos[v * 3 + q] = M[q] * a[0] + M[4 + q] * a[1] + M[8 + q] * a[2] + M[12 + q]; if (n) p->snrm[v * 3 + q] = M[q] * n[0] + M[4 + q] * n[1] + M[8 + q] * n[2]; } } }
}
static void project_bounds(struct model *m) {
    for (int q = 0; q < 3; q++) { m->lo[q] = 1e30; m->hi[q] = -1e30; }
    for (int i = 0; i < m->npr; i++) for (int v = 0; v < m->pr[i].nv; v++) for (int q = 0; q < 3; q++) { double x = m->pr[i].spos[v * 3 + q]; if (isfinite(x)) { m->lo[q] = fmin(m->lo[q], x); m->hi[q] = fmax(m->hi[q], x); } }
}
int model_draw(struct model *m, const double V[3][3], const double org[3], double k, double px, int maxn, uint32_t *buf, const double rim[3], double rimw, double shine, const double *tint, double *x0, double *y0, double *unit) {
    static float *zb; static uint8_t *cov, *ra; static int cap; double lx = 1e30, ly = 1e30, hx = -1e30, hy = -1e30;
    for (int i = 0; i < m->npr; i++) for (int v = 0; v < m->pr[i].nv; v++) { const float *a = m->pr[i].spos + v * 3; double p[3] = { a[0] - org[0], a[1] - org[1], a[2] - org[2] };
        double X = k * (V[0][0] * p[0] + V[0][1] * p[1] + V[0][2] * p[2]), Y = k * (V[1][0] * p[0] + V[1][1] * p[1] + V[1][2] * p[2]); if (!isfinite(X + Y)) continue; lx = fmin(lx, X); hx = fmax(hx, X); ly = fmin(ly, Y); hy = fmax(hy, Y); }
    if (hx < lx) return 0;
    double pad = rimw + 1.5, span = fmax(fmax(hx - lx, hy - ly) + 2 * pad, 4); if (span > 400) return 0;
    int n = (int)fmin(fmax(span * px, 32), maxn); double u = span / n, sc = k / u; lx -= pad; ly -= pad; *x0 = lx; *y0 = ly; *unit = u;
    if (cap < n * n) { cap = n * n; free(zb); free(cov); free(ra); zb = malloc(cap * sizeof *zb); cov = malloc(cap); ra = malloc(cap); }
    for (int i = 0; i < n * n; i++) { zb[i] = FLT_MAX; buf[i] = 0; }
    memset(cov, 0, n * n); memset(ra, 0, n * n);
    for (int i = 0; i < m->npr; i++) { const struct prim *p = &m->pr[i]; const struct tex *tx = p->tex >= 0 ? &m->tx[p->tex] : NULL;
        for (int t = 0; t < p->ni; t += 3) { float S[3][3], N[3][3] = { { 0 } }; const uint32_t *ix = p->idx + t;
            for (int c = 0; c < 3; c++) { const float *a = p->spos + ix[c] * 3, *b = p->snrm + ix[c] * 3; double q[3] = { a[0] - org[0], a[1] - org[1], a[2] - org[2] };
                for (int r = 0; r < 3; r++) { S[c][r] = (float)(sc * (V[r][0] * q[0] + V[r][1] * q[1] + V[r][2] * q[2])); if (p->nrm) N[c][r] = (float)(V[r][0] * b[0] + V[r][1] * b[1] + V[r][2] * b[2]); }
                S[c][0] -= (float)(lx / u); S[c][1] -= (float)(ly / u); }
            float ax = S[1][0] - S[0][0], ay = S[1][1] - S[0][1], bx = S[2][0] - S[0][0], by = S[2][1] - S[0][1], ar = ax * by - ay * bx; if (!(fabsf(ar) > 1e-7f) || !isfinite(ar)) continue;
            if (!p->nrm) { float az = S[1][2] - S[0][2], bz = S[2][2] - S[0][2], f[3] = { ay * bz - az * by, az * bx - ax * bz, ar }; for (int c = 0; c < 3; c++) memcpy(N[c], f, 12); }
            int xa = (int)fmaxf(0, floorf(fminf(S[0][0], fminf(S[1][0], S[2][0])))), xb = (int)fminf(n - 1, ceilf(fmaxf(S[0][0], fmaxf(S[1][0], S[2][0])))), ya = (int)fmaxf(0, floorf(fminf(S[0][1], fminf(S[1][1], S[2][1])))), yb = (int)fminf(n - 1, ceilf(fmaxf(S[0][1], fmaxf(S[1][1], S[2][1]))));
            for (int y = ya; y <= yb; y++) for (int x = xa; x <= xb; x++) {
                float qx = x + .5f - S[0][0], qy = y + .5f - S[0][1], w1 = (qx * by - qy * bx) / ar, w2 = (ax * qy - ay * qx) / ar, w0 = 1 - w1 - w2; if (w0 < 0 || w1 < 0 || w2 < 0) continue;
                float z = w0 * S[0][2] + w1 * S[1][2] + w2 * S[2][2]; int o = y * n + x; if (z >= zb[o]) continue;
                float c[4] = { p->base[0], p->base[1], p->base[2], p->base[3] };
                if (tx) { float U = w0 * p->uv[ix[0] * 2] + w1 * p->uv[ix[1] * 2] + w2 * p->uv[ix[2] * 2], W = w0 * p->uv[ix[0] * 2 + 1] + w1 * p->uv[ix[1] * 2 + 1] + w2 * p->uv[ix[2] * 2 + 1]; U -= floorf(U); W -= floorf(W);
                    int ux = (int)(U * tx->w), uy = (int)(W * tx->h); if (ux < 0) ux = 0; if (uy < 0) uy = 0; if (ux >= tx->w) ux = tx->w - 1; if (uy >= tx->h) uy = tx->h - 1;
                    const uint8_t *s = tx->px + (uy * tx->w + ux) * 4; for (int q = 0; q < 4; q++) c[q] *= s[q] / 255.f; }
                if (p->col) for (int q = 0; q < 4; q++) c[q] *= w0 * p->col[ix[0] * 4 + q] + w1 * p->col[ix[1] * 4 + q] + w2 * p->col[ix[2] * 4 + q];
                if (p->cutout && c[3] < .4f) continue;
                if (tint) { float g = .3f * c[0] + .59f * c[1] + .11f * c[2]; for (int q = 0; q < 3; q++) c[q] = (float)tint[q] * (.35f + .9f * g); }
                float nx = w0 * N[0][0] + w1 * N[1][0] + w2 * N[2][0], ny = w0 * N[0][1] + w1 * N[1][1] + w2 * N[2][1], nz = w0 * N[0][2] + w1 * N[1][2] + w2 * N[2][2], l = sqrtf(nx * nx + ny * ny + nz * nz) + 1e-9f; if (nz > 0) l = -l; nx /= l; ny /= l; nz /= l;
                float dif = fmaxf(0, -.30f * nx - .48f * ny - .82f * nz), h = fmaxf(0, -.23f * nx - .34f * ny - .91f * nz), li = p->unlit ? 1 : .42f + .13f * (1 - ny) + .62f * dif, sp = p->unlit ? 0 : powf(h, 40) * .22f * (float)shine; uint32_t v = 0xff000000u;
                for (int q = 0; q < 3; q++) { float a = c[q] * li + sp; a = a < 0 ? 0 : a > 1 ? 1 : a; v |= (uint32_t)(a * 255 + .5f) << (16 - 8 * q); }
                zb[o] = z; buf[o] = v; cov[o] = 1; } } }
    if (rimw > .05) { float R = (float)(rimw / u); int ri = (int)ceilf(R + 1); // light edge: stamp a disc on every border pixel
        for (int y = 0; y < n; y++) for (int x = 0; x < n; x++) { int o = y * n + x; if (!cov[o] || (x && y && x < n - 1 && y < n - 1 && cov[o - 1] && cov[o + 1] && cov[o - n] && cov[o + n])) continue;
            for (int j = -ri; j <= ri; j++) for (int i = -ri; i <= ri; i++) { int X = x + i, Y = y + j; if (X < 0 || Y < 0 || X >= n || Y >= n || cov[Y * n + X]) continue; float a = R + .5f - sqrtf((float)(i * i + j * j)); if (a <= 0) continue; int b = a >= 1 ? 255 : (int)(a * 255); if (b > ra[Y * n + X]) ra[Y * n + X] = b; } }
        for (int o = 0; o < n * n; o++) if (!cov[o] && ra[o]) buf[o] = (uint32_t)ra[o] << 24 | (uint32_t)(rim[0] * ra[o]) << 16 | (uint32_t)(rim[1] * ra[o]) << 8 | (uint32_t)(rim[2] * ra[o]); }
    return n;
}
