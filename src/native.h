// SPDX-License-Identifier: MIT
// Copyright 2026 DoubleDensity <doubledense@gmail.com>
#ifndef FACET_NATIVE_H
#define FACET_NATIVE_H
#include <stdint.h>
struct facet;
struct facet_mesh;
struct facet_vertex;
struct facet_metrics;
struct facet_quad { float points[4][3]; uint8_t color[4]; };
struct facet_index_batch { uint32_t base, count; const uint16_t *indices; };
int facet_mesh_create(struct facet *, const struct facet_quad *, uint32_t count,
                      const float offset[3], struct facet_mesh **out, uint32_t *base);
void facet_mesh_destroy(struct facet *, struct facet_mesh *);
int facet_scene(struct facet *, const struct facet_vertex *, uint32_t count,
                const struct facet_index_batch *, uint32_t batches, const float matrix[16],
                struct facet_metrics *);
struct facet_vertex { float position[4], color[4]; };
struct facet *facet_open(uint32_t *width, uint32_t *height);
struct facet_metrics { double construct_ms, submit_ms, completion_ms, present_ms; uint32_t draws, index_upload_bytes; };
uint32_t facet_vertex_capacity(void);
uint32_t facet_indexed_capacity(void);
int facet_read_input(struct facet *, unsigned char *bytes, uint32_t capacity);
int facet_frame(struct facet *, const struct facet_vertex *, uint32_t count, struct facet_metrics *);
int facet_close(struct facet *);
double facet_cpu_seconds(void);
#endif
