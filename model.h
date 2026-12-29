// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Lian (whirlybyte). Additional terms: see NOTICE
// Loads .glb/.gltf models with bones and animations and draws them with a small software rasteriser.
#pragma once
#include <stddef.h>
#include <stdint.h>
struct model;
struct layer { int clip; double time, weight; };   // later layers are blended over earlier ones
struct swing { int node; double angle; };          // extra turn of one bone about the model's side axis
struct model *model_load(const char *path, char *err, size_t errlen);
void model_free(struct model *m);
int model_clips(const struct model *m);
const char *model_clip_name(const struct model *m, int i);
double model_clip_len(const struct model *m, int i);
int model_nodes(const struct model *m);
const char *model_node_name(const struct model *m, int i);
int model_is_joint(const struct model *m, int i);
int model_find_clip(const struct model *m, const char *name);
int model_find_node(const struct model *m, const char *name);
void model_bounds(const struct model *m, double lo[3], double hi[3]); // of the pose at load time
void model_pose(struct model *m, const struct layer *l, int nl, const struct swing *s, int ns);
// view: rows are screen right, screen down, into the screen. origin: model point drawn at (0,0). k: model to cursor units.
// Fits the picture to the pose; returns its edge in pixels (0 if empty) and its placement in cursor units.
int model_draw(struct model *m, const double view[3][3], const double origin[3], double k, double px, int maxn, uint32_t *buf,
               const double rim[3], double rimwidth, double shine, const double *tint, double *x0, double *y0, double *unit);
