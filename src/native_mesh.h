// SPDX-License-Identifier: MIT
/* Private retained geometry implementation, included after the native BO helpers. */
struct mesh_vertex { float position[3]; uint8_t color[4]; };
_Static_assert(sizeof(struct mesh_vertex) == 16, "packed mesh vertex");

static int mesh_storage(struct facet *f, uint32_t vertices)
{
    uint64_t bytes = (uint64_t)vertices * sizeof(struct mesh_vertex);
    if (bytes <= f->meshes.size) return 0;
    uint64_t grown = f->meshes.size ? f->meshes.size * 2u : 1024u * 1024u;
    const uint64_t maximum = (uint64_t)MESH_WINDOWS * MESH_WINDOW_VERTICES * sizeof(struct mesh_vertex);
    if (grown < bytes) grown = bytes;
    if (grown > maximum) grown = maximum;
    if (bytes > maximum) return -E2BIG;
    struct poulsback_frame_bo next = {0};
    int ret = alloc_bo(f, POULSBACK_BO_CLASS_GENERAL, grown, &next);
    if (ret) return ret;
    /* All submissions have completed; offsets survive a backing-store move. */
    if (f->meshes.size) memcpy(next.map, f->meshes.map, (size_t)f->meshes.size);
    free_bo(f, &f->meshes);
    f->meshes = next;
    return 0;
}

int facet_mesh_create(struct facet *f, const struct facet_quad *quads, uint32_t count,
                      const float offset[3], struct facet_mesh **out, uint32_t *base)
{
    if (f->lost) return -EIO;
    if (!count || count > MESH_WINDOWS * MESH_WINDOW_VERTICES / 4u) return -EINVAL;
    for (unsigned k = 0; k < 3; ++k)
        if (!isfinite(offset[k])) return -EINVAL;
    for (uint32_t q = 0; q < count; ++q)
        for (unsigned v = 0; v < 4; ++v)
            for (unsigned k = 0; k < 3; ++k)
                if (!isfinite(quads[q].points[v][k] + offset[k])) return -EINVAL;
    uint32_t needed = count * 4u;
    if (!f->mesh_blocks) {
        f->mesh_blocks = calloc(1, sizeof(*f->mesh_blocks));
        if (!f->mesh_blocks) return -ENOMEM;
        f->mesh_blocks->count = MESH_WINDOWS * MESH_WINDOW_VERTICES;
    }
    struct facet_mesh *block = f->mesh_blocks;
    while (block && (block->used || block->count < needed)) block = block->next;
    if (!block) return -ENOSPC;
    struct facet_mesh *remaining = NULL;
    if (block->count > needed) {
        remaining = calloc(1, sizeof(*remaining));
        if (!remaining) return -ENOMEM;
        remaining->base = block->base + needed;
        remaining->count = block->count - needed;
        remaining->next = block->next;
    }
    int ret = mesh_storage(f, block->base + needed);
    if (ret) { free(remaining); return ret; }
    if (remaining) block->next = remaining;
    block->count = needed;
    block->used = true;
    struct mesh_vertex *destination = (struct mesh_vertex *)f->meshes.map + block->base;
    for (uint32_t q = 0; q < count; ++q) {
        for (unsigned v = 0; v < 4; ++v) {
            struct mesh_vertex vertex;
            for (unsigned k = 0; k < 3; ++k)
                vertex.position[k] = quads[q].points[v][k] + offset[k];
            memcpy(vertex.color, quads[q].color, 4);
            *destination++ = vertex;
        }
    }
    *out = block;
    *base = block->base;
    return 0;
}

void facet_mesh_destroy(struct facet *f, struct facet_mesh *mesh)
{
    if (f->lost) return;
    mesh->used = false;
    for (struct facet_mesh *block = f->mesh_blocks; block && block->next;) {
        if (!block->used && !block->next->used) {
            struct facet_mesh *next = block->next;
            block->count += next->count;
            block->next = next->next;
            free(next);
        } else block = block->next;
    }
}

static int mesh_program(struct facet *f)
{
    if (f->mesh_code.instruction_count) return 0;
    struct sgx535_vertex_instruction code[16] = {0};
    for (unsigned row = 0; row < 4; ++row) {
        for (unsigned axis = 0; axis < 3; ++axis) {
            unsigned i = row * 3u + axis;
            code[i].opcode = SGX535_VERTEX_MAD;
            code[i].output = axis == 2 ? (int)row : -1;
            code[i].source[0] = (struct sgx535_vertex_source){.kind = SGX535_VERTEX_ATTRIBUTE, .index = axis};
            code[i].source[1] = (struct sgx535_vertex_source){.kind = SGX535_VERTEX_CONSTANT, .index = 1u + axis * 4u + row};
            code[i].source[2] = axis ?
                (struct sgx535_vertex_source){.kind = SGX535_VERTEX_VALUE, .index = i - 1u} :
                (struct sgx535_vertex_source){.kind = SGX535_VERTEX_CONSTANT, .index = 13u + row};
        }
        code[12u + row].opcode = SGX535_VERTEX_UNORM8 + row;
        code[12u + row].output = 4u + row;
        code[12u + row].source[0] = (struct sgx535_vertex_source){.kind = SGX535_VERTEX_ATTRIBUTE, .index = 3};
    }
    return sgx535_vertex_encode(code, 16, 8, &f->mesh_code) == SGX535_VERTEX_OK ? 0 : -EOPNOTSUPP;
}

