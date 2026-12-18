/* Private to ui.c. [0,cursor) undo, [cursor,end) redo, [end,used) pending.
 * Groups have matching byte counts at both ends for bidirectional traversal.
 * Blocks are disjoint and sorted by (slot, offset). No addresses on disk.
 * Slot 0 is the primary AppState; slots 1..target_cap-1 are aux plugins. */
#define UNDO_LIMIT (8u * 1024 * 1024)
typedef struct {
    u32 slot;
    u32 pad;
    usize offset;
    usize size;
} UndoBlock;

static usize undo_length(const u8 *p) {
    usize n;
    MemoryCopy(&n, p, sizeof n);
    return n;
}

static UndoBlock undo_block(const u8 *p) {
    UndoBlock b;
    MemoryCopy(&b, p, sizeof b);
    return b;
}

static void undo_clear(Undo *h) {
    h->used = h->end = h->cursor = h->owner = 0;
    h->slider = 0;
}

static int undo_history_uses_slot(const Undo *h, u32 slot) {
    for (usize p = 0; p < h->used;) {
        int pending = (p == h->end);
        usize len = undo_length(h->data + p);
        usize end = p + len;
        usize limit = pending ? end : end - sizeof(usize);
        p += sizeof(usize);
        while (p < limit) {
            UndoBlock b = undo_block(h->data + p);
            if (b.slot == slot) return 1;
            p += sizeof b + b.size;
        }
        p = end;
    }
    return 0;
}

static int undo_ensure_slot(Undo *h, int slot) {
    if (slot < 0 || slot >= UNDO_SLOTS_LIMIT) return 0;
    if (slot < h->target_cap) return 1;
    int next_cap = h->target_cap ? h->target_cap * 2 : 8;
    while (next_cap <= slot) next_cap *= 2;
    if (next_cap > UNDO_SLOTS_LIMIT) next_cap = UNDO_SLOTS_LIMIT;
    UndoTarget *grown = (UndoTarget *)os_mem_realloc(h->targets, (usize)next_cap * sizeof(*grown));
    if (!grown) os_abort();
    MemoryZero(grown + h->target_cap, (usize)(next_cap - h->target_cap) * sizeof(*grown));
    h->targets = grown;
    h->target_cap = next_cap;
    return 1;
}

void undo_bind_slot(App *a, i32 slot, void *state, usize size) {
    if (!a || !a->ui || slot < 0 || slot >= UNDO_SLOTS_LIMIT) return;
    Undo *h = &a->ui->undo;
    if (!state && slot >= h->target_cap) return;
    if (!undo_ensure_slot(h, slot)) return;
    UndoTarget *t = &h->targets[slot];
    if (slot == 0) {
        if (!state || size != t->size) undo_clear(h);
    } else {
        usize new_sz = state ? size : 0;
        if (t->size != new_sz && h->used > 0 && undo_history_uses_slot(h, (u32)slot)) {
            undo_clear(h);
        }
    }
    t->state = (u8 *)state;
    t->size = state ? size : 0;
}

void undo_bind(App *a, void *state, usize size) {
    undo_bind_slot(a, 0, state, size);
}

static void undo_reserve(Undo *h, usize n) {
    if (n <= h->capacity) return;
    h->capacity = Max(n, Min(2 * h->capacity + 256, 2 * UNDO_LIMIT));
    h->data = (u8 *)os_mem_realloc(h->data, h->capacity);
    if (!h->data) os_abort();
}

static int undo_find_slot(const Undo *h, const void *ptr, usize size, u32 *out_slot, usize *out_off) {
    if (!ptr || !size) return 0;
    uptr addr = (uptr)ptr;
    for (u32 s = 0; s < (u32)h->target_cap; ++s) {
        const UndoTarget *t = &h->targets[s];
        if (!t->state || t->size == 0) continue;
        uptr base = (uptr)t->state;
        if (addr >= base) {
            usize off = (usize)(addr - base);
            if (off < t->size && size <= t->size - off) {
                *out_slot = s;
                *out_off = off;
                return 1;
            }
        }
    }
    return 0;
}

/* Keep redo intact until there is an actual change. Drop oldest complete
 * groups on overflow. An oversized action invalidates the whole timeline. */
