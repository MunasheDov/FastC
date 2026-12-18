/* Private to ui.c. [0,cursor) undo, [cursor,end) redo, [end,used) pending.
 * Groups have matching byte counts at both ends for bidirectional traversal.
 * Blocks are disjoint and sorted by state offset. No addresses on disk. */
#define UNDO_LIMIT (8u*1024*1024)
typedef struct { usize offset, size; } UndoBlock;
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
    h->used=h->end=h->cursor=h->owner=0;
    h->slider=0;
}
void undo_bind(App *a, void *state, usize size) {
    Undo *h=&a->ui->undo;
    if(!state || size!=h->size) undo_clear(h);
    h->state=state;
    h->size=state?size:0;
}
static void undo_reserve(Undo *h, usize n) {
    if(n<=h->capacity) return;
    h->capacity=Max(n, Min(2*h->capacity+256, 2*UNDO_LIMIT));
    h->data = (u8 *)os_mem_realloc(h->data, h->capacity);
    if (!h->data) os_abort();
}
/* Keep redo intact until there is an actual change. Drop oldest complete
 * groups on overflow. An oversized action invalidates the whole timeline. */
void undo_commit(App *a) {
    Undo *h=&a->ui->undo;
    if(!h->state) return;
    h->owner=0;
    h->slider=0;
    if(h->used==h->end) return;
    usize start=h->cursor, write=start+sizeof(usize);
    for(usize p=h->end+sizeof(usize);p<h->used;) {
        UndoBlock b=undo_block(h->data+p);
        if (!MemoryMatch(h->data + p + sizeof b, h->state + b.offset, b.size)) {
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
    Undo *h=&a->ui->undo;
    usize off=(usize)ptr-(usize)h->state;
    if(!h->state || !size || off>=h->size || size>h->size-off) return;
    if(h->owner!=owner || slider!=h->slider) undo_commit(a);
    h->owner=owner;
    h->slider=slider;
    usize stop=off+size, p=h->end+sizeof(usize);
    /* Insert only uncovered spans: the first preimage of each byte wins. */
    while(off<stop) {
        usize next=stop;
        if(p<h->used) {
            UndoBlock b=undo_block(h->data+p);
            if(b.offset<=off) {
                off=Max(off, b.offset+b.size);
                p+=sizeof b+b.size;
                continue;
            }
            next=Min(next, b.offset);
        }
        UndoBlock b={off, next-off};
        if(b.size>UNDO_LIMIT || h->used-h->end+sizeof b+b.size+2*sizeof(usize)>UNDO_LIMIT) {
            undo_clear(h);
            return;
        }
        if(h->used==h->end) h->used=p;
        usize bytes=sizeof b+b.size;
        undo_reserve(h, h->used+bytes+sizeof(usize));
        MemoryMove(h->data + p + bytes, h->data + p, h->used - p);
        MemoryCopy(h->data + p, &b, sizeof b);
        MemoryCopy(h->data + p + sizeof b, h->state + off, b.size);
        h->used += bytes;
        p += bytes;
        off = next;
        usize len = h->used - h->end;
        MemoryCopy(h->data + h->end, &len, sizeof len);
    }
}
void undo_push(App *a, void *ptr, usize size) { undo_track(a, 0, 0, ptr, size); }
static void undo_shortcuts(App *a) {
    FrameInput *in=&a->input;
    if(!(in->modifiers&MODIFIER_CTRL) && !key_is_held(in, KEY_CTRL)) return;
    int y=key_went_down(in, 'y');
    if(!y && !key_went_down(in, 'z')) return;
    int redo=y || (in->modifiers&MODIFIER_SHIFT) || key_is_held(in, KEY_SHIFT);
    in->text_len=0;
    a->ui->active=0;
    undo_commit(a);
    Undo *h=&a->ui->undo;
    if(!h->state || (redo?h->cursor==h->end:!h->cursor)) return;
    usize start=h->cursor;
    if(!redo) start-=undo_length(h->data+start-sizeof(usize));
    usize end=start+undo_length(h->data+start);
    for(usize p=start+sizeof(usize);p<end-sizeof(usize);) {
        UndoBlock b=undo_block(h->data+p);
        p+=sizeof b;
        for(usize i=0;i<b.size;i++) {
            u8 temp=h->data[p+i];
            h->data[p+i]=h->state[b.offset+i];
            h->state[b.offset+i]=temp;
        }
        p+=b.size;
    }
    h->cursor=redo?end:start;
}

typedef struct { u64 magic, size, cursor, end, used, owner, slider; } UndoHeader;
#define UNDO_MAGIC 0x554e444f01ULL
usize undo_save(App *a, void *dst, usize capacity) {
    Undo *h=&a->ui->undo;
    UndoHeader header={UNDO_MAGIC, h->size, h->cursor, h->end, h->used, h->owner, h->slider};
    usize n=sizeof header+h->used;
    if(!dst) return n;
    if(capacity<n) return 0;
    MemoryCopy(dst, &header, sizeof header);
    if (h->used) MemoryCopy((u8 *)dst + sizeof header, h->data, h->used);
    return n;
}
/* Validate every boundary before replacing the live history, including the
 * open group (which has no trailing length until committed). */
int undo_load(App *a, const void *src, usize size) {
    Undo *h=&a->ui->undo;
    if(!size && !src) {
        undo_clear(h);
        return 1;
    }
    UndoHeader v;
    if(!src || size<sizeof v) return 0;
    MemoryCopy(&v, src, sizeof v);
    if(v.magic!=UNDO_MAGIC || (h->state && h->size!=v.size) || v.used!=size-sizeof v ||
       v.cursor>v.end || v.end>UNDO_LIMIT || v.used<v.end || v.used-v.end>UNDO_LIMIT-sizeof(usize) ||
       v.slider>1 || (v.slider && !v.owner) || (v.owner && v.used==v.end)) return 0;
    const u8 *data=(const u8 *)src+sizeof v;
    for(usize p=0;p<v.used;) {
        int pending=p==v.end;
        if(v.used-p<sizeof(usize)) return 0;
        usize len=undo_length(data+p);
        if(len>v.used-p || len<=sizeof(usize)+sizeof(UndoBlock)) return 0;
        usize end=p+len;
        if(pending) { if(end!=v.used) return 0; }
        else if(end>v.end || (p<v.cursor && end>v.cursor) || undo_length(data+end-sizeof(usize))!=len) return 0;
        usize limit=pending?end:end-sizeof(usize), prev=0;
        p+=sizeof(usize);
        while(p<limit) {
            if(limit-p<sizeof(UndoBlock)) return 0;
            UndoBlock b=undo_block(data+p);
            p+=sizeof b;
            if(!b.size || b.offset<prev || b.offset>=v.size || b.size>v.size-b.offset || b.size>limit-p) return 0;
            prev=b.offset+b.size;
            p+=b.size;
        }
        p=end;
    }
    undo_reserve(h, v.used+sizeof(usize));
    if (v.used) MemoryCopy(h->data, data, v.used);
    h->size=v.size;
    h->used=v.used;
    h->end=v.end;
    h->cursor=v.cursor;
    h->owner=v.owner;
    h->slider=(int)v.slider;
    return 1;
}
