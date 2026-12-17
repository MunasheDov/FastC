/* Keyed, host-owned UI. Microui is only a command encoder here. */
#include "fastc.h"
#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>

#define UI_MAX_WIDGETS 1024
#define UI_MAX_SCOPES 64
#define UI_TEXT_BYTES 65536

typedef struct UINode {
    UIWidget w;
    unsigned long long key;
    char name[64];
    int parent, row, textbox, floating;
    int first_child, last_child, next_sibling;
    F32 natural[2];
    mu_Rect rect, clip;
    UISignal signal;
    F32 progress;
} UINode;
typedef struct {
    unsigned long long key;
    mu_Rect rect, clip;
    U32 flags;
    char name[64];
    char label[64];
} UICache;
typedef struct {
    U8 *state, *data;
    usize size, capacity, cursor, end, used;
    U64 owner;
    int slider;
} Undo;
struct UIStorage {
    Undo undo;
    mu_Context *ctx;
    AppRect overlays[1024];
    int overlay_count;
    UINode nodes[UI_MAX_WIDGETS];
    UICache previous[UI_MAX_WIDGETS];
    int count, previous_count, parent, depth, stack[UI_MAX_SCOPES];
    int sizes, text_used, valid_previous;
    UISize widths[UI_MAX_SCOPES], heights[UI_MAX_SCOPES];
    char strings[UI_TEXT_BYTES];
    unsigned long long active, focus, hover;
    int screen_w, screen_h;
};
#include "undo.h"
void fastc_register_bounds(App *app, void (*reg)(void *, usize)) {
    if (app && app->ui && reg) reg(app->ui, sizeof(*app->ui));
}
AppRect *app_rect(App *a,F32 x,F32 y,F32 w,F32 h,mu_Color color) {
    UIStorage *u=a->ui;
    if(!u || !u->count || u->overlay_count>=1024) return NULL;
    AppRect *r=&u->overlays[u->overlay_count++];
    *r=(AppRect){x,y,w,h,{color,color,color,color},{0},0,1};
    return r;
}
static void draw_range(UIStorage *u,int first,mu_Rect screen) {
    mu_Context *ctx=u->ctx;
    if(first==u->overlay_count || !screen.w || !screen.h) return;
    /* Match mu_push_command's alignment and strict capacity check. Text
     * commands may have reset the renderer clip to microui's default. */
    const int align=__alignof__(mu_Command);
    const int clip_size=(sizeof(mu_ClipCommand)+align-1)&~(align-1);
    const int size=(sizeof(mu_SDFCommand)+align-1)&~(align-1);
    if(ctx->command_list.idx+clip_size+size>=MU_COMMANDLIST_SIZE) return;
    mu_set_clip(ctx,screen);
    for(int i=first;i<u->overlay_count;i++) {
        AppRect *r=&u->overlays[i];
        if(!(r->w>0 && r->h>0)) continue;
        if(ctx->command_list.idx+size>=MU_COMMANDLIST_SIZE) break;
        mu_Command *cmd=mu_push_command(ctx,MU_COMMAND_SDF,size);
        cmd->sdf.rect=*r;
    }
}
UISize ui_px(F32 v) { UISize s = {UI_SIZE_PX,v}; return s; }
UISize ui_fill(void) { UISize s = {UI_SIZE_FILL,1}; return s; }
UISize ui_percent(F32 v) { UISize s = {UI_SIZE_PERCENT,v}; return s; }
UISize ui_text_size(void) { UISize s = {UI_SIZE_TEXT,0}; return s; }
UISize ui_children_size(void) { UISize s = {UI_SIZE_CHILDREN,0}; return s; }
static F32 positive(F32 x) { return x > 0 ? x : 0; }
static mu_Rect intersect(mu_Rect a, mu_Rect b) {
    int x=Max(a.x,b.x), y=Max(a.y,b.y);
    return mu_rect(x,y,Max(0,Min(a.x+a.w,b.x+b.w)-x),Max(0,Min(a.y+a.h,b.y+b.h)-y));
}
static int inside(mu_Rect r, F32 x, F32 y) { return x>=r.x && y>=r.y && x<r.x+r.w && y<r.y+r.h; }
static unsigned long long hash_key(unsigned long long seed, const char *s) {
    unsigned long long h=seed?seed:1469598103934665603ULL;
    h*=1099511628211ULL; /* Separate path components, including empty keys. */
    for (; s && *s; ++s) { h^=(U8)*s; h*=1099511628211ULL; }
    return h?h:1;
}
static void ui_fail(const char *message) { fprintf(stderr,"FastC UI: %s\n",message); abort(); }
static UINode *node(UIWidget *w) { return (UINode *)w; }
static UINode *build(App *app, const char *key, int row, int interactive) {
    UIStorage *u=app->ui;
    if (!u || !u->count) ui_fail("build outside an initialized frame");
    if (u->count>=UI_MAX_WIDGETS) ui_fail("widget capacity exceeded");
    UINode *n=&u->nodes[u->count++]; memset(n,0,sizeof(*n));
    UINode *parent=&u->nodes[u->parent];
    int index=u->count-1;
    if(parent->last_child) u->nodes[parent->last_child].next_sibling=index;
    else parent->first_child=index;
    parent->last_child=index;
    n->parent=u->parent; n->row=row; n->progress=-1;
    n->key=hash_key(u->nodes[u->parent].key,key);
    if(key) { size_t kl=strnlen(key,sizeof(n->name)-1); memcpy(n->name,key,kl); n->name[kl]='\0'; }
    n->w.width=row>=0?ui_children_size():ui_text_size();
    n->w.height=row>=0?ui_children_size():ui_text_size();
    n->w.gap=6; n->w.padding=interactive?6:0;
    n->w.color=mu_color(235,235,235,255); n->w.background=mu_color(55,59,66,255);
    if (interactive) n->w.flags=UI_INTERACTIVE|UI_DRAW_BACKGROUND;
    if (u->sizes) { n->w.width=u->widths[u->sizes-1]; n->w.height=u->heights[u->sizes-1]; }
    if (u->valid_previous && interactive) {
        n->signal.hovered=u->hover==n->key;
        n->signal.pressed=n->signal.hovered && mouse_button_went_down(&app->input,MOUSE_BUTTON_LEFT);
        if (n->signal.pressed) { u->active=n->key; u->focus=n->key; }
        n->signal.held=u->active==n->key && mouse_button_is_held(&app->input,MOUSE_BUTTON_LEFT);
        n->signal.clicked=n->signal.pressed;
    }
    return n;
}
static const char *format_text(App *a,const char *fmt,va_list ap) {
    UIStorage *u=a->ui; int left=UI_TEXT_BYTES-u->text_used;
    if (left<1) return "";
    char *p=u->strings+u->text_used;
    int n=vsnprintf(p,(size_t)left,fmt?fmt:"",ap);
    if (n<0) { *p=0; n=0; }
    u->text_used+=Min(n,left-1)+1; return p;
}
UIWidget *ui_column(App *a,const char *key) { UINode *n=build(a,key,0,0); return n?&n->w:NULL; }
UIWidget *ui_row(App *a,const char *key) { UINode *n=build(a,key,1,0); return n?&n->w:NULL; }
UIWidget *ui_label(App *a,const char *key,const char *fmt,...) {
    UINode *n=build(a,key,-1,0); if (!n) return NULL;
    va_list ap; va_start(ap,fmt); n->w.text=format_text(a,fmt,ap); va_end(ap); return &n->w;
}
UIWidget *ui_button(App *a,const char *key,const char *fmt,...) {
    UINode *n=build(a,key,-1,1); if (!n) return NULL;
    va_list ap; va_start(ap,fmt); n->w.text=format_text(a,fmt,ap); va_end(ap); return &n->w;
}
void ui_begin(App *a,UIWidget *w) {
    UIStorage *u=a->ui; if (!u || !w || u->depth>=UI_MAX_SCOPES) ui_fail("invalid or excessive widget scope");
    u->stack[u->depth++]=u->parent; u->parent=(int)(node(w)-u->nodes);
}
void ui_end(App *a) { UIStorage *u=a->ui; if (u && u->depth) u->parent=u->stack[--u->depth]; }
void ui_push_size(App *a,UISize w,UISize h) { UIStorage *u=a->ui; if(!u || u->sizes>=UI_MAX_SCOPES) ui_fail("size scope capacity exceeded"); { u->widths[u->sizes]=w; u->heights[u->sizes++]=h; } }
void ui_pop_size(App *a) { if(a->ui && a->ui->sizes) --a->ui->sizes; }
UISignal ui_signal(App *a,UIWidget *w) { UISignal s={0}; (void)a; return w && !(w->flags&UI_DISABLED)?node(w)->signal:s; }
B32 ui_clicked(App *a,UIWidget *w) { return ui_signal(a,w).clicked; }
static void widget_text(App *a,UIWidget *w,const char *fmt,...) {
    va_list ap; va_start(ap,fmt); w->text=format_text(a,fmt,ap); va_end(ap);
}
UIWidget *ui_checkbox(App *a,const char *key,B32 *v,const char *label) {
    UIWidget *w=&build(a,key,-1,1)->w;
    if(ui_clicked(a,w)) {
        undo_push(a,v,sizeof(*v)); *v=!*v; undo_commit(a);
        node(w)->signal.changed=1;
    }
    widget_text(a,w,"%s %s",*v?"[x]":"[ ]",label);
    return w;
}
UIWidget *ui_slider(App *a,const char *key,F32 *v,F32 low,F32 high) {
    UIWidget *w=&build(a,key,-1,1)->w;
    if (!a->ui->sizes) w->width=ui_px(180);
    UINode *n=node(w);
    if(n->signal.held || n->signal.pressed) {
        for(int i=0;i<a->ui->previous_count;i++) if(a->ui->previous[i].key==n->key) {
            mu_Rect r=a->ui->previous[i].rect;
            F32 t=r.w>0?(a->input.mouse_x-r.x)/(F32)r.w:0;
            F32 next=low+Clamp(0,t,1)*(high-low);
            if(next!=*v) {
                undo_track(a,n->key,1,v,sizeof(*v));
                n->signal.changed=1; *v=next;
            }
            break;
        }
    }
    widget_text(a,w,"%.2f",(double)*v);
    n->progress=high>low?Clamp(0,(*v-low)/(high-low),1):0; return w;
}
UIWidget *ui_progress(App *a,const char *key,F32 v) {
    UIWidget *w=ui_label(a,key,""); if(w) { w->flags|=UI_DRAW_BACKGROUND; w->width=ui_px(180); w->height=ui_px(20); node(w)->progress=Clamp(0,v,1); } return w;
}
void ui_focus(App *a,UIWidget *w) {
    a->ui->focus=w && node(w)->textbox && !(w->flags&UI_DISABLED)?node(w)->key:0;
}
UIWidget *ui_textbox(App *a,const char *key,char *buf,S32 cap) {
    if(!buf || cap<=0) ui_fail("textbox requires a buffer and positive capacity");
    int length=0; while(length<cap && buf[length]) length++;
    if(length==cap) ui_fail("textbox buffer is not terminated within capacity");
    UIWidget *w=ui_button(a,key,"%s",buf); if(!w) return NULL;
    if(!a->ui->sizes) w->width=ui_px(220);
    node(w)->textbox=1;
    int enabled=1;
    for(int i=0;i<a->ui->previous_count;i++) if(a->ui->previous[i].key==node(w)->key) { enabled=!(a->ui->previous[i].flags&UI_DISABLED); break; }
    if(a->ui->focus==node(w)->key && enabled) {
        int len=length;
        if((key_went_down(&a->input,KEY_BACKSPACE)||key_repeat(&a->input,KEY_BACKSPACE)) && len) {
            undo_track(a,node(w)->key,0,buf,cap);
            do { --len; } while(len && ((U8)buf[len]&0xc0)==0x80); buf[len]=0; node(w)->signal.changed=1;
        }
        U32 bytes=Min(a->input.text_len,(U32)HOST_TEXT_INPUT_MAX);
        for(U32 i=0;i<bytes;) {
            U8 ch=(U8)a->input.text[i];
            U32 size=ch<0x80?1:ch>=0xc2 && ch<=0xdf?2:ch>=0xe0 && ch<=0xef?3:ch>=0xf0 && ch<=0xf4?4:0;
            if(!size || ch<32 || ch==127) { i++; continue; }
            if(i+size>bytes) break;
            int valid=1;
            for(U32 j=1;j<size;j++) if(((U8)a->input.text[i+j]&0xc0)!=0x80) valid=0;
            if(size>=3) { U8 second=(U8)a->input.text[i+1]; if((ch==0xe0 && second<0xa0)||(ch==0xed && second>=0xa0)||(ch==0xf0 && second<0x90)||(ch==0xf4 && second>=0x90)) valid=0; }
            if(!valid) { i++; continue; }
            if(size>(U32)(cap-1-len)) break;
            if(!node(w)->signal.changed) undo_track(a,node(w)->key,0,buf,cap);
            memcpy(buf+len,a->input.text+i,size); len+=(int)size; i+=size; node(w)->signal.changed=1;
        }
        buf[len]=0; w->text=buf;
        if(key_went_down(&a->input,KEY_ENTER)) undo_commit(a);
        if(key_went_down(&a->input,KEY_ESCAPE)) a->ui->focus=0;
    } return w;
}
static mu_Font widget_font(const UIWidget *w) {
    return (w->flags&UI_MONO)?FONT_MONO_TAG:FONT_REGULAR_TAG;
}
static F32 intrinsic(App *a,int idx,int axis) {
    UINode *n=&a->ui->nodes[idx]; UISize s=axis?n->w.height:n->w.width;
    F32 text=0;
    if(n->w.text && (*n->w.text || n->textbox)) {
        int len=(int)strlen(n->w.text);
        if(axis) text=a->text.size;
        else if(a->host && a->host->measure_text)
            text=a->host->measure_text((S32)(usize)widget_font(&n->w),a->text.size,n->w.text,len);
        else text=len*a->text.size*((n->w.flags&UI_MONO)?FONT_MONO_ADVANCE:.55f);
    }
    F32 children=0; int count=0;
    for(int i=n->first_child;i;i=a->ui->nodes[i].next_sibling) {
        F32 v=intrinsic(a,i,axis);
        if(a->ui->nodes[i].w.flags&UI_FLOATING) continue;
        if(axis==(n->row?0:1)) children+=v; else children=Max(children,v); count++;
    }
    if(count>1 && axis==(n->row?0:1)) children+=(count-1)*positive(n->w.gap);
    F32 v=s.kind==UI_SIZE_PX?s.value:((s.kind==UI_SIZE_TEXT?text:Max(text,children))+2*positive(n->w.padding));
    n->natural[axis]=positive(v); return n->natural[axis];
}
static F32 resolve(UISize s,F32 natural,F32 available) {
    if(s.kind==UI_SIZE_PX) return positive(s.value);
    if(s.kind==UI_SIZE_PERCENT) return positive(available*s.value);
    if(s.kind==UI_SIZE_FILL) return positive(available);
    return natural;
}
static void layout(App *a,int idx,mu_Rect rect,mu_Rect clip) {
    UIStorage *u=a->ui; UINode *n=&u->nodes[idx]; n->rect=rect; n->clip=intersect(rect,clip);
    int pad=(int)positive(n->w.padding), axis=n->row?0:1, count=0, fills=0;
    mu_Rect inner=mu_rect(rect.x+pad,rect.y+pad,Max(0,rect.w-2*pad),Max(0,rect.h-2*pad));
    F32 available=axis?inner.h:inner.w, used=0;
    for(int i=n->first_child;i;i=u->nodes[i].next_sibling) {
        UINode *c=&u->nodes[i]; UISize s=axis?c->w.height:c->w.width;
        if(c->w.flags&UI_FLOATING) continue;
        count++; if(s.kind==UI_SIZE_FILL) fills++; else used+=resolve(s,c->natural[axis],available);
    }
    used+=Max(0,count-1)*positive(n->w.gap); F32 share=fills?positive(available-used)/fills:0, cursor=axis?inner.y-n->w.scroll_y:inner.x;
    for(int i=n->first_child;i;i=u->nodes[i].next_sibling) {
        UINode *c=&u->nodes[i];
        c->floating=n->floating || (c->w.flags&UI_FLOATING);
        if(c->w.flags&UI_FLOATING) {
            if(c->w.width.kind!=UI_SIZE_PX || c->w.height.kind!=UI_SIZE_PX)
                ui_fail("floating widgets require pixel width and height");
            layout(a,i,mu_rect(c->w.x,c->w.y,(int)c->natural[0],(int)c->natural[1]),u->nodes[0].clip);
            continue;
        }
        F32 w=resolve(c->w.width,c->natural[0],inner.w), h=resolve(c->w.height,c->natural[1],inner.h);
        if(axis==0 && c->w.width.kind==UI_SIZE_FILL) w=share;
        if(axis==1 && c->w.height.kind==UI_SIZE_FILL) h=share;
        mu_Rect r=mu_rect(axis?inner.x:(int)cursor,axis?(int)cursor:inner.y,(int)w,(int)h);
        layout(a,i,r,intersect(n->clip,inner)); cursor+=(axis?h:w)+positive(n->w.gap);
    }
}
void fastc_init(App *a,mu_Context *ctx,const HostAPI *host) {
    memset(a,0,sizeof(*a)); a->host=host; a->text.size=18; a->window.title="FastC";
    a->ui=(UIStorage *)calloc(1,sizeof(UIStorage)); if(!a->ui) ui_fail("allocation failed"); a->ui->ctx=ctx;
}
void fastc_reset_ui(App *a) { if(a->ui) { free(a->ui->undo.data); mu_Context *ctx=a->ui->ctx; memset(a->ui,0,sizeof(*a->ui)); a->ui->ctx=ctx; } }
void fastc_shutdown(App *a) { if(a->ui) free(a->ui->undo.data); free(a->ui); a->ui=NULL; }
void fastc_begin(App *a,FrameInput *in,Arena *arena) {
    (void)arena; if(in) a->input=*in; UIStorage *u=a->ui; if(!u) return;
    undo_shortcuts(a);
    u->valid_previous=u->previous_count>0 && !a->input.resized && u->screen_w==a->input.screen_w && u->screen_h==a->input.screen_h;
    u->hover=0;
    if(!u->valid_previous) u->active=0;
    if(u->valid_previous) for(int i=u->previous_count-1;i>=0;i--) {
        UICache *c=&u->previous[i];
        if((c->flags&UI_INTERACTIVE) && !(c->flags&UI_DISABLED) && inside(c->clip,a->input.mouse_x,a->input.mouse_y)) { u->hover=c->key; break; }
        if((c->flags&UI_FLOATING) && inside(c->clip,a->input.mouse_x,a->input.mouse_y)) break;
    }
    if(mouse_button_went_down(&a->input,MOUSE_BUTTON_LEFT)) { u->active=0; u->focus=u->hover;
        if(u->undo.owner) undo_commit(a); }
    u->overlay_count=0; u->count=1; u->parent=0; u->depth=u->sizes=u->text_used=0;
    memset(&u->nodes[0],0,sizeof(UINode)); u->nodes[0].key=1469598103934665603ULL;
    u->nodes[0].parent=-1; u->nodes[0].w.padding=10; u->nodes[0].w.gap=6; u->nodes[0].progress=-1;
}
FrameOutput fastc_end(App *a) {
    if(!(a->text.size>0)) a->text.size=18;
    FrameOutput out={0}; out.did_draw=1; out.want_continuous_redraw=1; out.font_px=a->text.size; out.window_title=a->window.title;
    out.window_size=a->window.size;
    UIStorage *u=a->ui; if(!u) return out;
    intrinsic(a,0,0); intrinsic(a,0,1);
    mu_Rect screen=mu_rect(0,0,Max(0,a->input.screen_w),Max(0,a->input.screen_h)); layout(a,0,screen,screen);
    mu_Context *ctx=u->ctx;
    if(ctx) { mu_begin(ctx); ctx->clip_stack.items[0]=screen; ctx->clip_stack.idx=1; mu_draw_rect(ctx,screen,mu_color(27,29,34,255)); }
    u->previous_count=0;
    /* Keep paint and reverse hit-test order identical. */
    for(int layer=0;layer<2;layer++) for(int i=1;i<u->count;i++) {
        UINode *n=&u->nodes[i];
        if(n->floating!=layer) continue;
        UICache *c=&u->previous[u->previous_count++]; c->key=n->key; c->rect=n->rect; c->clip=n->clip; c->flags=n->w.flags;
        memcpy(c->name,n->name,sizeof(c->name));
        c->label[0]='\0';
        if(n->w.text && *n->w.text) { size_t tl=strnlen(n->w.text,sizeof(c->label)-1); memcpy(c->label,n->w.text,tl); c->label[tl]='\0'; }
        if(n->w.flags&UI_DISABLED) { if(u->active==n->key) u->active=0; if(u->focus==n->key) u->focus=0; }
        if(n->signal.hovered && !(n->w.flags&UI_DISABLED)) out.want_hand_cursor=1;
        if(!ctx || n->clip.w<=0 || n->clip.h<=0) continue;
        mu_push_clip_rect(ctx,n->clip);
        mu_Color bg=n->w.background;
        if(n->signal.hovered && !(n->w.flags&UI_DISABLED)) { bg.r=(U8)Min(255,bg.r+20); bg.g=(U8)Min(255,bg.g+20); bg.b=(U8)Min(255,bg.b+20); }
        if(n->w.flags&UI_DRAW_BACKGROUND) mu_draw_rect(ctx,n->rect,bg);
        if(n->progress>=0) { mu_Rect r=n->rect; r.w=(int)(r.w*n->progress); mu_draw_rect(ctx,r,mu_color(55,112,165,255)); }
        if(n->w.text && *n->w.text) mu_draw_text(ctx,widget_font(&n->w),n->w.text,-1,mu_vec2(n->rect.x+(int)n->w.padding,n->rect.y+(int)n->w.padding),n->w.color);
        if(n->textbox && u->focus==n->key) {
            mu_Rect line=n->rect;
            line.y+=line.h-2; line.h=2;
            mu_draw_rect(ctx,line,mu_color(100,185,255,255));
        }
        if(n->w.custom_draw) {
            int first=u->overlay_count;
            n->w.custom_draw(a,n->rect,n->w.draw_data);
            draw_range(u,first,n->clip);
            u->overlay_count=first;
            mu_set_clip(ctx,screen);
        }
        mu_pop_clip_rect(ctx);
    }
    if(ctx) { draw_range(u,0,screen); mu_pop_clip_rect(ctx); mu_end(ctx); }
    u->count=0;
    if(mouse_button_went_up(&a->input,MOUSE_BUTTON_LEFT) || !mouse_button_is_held(&a->input,MOUSE_BUTTON_LEFT)) u->active=0;
    if(u->undo.owner && u->undo.owner!=(u->undo.slider?u->active:u->focus)) undo_commit(a);
    if(!u->undo.owner && !mouse_button_is_held(&a->input,MOUSE_BUTTON_LEFT)) undo_commit(a);
    u->screen_w=a->input.screen_w; u->screen_h=a->input.screen_h;
    return out;
}