static int mesh_draw(struct facet *f, const struct facet_index_batch *batches,
                      uint32_t count, const float matrix[16])
{
    f->index_upload_bytes = 0;
    if (!count) return 0;
    if (count > MESH_WINDOWS || !matrix) return -EINVAL;
    uint32_t constants[17] = {0};
    for (unsigned i = 0; i < 16; ++i) {
        if (!isfinite(matrix[i])) return -EINVAL;
        constants[i + 1u] = bits(matrix[i]);
    }
    uint64_t bytes = 0;
    for (uint32_t b = 0; b < count; ++b) {
        const struct facet_index_batch *batch = &batches[b];
        if (!batch->count || batch->count % 3 || batch->count > 0x3fffffu ||
            batch->base % MESH_WINDOW_VERTICES || batch->base >= MESH_WINDOWS * MESH_WINDOW_VERTICES)
            return -EINVAL;
        bytes += (uint64_t)batch->count * sizeof(uint16_t);
    }
    if (bytes > SIZE_MAX) return -E2BIG;
    bool unchanged = count == f->cached_batches && bytes == f->index_shadow_bytes;
    size_t compared = 0;
    for (uint32_t b = 0; b < count && unchanged; ++b) {
        const struct facet_index_batch *batch = &batches[b];
        size_t size = (size_t)batch->count * sizeof(uint16_t);
        unchanged = batch->base == f->cached_indices[b].base &&
            batch->count == f->cached_indices[b].count &&
            !memcmp((uint8_t *)f->index_shadow + compared, batch->indices, size);
        compared += size;
    }
    if (!unchanged) {
        for (uint32_t b = 0; b < count; ++b) {
            const struct facet_index_batch *batch = &batches[b];
            for (uint32_t i = 0; i < batch->count; ++i)
                if (((uint64_t)batch->base + batch->indices[i] + 1u) * sizeof(struct mesh_vertex) > f->meshes.size)
                    return -EINVAL;
        }
        f->cached_batches = 0;
        if (bytes != f->index_shadow_bytes) {
            void *next = realloc(f->index_shadow, (size_t)bytes);
            if (!next) return -ENOMEM;
            f->index_shadow = next;
            f->index_shadow_bytes = (size_t)bytes;
        }
    }
    int ret = mesh_program(f);
    if (ret) return ret;
    if (bytes > f->indices.size) {
        struct poulsback_frame_bo next = {0};
        ret = alloc_bo(f, POULSBACK_BO_CLASS_GENERAL, bytes, &next);
        if (ret) return ret;
        free_bo(f, &f->indices);
        f->indices = next;
    }
    struct poulsback_frame_gpu_program program = {
        .id = 2, .words = f->mesh_code.words,
        .instruction_count = f->mesh_code.instruction_count, .temps = f->mesh_code.temps};
    struct poulsback_frame_gpu_draw draw = {
        .program = &program, .element_count = 1,
        .constants = constants, .constant_count = 17, .color = true,
        .index_handle = f->indices.handle};
    poulsback_frame_shape shape = f->shape;
    shape.mesh.scene.foreground.interpolation = SGX535_VARYING_SMOOTH;
    uint64_t offset = 0;
    for (uint32_t b = 0; b < count; ++b) {
        const struct facet_index_batch *batch = &batches[b];
        size_t size = (size_t)batch->count * sizeof(uint16_t);
        if (!unchanged) {
            memcpy((uint8_t *)f->indices.map + offset, batch->indices, size);
            memcpy((uint8_t *)f->index_shadow + offset, batch->indices, size);
            f->cached_indices[b].base = batch->base;
            f->cached_indices[b].count = batch->count;
            f->index_upload_bytes += (uint32_t)size;
        }
        draw.count = batch->count;
        draw.index_address = f->indices.gpu_va + offset;
        draw.element[0] = (struct poulsback_frame_gpu_element){
            f->meshes.handle, f->meshes.gpu_va + (uint64_t)batch->base * sizeof(struct mesh_vertex),
            4, sizeof(struct mesh_vertex)};
        ret = poulsback_frame_draw_gpu(f->writer, &shape, &draw);
        if (ret) return ret;
        offset += size;
    }
    f->cached_batches = count;
    return 0;
}