void undo_commit(App *a) {
    Undo *h = &a->ui->undo;
    h->owner = 0;
    h->slider = 0;
    if (h->used == h->end) return;
    usize start = h->cursor;
    usize write = start + sizeof(usize);
    for (usize p = h->end + sizeof(usize); p < h->used;) {
        UndoBlock b = undo_block(h->data + p);
        if (b.slot < (u32)h->target_cap && h->targets[b.slot].state &&
            b.offset + b.size <= h->targets[b.slot].size &&
            !MemoryMatch(h->data + p + sizeof b, h->targets[b.slot].state + b.offset, b.size)) {
            MemoryMove(h->data + write, h->data + p, sizeof b + b.size);
            write += sizeof b + b.size;
        }
        p += sizeof b + b.size;
    }
    h->used = h->end;
    if (write == start + sizeof(usize)) return;
    usize len = write + sizeof(usize) - start;
    MemoryCopy(h->data + start, &len, sizeof len);
    MemoryCopy(h->data + write, &len, sizeof len);
    usize skip = 0;
    while (start + len - skip > UNDO_LIMIT) skip += undo_length(h->data + skip);
    h->used = h->end = h->cursor = start + len - skip;
    if (skip) MemoryMove(h->data, h->data + skip, h->used);
}

static void undo_track(App *a, u64 owner, int slider, void *ptr, usize size) {
    Undo *h = &a->ui->undo;
    u32 slot = 0;
    usize off = 0;
    if (!undo_find_slot(h, ptr, size, &slot, &off)) return;
    if (h->owner != owner || slider != h->slider) undo_commit(a);
    h->owner = owner;
    h->slider = slider;
    u8 *target_state = h->targets[slot].state;
    usize stop = off + size;
    usize p = h->end + sizeof(usize);
    /* Insert only uncovered spans sorted by (slot, offset): first preimage wins. */
    while (off < stop) {
        usize next = stop;
        if (p < h->used) {
            UndoBlock b = undo_block(h->data + p);
            if (b.slot < slot) {
                p += sizeof b + b.size;
                continue;
            }
            if (b.slot == slot && b.offset <= off) {
                off = Max(off, b.offset + b.size);
                p += sizeof b + b.size;
                continue;
            }
            if (b.slot == slot) {
                next = Min(next, b.offset);
            }
        }
        UndoBlock b = { slot, 0, off, next - off };
        if (b.size > UNDO_LIMIT || h->used - h->end + sizeof b + b.size + 2 * sizeof(usize) > UNDO_LIMIT) {
            undo_clear(h);
            return;
        }
        if (h->used == h->end) h->used = p;
        usize bytes = sizeof b + b.size;
        undo_reserve(h, h->used + bytes + sizeof(usize));
        MemoryMove(h->data + p + bytes, h->data + p, h->used - p);
        MemoryCopy(h->data + p, &b, sizeof b);
        MemoryCopy(h->data + p + sizeof b, target_state + off, b.size);
        h->used += bytes;
        p += bytes;
        off = next;
        usize len = h->used - h->end;
        MemoryCopy(h->data + h->end, &len, sizeof len);
    }
}

void undo_push(App *a, void *ptr, usize size) {
    undo_track(a, 0, 0, ptr, size);
}

static void undo_shortcuts(App *a) {
    FrameInput *in = &a->input;
    if (!(in->modifiers & MODIFIER_CTRL) && !key_is_held(in, KEY_CTRL)) return;
    int y = key_went_down(in, 'y');
    if (!y && !key_went_down(in, 'z')) return;
    int redo = y || (in->modifiers & MODIFIER_SHIFT) || key_is_held(in, KEY_SHIFT);
    in->text_len = 0;
    a->ui->active = 0;
    undo_commit(a);
    Undo *h = &a->ui->undo;
    if (redo ? h->cursor == h->end : !h->cursor) return;
    usize start = h->cursor;
    if (!redo) start -= undo_length(h->data + start - sizeof(usize));
    usize end = start + undo_length(h->data + start);
    for (usize p = start + sizeof(usize); p < end - sizeof(usize);) {
        UndoBlock b = undo_block(h->data + p);
        p += sizeof b;
        if (b.slot < (u32)h->target_cap && h->targets[b.slot].state &&
            b.offset + b.size <= h->targets[b.slot].size) {
            u8 *dst = h->targets[b.slot].state;
            for (usize i = 0; i < b.size; i++) {
                u8 temp = h->data[p + i];
                h->data[p + i] = dst[b.offset + i];
                dst[b.offset + i] = temp;
            }
        }
        p += b.size;
    }
    h->cursor = redo ? end : start;
}

typedef struct {
    u64 magic;
    u32 slot_count;
    u32 reserved;
    u64 cursor;
    u64 end;
    u64 used;
    u64 owner;
    u64 slider;
} UndoHeader;

#define UNDO_MAGIC 0x554e444f03ULL