int fastc_widget_count(const App *a) {
    return (a && a->ui) ? a->ui->previous_count : 0;
}

int fastc_widget_at(const App *a, int idx, const char **name, const char **label,
                    mu_Rect *rect, mu_Rect *clip, U32 *flags) {
    if (!a || !a->ui || idx < 0 || idx >= a->ui->previous_count) return 0;
    const UICache *c = &a->ui->previous[idx];
    if (name)  *name  = c->name;
    if (label) *label = c->label;
    if (rect)  *rect  = c->rect;
    if (clip)  *clip  = c->clip;
    if (flags) *flags = c->flags;
    return 1;
}

int fastc_find_widget_center(const App *a, const char *query, int *out_x, int *out_y) {
    if (!a || !a->ui || !query || !query[0]) return 0;
    const UIStorage *u = a->ui;
    for (int pass = 0; pass < 2; pass++) {
        for (int i = u->previous_count - 1; i >= 0; i--) {
            const UICache *c = &u->previous[i];
            if (!(c->flags & UI_INTERACTIVE) || (c->flags & UI_DISABLED)) continue;
            if (c->clip.w <= 0 || c->clip.h <= 0) continue;
            const char *cand = pass == 0 ? c->name : c->label;
            if (cand[0] && strcmp(cand, query) == 0) {
                if (out_x) *out_x = c->clip.x + c->clip.w / 2;
                if (out_y) *out_y = c->clip.y + c->clip.h / 2;
                return 1;
            }
        }
    }
    return 0;
}