usize undo_save(App *a, void *dst, usize capacity) {
    Undo *h = &a->ui->undo;
    u32 active_slots = 0;
    for (int s = 0; s < h->target_cap; ++s) {
        if (h->targets[s].size > 0) active_slots = (u32)(s + 1);
    }
    UndoHeader header;
    MemoryZero(&header, sizeof header);
    header.magic = UNDO_MAGIC;
    header.slot_count = active_slots;
    header.cursor = h->cursor;
    header.end = h->end;
    header.used = h->used;
    header.owner = h->owner;
    header.slider = (u64)h->slider;
    usize sizes_bytes = (usize)active_slots * sizeof(u32);
    usize n = sizeof header + sizes_bytes + h->used;
    if (!dst) return n;
    if (capacity < n) return 0;
    MemoryCopy(dst, &header, sizeof header);
    u8 *out = (u8 *)dst + sizeof header;
    for (u32 s = 0; s < active_slots; ++s) {
        u32 sz = (u32)h->targets[s].size;
        MemoryCopy(out + (usize)s * sizeof(u32), &sz, sizeof(u32));
    }
    if (h->used) MemoryCopy(out + sizes_bytes, h->data, h->used);
    return n;
}

/* Validate every boundary before replacing the live history, including the
 * open group (which has no trailing length until committed). */
int undo_load(App *a, const void *src, usize size) {
    Undo *h = &a->ui->undo;
    if (!size && !src) {
        undo_clear(h);
        return 1;
    }
    UndoHeader v;
    if (!src || size < sizeof v) return 0;
    MemoryCopy(&v, src, sizeof v);
    if (v.magic != UNDO_MAGIC || v.reserved != 0 || v.slot_count > (u32)UNDO_SLOTS_LIMIT) {
        return 0;
    }
    usize sizes_bytes = (usize)v.slot_count * sizeof(u32);
    if (size - sizeof v < sizes_bytes) return 0;
    if (v.used != size - sizeof v - sizes_bytes ||
        v.cursor > v.end || v.end > UNDO_LIMIT || v.used < v.end ||
        v.used - v.end > UNDO_LIMIT - sizeof(usize) ||
        v.slider > 1 || (v.slider && !v.owner) || (v.owner && v.used == v.end)) {
        return 0;
    }
    const u8 *sizes_ptr = (const u8 *)src + sizeof v;
    for (u32 s = 0; s < v.slot_count; ++s) {
        u32 saved_sz = 0;
        MemoryCopy(&saved_sz, sizes_ptr + (usize)s * sizeof(u32), sizeof(u32));
        if ((int)s < h->target_cap && h->targets[s].state && saved_sz &&
            h->targets[s].size != (usize)saved_sz) {
            return 0;
        }
    }
    const u8 *data = sizes_ptr + sizes_bytes;
    for (usize p = 0; p < v.used;) {
        int pending = (p == v.end);
        if (v.used - p < sizeof(usize)) return 0;
        usize len = undo_length(data + p);
        if (len > v.used - p || len <= sizeof(usize) + sizeof(UndoBlock)) return 0;
        usize end = p + len;
        if (pending) {
            if (end != v.used) return 0;
        } else if (end > v.end || (p < v.cursor && end > v.cursor) ||
                   undo_length(data + end - sizeof(usize)) != len) {
            return 0;
        }
        usize limit = pending ? end : end - sizeof(usize);
        u32 prev_slot = 0;
        usize prev_off = 0;
        int has_prev = 0;
        p += sizeof(usize);
        while (p < limit) {
            if (limit - p < sizeof(UndoBlock)) return 0;
            UndoBlock b = undo_block(data + p);
            p += sizeof b;
            if (b.pad != 0 || b.slot >= v.slot_count || !b.size) return 0;
            u32 slot_sz_u32 = 0;
            MemoryCopy(&slot_sz_u32, sizes_ptr + (usize)b.slot * sizeof(u32), sizeof(u32));
            usize slot_sz = (usize)slot_sz_u32;
            if (b.offset >= slot_sz || b.size > slot_sz - b.offset || b.size > limit - p) return 0;
            if (has_prev) {
                if (b.slot < prev_slot || (b.slot == prev_slot && b.offset < prev_off)) return 0;
            }
            prev_slot = b.slot;
            prev_off = b.offset + b.size;
            has_prev = 1;
            p += b.size;
        }
        p = end;
    }
    if (v.slot_count > 0 && !undo_ensure_slot(h, (int)v.slot_count - 1)) return 0;
    undo_reserve(h, v.used + sizeof(usize));
    if (v.used) MemoryCopy(h->data, data, v.used);
    for (u32 s = 0; s < v.slot_count; ++s) {
        u32 saved_sz = 0;
        MemoryCopy(&saved_sz, sizes_ptr + (usize)s * sizeof(u32), sizeof(u32));
        if (!h->targets[s].state) h->targets[s].size = (usize)saved_sz;
    }
    h->used = v.used;
    h->end = v.end;
    h->cursor = v.cursor;
    h->owner = v.owner;
    h->slider = (int)v.slider;
    return 1;
}
