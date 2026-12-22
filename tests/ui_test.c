#include "os.h"
#include <assert.h>
#define DRAW_STREAM_OPS
#include "fastc.h"
#include "oklab.h"
#include "guest_ipc.h"
extern int  fastc_ui_duplicate_count(const App *a);
extern int  fastc_find_widget_center(const App *a, const char *query, int *out_x, int *out_y);
extern void fastc_ui_state_save(const App *a, UIStateSnapshot *out);
extern void fastc_ui_state_restore(App *a, const UIStateSnapshot *in);
extern void fastc_invalidate_ui_cache(App *a);
static char g_ui_test_clip[512];
static void ui_test_set_clipboard(const char *text) {
    if (!text) {
        g_ui_test_clip[0] = '\0';
        return;
    }
    s8_copy_z(s8_from_cstr(text), g_ui_test_clip, sizeof(g_ui_test_clip));
}
static UIWidget *scene(App *a) {
    UIWidget *col=ui_column(a, "column");
    col->width=ui_fill();
    ui_begin(a, col);
    UIWidget *row=ui_row(a, "row");
    row->width=ui_fill();
    ui_begin(a, row);
    ui_push_size(a, ui_fill(), ui_px(32));
    UIWidget *b=ui_button(a, "button", "Button %d", 1);
    ui_button(a, "other", "Other");
    ui_pop_size(a);
    ui_end(a);
    ui_end(a);
    return b;
}
static void paint_copied_ctx(App *a, DrawRect bounds, void *data) {
    (void)bounds;
    const i32 *vals = (const i32 *)data;
    assert(vals && vals[0] == 1337 && vals[1] == 42);
    app_rect(a, 0, 0, 10, 10, draw_color(7, 8, 9, 255));
}
static void blit_child_stream_cb(App *a, DrawRect bounds, void *data) {
    const DrawStream *child = *(const DrawStream *const *)data;
    ui_blit_draw_stream(a, bounds, child);
}
static void paint(App *a, DrawRect bounds, void *data) {
    assert(bounds.x==10 && bounds.y==10 && bounds.w==147 && bounds.h==32);
    (*(int *)data)++;
    assert(app_rect(a, 0, 0, 320, 240, draw_color(1, 2, 3, 255)));
}
static UIWidget *ro_textbox(App *a, const char *text) {
    UIWidget *w = ui_textbox_readonly(a, "ro", text);
    w->flags |= UI_MONO;
    w->width = ui_px(300);
    w->height = ui_px(28);
    return w;
}
static void shortcut(App *a, int key, int shift) {
    FrameInput in={0};
    in.screen_w=320;
    in.screen_h=240;
    in.modifiers=MODIFIER_CTRL|(shift?MODIFIER_SHIFT:0);
    in.keys_went_down[key/32]=1u<<(key%32);
    fastc_begin(a, &in, NULL);
    fastc_end(a);
}
static void history(void) {
    App app, *a=&app;
    fastc_init(a, NULL, NULL);
    struct State { int x, y, z; f32 value; char text[8]; b32 check; } s={0};
    undo_bind(a, &s, sizeof s);
    undo_push(a, &s.y, sizeof s.y);
    s.y=2;
    undo_push(a, &s.x, 2*sizeof(int));
    s.x=1;
    usize bytes=undo_save(a, NULL, 0);
    undo_push(a, &s, sizeof(int));
    s.x=3;
    assert(undo_save(a, NULL, 0)==bytes);
    undo_push(a, &s.z, sizeof s.z);
    undo_commit(a);
    s.z=42;
    shortcut(a, 'z', 0);
    assert(!s.x && !s.y && s.z==42);
    undo_push(a, &s.x, sizeof s.x);
    undo_commit(a); /* no-op preserves redo */
    u8 snapshot[256];
    bytes=undo_save(a, NULL, 0);
    assert(bytes<sizeof snapshot && !undo_save(a, snapshot, bytes-1));
    assert(undo_save(a, snapshot, bytes)==bytes);
    fastc_reset_ui(a);
    undo_bind(a, &s, sizeof s);
    shortcut(a, 'y', 0);
    assert(!s.x);
    fastc_reset_ui(a);
    assert(undo_load(a, snapshot, bytes));
    undo_bind(a, &s, sizeof s);
    assert(!undo_load(a, snapshot, bytes-1));
    snapshot[bytes-1]^=1;
    assert(!undo_load(a, snapshot, bytes));
    shortcut(a, 'z', 1);
    assert(s.x==3 && s.y==2 && s.z==42);
    shortcut(a, 'z', 0);
    undo_push(a, &s.y, sizeof s.y);
    s.y=4;
    undo_commit(a);
    shortcut(a, 'y', 0);
    assert(!s.x && s.y==4);
    FrameInput in={0};
    in.screen_w=320;
    in.screen_h=240;
    fastc_begin(a, &in, NULL);
    ui_focus(a, ui_textbox(a, "t", s.text, sizeof s.text));
    fastc_end(a);
    in.text_len=1;
    for(int i=0;i<2;i++) {
        in.text[0]='a'+i;
        fastc_begin(a, &in, NULL);
        ui_textbox(a, "t", s.text, sizeof s.text);
        fastc_end(a);
    }
    assert(s.text[1]=='b');
    shortcut(a, 'z', 0);
    assert(!s.text[0]);
    shortcut(a, 'y', 0);
    assert(s.text[1]=='b');
    in.text_len=0;
    in.mouse_y=20;
    for(int i=0;i<4;i++) {
        in.mouse_x=10+i*45;
        in.mouse_went_down=i==1?2:0;
        in.mouse_held=i==1 || i==2?2:0;
        in.mouse_went_up=i==3?2:0;
        fastc_begin(a, &in, NULL);
        ui_slider(a, "s", &s.value, 0, 1);
        fastc_end(a);
    }
    assert(s.value==.5f);
    shortcut(a, 'z', 0);
    assert(!s.value);
    shortcut(a, 'y', 0);
    assert(s.value==.5f);
    in.mouse_x=15;
    in.mouse_went_up=0;
    for(int i=0;i<2;i++) {
        in.mouse_went_down=i*2;
        fastc_begin(a, &in, NULL);
        ui_checkbox(a, "c", &s.check, "check");
        fastc_end(a);
    }
    assert(s.check);
    shortcut(a, 'z', 0);
    assert(!s.check);
    assert(undo_load(a, NULL, 0));
    shortcut(a, 'y', 0);
    assert(!s.check);
    fastc_shutdown(a);
}
static void two_tree_identity(void) {
    App app, *a = &app;
    fastc_init(a, NULL, NULL);
    FrameInput in = {0};
    in.screen_w = 320;
    in.screen_h = 240;

    /* 1. Stable appearance inherits lifetime; conditional insertion before sibling preserves sibling lifetime. */
    fastc_begin(a, &in, NULL);
    UIHandle h_ok1 = ui_handle(a, ui_button(a, "ok", "OK"));
    UIHandle h_cancel1 = ui_handle(a, ui_button(a, "cancel", "Cancel"));
    assert(h_ok1.id && h_cancel1.id && h_ok1.id != h_cancel1.id);
    assert(ui_handle_alive(a, h_ok1) && ui_handle_alive(a, h_cancel1));
    fastc_end(a);

    b32 extra = 0;
    fastc_begin(a, &in, NULL);
    UIHandle h_ok2 = ui_handle(a, ui_button(a, "ok", "OK"));
    UIHandle h_extra = ui_handle(a, ui_checkbox(a, "extra", &extra, "Extra"));
    UIHandle h_cancel2 = ui_handle(a, ui_button(a, "cancel", "Cancel"));
    assert(h_ok2.id == h_ok1.id && h_cancel2.id == h_cancel1.id);
    assert(h_extra.id != h_ok1.id && h_extra.id != h_cancel1.id);
    fastc_end(a);

    /* 2. Reordered siblings still match prior nodes via wrapped scan. */
    fastc_begin(a, &in, NULL);
    UIHandle h_cancel3 = ui_handle(a, ui_button(a, "cancel", "Cancel"));
    UIHandle h_ok3 = ui_handle(a, ui_button(a, "ok", "OK"));
    assert(h_cancel3.id == h_cancel1.id && h_ok3.id == h_ok1.id);
    assert(!ui_handle_alive(a, h_extra));
    fastc_end(a);

    /* 3. Disappearance clears focus and recreation mints a fresh lifetime (no stale focus leak). */
    char buf[16] = "";
    fastc_begin(a, &in, NULL);
    UIWidget *tb1 = ui_textbox(a, "name", buf, sizeof(buf));
    UIHandle h_tb1 = ui_handle(a, tb1);
    ui_focus(a, tb1);
    fastc_end(a);

    /* Frame where textbox disappears. */
    fastc_begin(a, &in, NULL);
    ui_label(a, "gone", "Gone");
    fastc_end(a);
    assert(!ui_handle_alive(a, h_tb1));

    /* Frame where textbox with identical key reappears while typing 'z': must NOT receive 'z'! */
    in.text_len = 1;
    in.text[0] = 'z';
    fastc_begin(a, &in, NULL);
    UIWidget *tb2 = ui_textbox(a, "name", buf, sizeof(buf));
    UIHandle h_tb2 = ui_handle(a, tb2);
    assert(h_tb2.id != h_tb1.id && buf[0] == '\0');
    fastc_end(a);
    in.text_len = 0;

    /* 4. Kind mismatch with same local key mints fresh lifetime; same key in different parents stay distinct. */
    fastc_begin(a, &in, NULL);
    UIHandle h_btn_same = ui_handle(a, ui_button(a, "name", "Now Button"));
    assert(h_btn_same.id != h_tb2.id);
    UIWidget *p1 = ui_row(a, "p1");
    ui_begin(a, p1);
    UIHandle h_p1_item = ui_handle(a, ui_button(a, "item", "Item"));
    ui_end(a);
    UIWidget *p2 = ui_row(a, "p2");
    ui_begin(a, p2);
    UIHandle h_p2_item = ui_handle(a, ui_button(a, "item", "Item"));
    ui_end(a);
    assert(h_p1_item.id != h_p2_item.id && fastc_ui_duplicate_count(a) == 0);
    fastc_end(a);

    /* 5. Duplicate sibling key under same parent is diagnosed cleanly. */
    fastc_begin(a, &in, NULL);
    ui_button(a, "dup", "First");
    ui_button(a, "dup", "Second");
    assert(fastc_ui_duplicate_count(a) == 1);
    fastc_end(a);

    fastc_shutdown(a);
}

static void large_canvas_draw(App *app, DrawRect bounds, void *data) {
    (void)data;
    DrawColor fill = draw_color(40, 80, 120, 255);
    DrawColor fg = draw_color(240, 240, 240, 255);
    for (int i = 0; i < 3000; ++i) {
        assert(app_rect(app, (f32)(bounds.x + (i % 100)), (f32)(bounds.y + (i / 100)), 2, 2, fill) != NULL);
    }
    for (int i = 0; i < 500; ++i) {
        app_text(app, (f32)(bounds.x + 4), (f32)(bounds.y + 4), bounds, fg, 0, "file_%d.c", i);
    }
}

int main(void) {
    history();
    two_tree_identity();
    static DrawStream ds;
    draw_stream_init(&ds);
    App a;
    fastc_init(&a, &ds, NULL);
    assert(a.text.size==18);
    FrameInput in={0};
    in.screen_w=320;
    in.screen_h=240;
    in.mouse_x=20;
    in.mouse_y=20;
    fastc_begin(&a, &in, NULL);
    UIWidget *b=scene(&a);
    assert(!ui_signal(&a, b).hovered);
    fastc_end(&a);
    int rects=0;
    for(u32 i=0;i<ds.cmd_count;i++) {
        const DrawCmd *cmd=&ds.cmds[i];
        if(cmd->type==DRAW_CMD_RECT && cmd->u.rect.rect.y==10 && cmd->u.rect.rect.h==32) {
            assert(cmd->u.rect.rect.w==147);
            rects++;
        }
    }
    assert(rects==2);
    int calls=0, seen=0;
    fastc_begin(&a, &in, NULL);
    b=scene(&a);
    b->custom_draw=paint;
    b->draw_data=&calls;
    assert(app_rect(&a, 0, 0, 4, 4, draw_color(1, 2, 3, 255)));
    fastc_end(&a);
    DrawRect clip={0};
    for(u32 i=0;i<ds.cmd_count;i++) {
        const DrawCmd *cmd=&ds.cmds[i];
        if(cmd->type==DRAW_CMD_CLIP) clip=cmd->u.clip.rect;
        if(cmd->type==DRAW_CMD_SDF) {
            assert(clip.w==(seen?320:147));
            assert(cmd->u.sdf.rect.w==(seen?4:320));
            seen++;
        }
    }
    assert(calls==1 && seen==2);
    in.mouse_went_down=2;
    in.mouse_held=2;
    fastc_begin(&a, &in, NULL);
    b=scene(&a);
    assert(ui_signal(&a, b).pressed);
    assert(ui_clicked(&a, b));
    assert(ui_clicked(&a, b));
    fastc_end(&a);
    in.mouse_went_down=0;
    in.mouse_held=0;
    in.mouse_went_up=2;
    fastc_begin(&a, &in, NULL);
    b=scene(&a);
    assert(!ui_clicked(&a, b));
    fastc_end(&a);
    in.resized=1;
    fastc_begin(&a, &in, NULL);
    b=scene(&a);
    assert(!ui_signal(&a, b).hovered);
    fastc_end(&a);
    fastc_reset_ui(&a);
    in.resized=0;
    fastc_begin(&a, &in, NULL);
    b=scene(&a);
    assert(!ui_clicked(&a, b));
    fastc_end(&a);
    /* Disabled widgets neither click nor retain capture. */
    in.mouse_went_up=0;
    in.mouse_went_down=2;
    in.mouse_held=2;
    fastc_begin(&a, &in, NULL);
    b=scene(&a);
    b->flags|=UI_DISABLED;
    assert(!ui_signal(&a, b).pressed);
    fastc_end(&a);
    in.mouse_went_down=0;
    in.mouse_went_up=2;
    in.mouse_held=0;
    fastc_begin(&a, &in, NULL);
    b=scene(&a);
    assert(!ui_clicked(&a, b));
    fastc_end(&a);

    /* UTF-8 insertion is atomic even when only part of a codepoint fits. */
    fastc_reset_ui(&a);
    in.mouse_went_up=0;
    char text[5]="";
    fastc_begin(&a, &in, NULL);
    ui_textbox(&a, "edit", text, sizeof(text));
    fastc_end(&a);
    in.mouse_went_down=2;
    in.mouse_held=2;
    in.text_len=3;
    in.text[0]=0xe2;
    in.text[1]=0x82;
    in.text[2]=0xac;
    fastc_begin(&a, &in, NULL);
    b=ui_textbox(&a, "edit", text, sizeof(text));
    assert(ui_signal(&a, b).changed);
    assert((unsigned char)text[0]==0xe2 && text[3]==0);
    fastc_end(&a);
    in.mouse_went_down=0;
    fastc_begin(&a, &in, NULL);
    b=ui_textbox(&a, "edit", text, sizeof(text));
    assert(!ui_signal(&a, b).changed && text[3]==0);
    fastc_end(&a);
    in.text_len=0;
    in.keys_went_down[KEY_BACKSPACE/32]|=1u<<(KEY_BACKSPACE%32);
    fastc_begin(&a, &in, NULL);
    b=ui_textbox(&a, "edit", text, sizeof(text));
    assert(ui_signal(&a, b).changed && text[0]==0);
    b->flags|=UI_DISABLED;
    fastc_end(&a);
    in.keys_went_down[KEY_BACKSPACE/32]=0;
    in.text_len=1;
    in.text[0]='x';
    fastc_begin(&a, &in, NULL);
    b=ui_textbox(&a, "edit", text, sizeof(text));
    assert(!ui_signal(&a, b).changed && text[3]==0);
    fastc_end(&a);
    fastc_reset_ui(&a);
    a.text.size=16;
    fastc_begin(&a, &in, NULL);
    UIWidget *modal=ui_column(&a, "modal");
    modal->flags|=UI_FLOATING;
    modal->x=2;
    modal->y=3;
    modal->width=ui_px(120);
    modal->height=ui_px(40);
    ui_begin(&a, modal);
    b=ui_label(&a, "mono", "Wi");
    b->flags|=UI_MONO|UI_DRAW_BACKGROUND;
    ui_end(&a);
    ui_button(&a, "behind", "Behind");
    fastc_end(&a);
    int mono=0, flow=0;
    for(u32 i=0;i<ds.cmd_count;i++) {
        const DrawCmd *cmd=&ds.cmds[i];
        if(cmd->type==DRAW_CMD_RECT && cmd->u.rect.rect.x==2) {
            assert(cmd->u.rect.rect.y==3 && cmd->u.rect.rect.w==20 && cmd->u.rect.rect.h==21);
            mono++;
        }
        if(cmd->type==DRAW_CMD_TEXT) {
            if(cmd->u.text.font_tag==FONT_MONO) {
                assert(flow);
                mono++;
            }
            else {
                assert(cmd->u.text.pos.y==16);
                flow++;
            }
        }
    }
    assert(mono==2 && flow==1);
    fastc_begin(&a, &in, NULL);
    assert(!ui_signal(&a, ui_button(&a, "behind", "Behind")).hovered);
    ui_focus(&a, ui_textbox(&a, "focus", text, sizeof(text)));
    fastc_end(&a);
    int underline=0;
    for(u32 i=0;i<ds.cmd_count;i++) if(ds.cmds[i].type==DRAW_CMD_RECT && ds.cmds[i].u.rect.rect.h==2) underline++;
    assert(underline==1);
    fastc_begin(&a, &in, NULL);
    ui_textbox(&a, "focus", text, sizeof(text));
    assert(text[0]=='x');
    ui_focus(&a, NULL);
    fastc_end(&a);
    fastc_begin(&a, &in, NULL);
    ui_textbox(&a, "focus", text, sizeof(text));
    assert(!text[1]);
    fastc_end(&a);
    DrawColor color=draw_color(1, 2, 3, 255);
    fastc_begin(&a, &in, NULL);
    ui_label(&a, "clip", "Clipped")->width=ui_px(3);
    AppRect *r=app_rect(&a,-2.5f, 8, 60, 30, color);
    assert(r && r->colors[3].b==3 && r->border==0);
    r->colors[2].g=55;
    r->radii[3]=9;
    r->border=3;
    r->softness=2;
    for(int i=1;i<2050;i++) assert(app_rect(&a, i, 0, 2, 2, color));
    fastc_end(&a);
    int count=0;
    clip=(DrawRect){0};
    for(u32 i=0;i<ds.cmd_count;i++) {
        const DrawCmd *cmd=&ds.cmds[i];
        if(cmd->type==DRAW_CMD_CLIP) clip=cmd->u.clip.rect;
        if(cmd->type!=DRAW_CMD_SDF) continue;
        assert(clip.x==0 && clip.y==0 && clip.w==320 && clip.h==240);
        AppRect v=cmd->u.sdf.rect;
        if(!count) {
            assert(v.x==-2.5f && v.w==60 && v.colors[2].g==55);
            assert(v.radii[3]==9 && v.border==3 && v.softness==2);
        } else assert(v.x==count);
        count++;
    }
    assert(count==2050);
    /* app_text clipped overlay */
    fastc_begin(&a, &in, NULL);
    app_text(&a, 12, 18, draw_rect(10, 10, 80, 24), color, UI_MONO, "tile %d", 42);
    fastc_end(&a);
    int saw_text=0;
    clip=(DrawRect){0};
    for(u32 i=0;i<ds.cmd_count;i++) {
        const DrawCmd *cmd=&ds.cmds[i];
        if(cmd->type==DRAW_CMD_CLIP) clip=cmd->u.clip.rect;
        if(cmd->type==DRAW_CMD_TEXT && cstr_cmp(draw_stream_text_str(&ds, cmd), "tile 42")==0) {
            assert(clip.x==10 && clip.y==10 && clip.w==80 && clip.h==24);
            assert(cmd->u.text.font_tag==FONT_MONO);
            saw_text++;
        }
    }
    assert(saw_text==1);

    /* Large custom_draw (>2048 rects followed by 500 labels) flushes into growable DrawStream. */
    fastc_begin(&a, &in, NULL);
    UIWidget *big_canvas = ui_column(&a, "big_canvas");
    big_canvas->width = ui_fill();
    big_canvas->height = ui_fill();
    big_canvas->custom_draw = large_canvas_draw;
    fastc_end(&a);
    int canvas_sdfs = 0, canvas_texts = 0;
    for (u32 i = 0; i < ds.cmd_count; ++i) {
        if (ds.cmds[i].type == DRAW_CMD_SDF) canvas_sdfs++;
        else if (ds.cmds[i].type == DRAW_CMD_TEXT) canvas_texts++;
    }
    assert(canvas_sdfs == 3000);
    assert(canvas_texts == 500);

    /* app_rect pointer stability across chunk boundary (>2048 overlays) & ui_custom_draw copy. */
    {
        fastc_begin(&a, &in, NULL);
        AppRect *first_r = app_rect(&a, 1, 2, 10, 10, draw_color(10, 20, 30, 255));
        for (int k = 0; k < 2100; ++k) {
            app_rect(&a, (f32)(k & 63), 0, 2, 2, draw_color(1, 1, 1, 255));
        }
        /* Mutating first_r after chunk allocation must remain valid and reflected in DrawStream. */
        first_r->radii[0] = 6.5f;
        i32 local_ctx[2] = {1337, 42};
        UIWidget *cw = ui_column(&a, "copied_canvas");
        cw->width = ui_px(20);
        cw->height = ui_px(20);
        ui_custom_draw(&a, cw, paint_copied_ctx, local_ctx, sizeof(local_ctx));
        local_ctx[0] = -1;
        local_ctx[1] = -1;
        fastc_end(&a);
        int found_first = 0, found_copied = 0;
        for (u32 i = 0; i < ds.cmd_count; ++i) {
            if (ds.cmds[i].type == DRAW_CMD_SDF) {
                if (ds.cmds[i].u.sdf.rect.x == 1.0f && ds.cmds[i].u.sdf.rect.radii[0] == 6.5f) found_first = 1;
                if (ds.cmds[i].u.sdf.rect.colors[0].r == 7 && ds.cmds[i].u.sdf.rect.colors[0].g == 8) found_copied = 1;
            }
        }
        assert(found_first == 1 && found_copied == 1);
    }

    /* ui_dropdown: live preview on hover, Escape cancel, click commit + undo/redo. */
    {
        static const char *const opts[4] = {"Lines", "Code lines", "Statements", "Bytes"};
        struct { i32 metric; } dd_state = {0};
        i32 preview = -1;
        undo_bind(&a, &dd_state, sizeof(dd_state));
        in = (FrameInput){.screen_w=320, .screen_h=240};
        /* Frame 1: initial closed layout. */
        fastc_begin(&a, &in, NULL);
        UIWidget *dd = ui_dropdown(&a, "metric", &dd_state.metric, &preview, opts, 4);
        dd->width = ui_px(140);
        dd->height = ui_px(26);
        assert(dd_state.metric == 0 && preview == 0);
        fastc_end(&a);
        int tx = 0, ty = 0;
        assert(fastc_find_widget_center(&a, "metric", &tx, &ty));

        /* Frame 2: click trigger to open dropdown. */
        in = (FrameInput){.screen_w=320, .screen_h=240, .mouse_x=(f32)tx, .mouse_y=(f32)ty, .mouse_went_down=1u<<MOUSE_BUTTON_LEFT};
        fastc_begin(&a, &in, NULL);
        dd = ui_dropdown(&a, "metric", &dd_state.metric, &preview, opts, 4);
        dd->width = ui_px(140);
        dd->height = ui_px(26);
        assert(dd_state.metric == 0 && preview == 0);
        fastc_end(&a);
        int ox = 0, oy = 0;
        assert(fastc_find_widget_center(&a, "metric:Bytes", &ox, &oy));

        /* Frame 3: hover "Bytes" option -> live preview updates to 3 without committing,
         * and ui_pointer_in_floating reports true over the open popup! */
        in = (FrameInput){.screen_w=320, .screen_h=240, .mouse_x=(f32)ox, .mouse_y=(f32)oy};
        fastc_begin(&a, &in, NULL);
        assert(ui_pointer_in_floating(&a));
        dd = ui_dropdown(&a, "metric", &dd_state.metric, &preview, opts, 4);
        dd->width = ui_px(140);
        dd->height = ui_px(26);
        assert(dd_state.metric == 0 && preview == 3);
        assert(ui_pointer_in_floating(&a));
        fastc_end(&a);

        /* Frame 4: press Escape -> closes and reverts preview back to committed 0. */
        in = (FrameInput){.screen_w=320, .screen_h=240, .mouse_x=(f32)ox, .mouse_y=(f32)oy};
        in.keys_went_down[KEY_ESCAPE/32] |= 1u << (KEY_ESCAPE%32);
        fastc_begin(&a, &in, NULL);
        dd = ui_dropdown(&a, "metric", &dd_state.metric, &preview, opts, 4);
        dd->width = ui_px(140);
        dd->height = ui_px(26);
        assert(dd_state.metric == 0 && preview == 0);
        fastc_end(&a);
        assert(!fastc_find_widget_center(&a, "metric:Bytes", &ox, &oy));

        /* Frame 4b: next frame after closing, pointer is no longer blocked by floating popup. */
        in = (FrameInput){.screen_w=320, .screen_h=240, .mouse_x=(f32)ox, .mouse_y=(f32)oy};
        fastc_begin(&a, &in, NULL);
        assert(!ui_pointer_in_floating(&a));
        dd = ui_dropdown(&a, "metric", &dd_state.metric, &preview, opts, 4);
        dd->width = ui_px(140);
        dd->height = ui_px(26);
        fastc_end(&a);

        /* Frame 5: re-open and click "Statements" -> commits 2 with undo support. */
        in = (FrameInput){.screen_w=320, .screen_h=240, .mouse_x=(f32)tx, .mouse_y=(f32)ty, .mouse_went_down=1u<<MOUSE_BUTTON_LEFT};
        fastc_begin(&a, &in, NULL);
        dd = ui_dropdown(&a, "metric", &dd_state.metric, &preview, opts, 4);
        dd->width = ui_px(140);
        dd->height = ui_px(26);
        fastc_end(&a);
        assert(fastc_find_widget_center(&a, "metric:Statements", &ox, &oy));

        in = (FrameInput){.screen_w=320, .screen_h=240, .mouse_x=(f32)ox, .mouse_y=(f32)oy, .mouse_went_down=1u<<MOUSE_BUTTON_LEFT};
        fastc_begin(&a, &in, NULL);
        dd = ui_dropdown(&a, "metric", &dd_state.metric, &preview, opts, 4);
        dd->width = ui_px(140);
        dd->height = ui_px(26);
        assert(ui_signal(&a, dd).changed);
        assert(dd_state.metric == 2 && preview == 2);
        /* Dismiss/commit frame still reports floating active so background canvases ignore click-through. */
        assert(ui_pointer_in_floating(&a));
        fastc_end(&a);

        /* Frame 6: Ctrl+Z undoes dropdown selection back to 0. */
        in = (FrameInput){.screen_w=320, .screen_h=240, .modifiers=MODIFIER_CTRL};
        in.keys_went_down['z'/32] |= 1u << ('z'%32);
        fastc_begin(&a, &in, NULL);
        dd = ui_dropdown(&a, "metric", &dd_state.metric, &preview, opts, 4);
        dd->width = ui_px(140);
        dd->height = ui_px(26);
        assert(dd_state.metric == 0 && preview == 0);
        fastc_end(&a);
    }

    /* Tooltips: dwell delay, event-driven wake, warm switch, disabled widget, explicit override. */
    {
        a.window.event_driven = 1;
        in = (FrameInput){.screen_w=320, .screen_h=240, .dt=0.016f};
        fastc_begin(&a, &in, NULL);
        UIWidget *row = ui_row(&a, "tip_row");
        ui_begin(&a, row);
        UIWidget *b1 = ui_button(&a, "tip_b1", "One");
        b1->width = ui_px(60);
        b1->height = ui_px(24);
        b1->tooltip = "First action";
        UIWidget *b2 = ui_button(&a, "tip_b2", "Two");
        b2->width = ui_px(60);
        b2->height = ui_px(24);
        b2->flags |= UI_DISABLED;
        ui_tooltip(&a, b2, "Disabled %s", "action");
        ui_end(&a);
        FrameOutput out = fastc_end(&a);
        assert(!out.tooltip_text || !out.tooltip_text[0]);
        assert(!out.want_continuous_redraw);

        int x1 = 0, y1 = 0;
        assert(fastc_find_widget_center(&a, "tip_b1", &x1, &y1));
        /* Hover b1 for 0.1s -> not visible yet, but requests redraw while dwelling. */
        in = (FrameInput){.screen_w=320, .screen_h=240, .dt=0.10f, .mouse_x=(f32)x1, .mouse_y=(f32)y1};
        fastc_begin(&a, &in, NULL);
        row = ui_row(&a, "tip_row");
        ui_begin(&a, row);
        b1 = ui_button(&a, "tip_b1", "One");
        b1->width = ui_px(60);
        b1->height = ui_px(24);
        b1->tooltip = "First action";
        b2 = ui_button(&a, "tip_b2", "Two");
        b2->width = ui_px(60);
        b2->height = ui_px(24);
        b2->flags |= UI_DISABLED;
        ui_tooltip(&a, b2, "Disabled %s", "action");
        ui_end(&a);
        out = fastc_end(&a);
        assert(!out.tooltip_text || !out.tooltip_text[0]);
        assert(out.want_continuous_redraw == 1);

        /* Dwell past 0.35s -> tooltip appears and event-driven redraw stops. */
        in.dt = 0.36f;
        fastc_begin(&a, &in, NULL);
        row = ui_row(&a, "tip_row");
        ui_begin(&a, row);
        b1 = ui_button(&a, "tip_b1", "One");
        b1->width = ui_px(60);
        b1->height = ui_px(24);
        b1->tooltip = "First action";
        b2 = ui_button(&a, "tip_b2", "Two");
        b2->width = ui_px(60);
        b2->height = ui_px(24);
        b2->flags |= UI_DISABLED;
        ui_tooltip(&a, b2, "Disabled %s", "action");
        ui_end(&a);
        out = fastc_end(&a);
        assert(out.tooltip_text && cstr_eq(out.tooltip_text, "First action"));
        assert(out.want_continuous_redraw == 0);

        /* Move to disabled b2 while warm -> shows immediately without waiting. */
        in.dt = 0.016f;
        in.mouse_x = (f32)(x1 + 66);
        fastc_begin(&a, &in, NULL);
        row = ui_row(&a, "tip_row");
        ui_begin(&a, row);
        b1 = ui_button(&a, "tip_b1", "One");
        b1->width = ui_px(60);
        b1->height = ui_px(24);
        b1->tooltip = "First action";
        b2 = ui_button(&a, "tip_b2", "Two");
        b2->width = ui_px(60);
        b2->height = ui_px(24);
        b2->flags |= UI_DISABLED;
        ui_tooltip(&a, b2, "Disabled %s", "action");
        ui_end(&a);
        out = fastc_end(&a);
        assert(out.tooltip_text && cstr_eq(out.tooltip_text, "Disabled action"));

        /* Explicit canvas tooltip overrides while warm. */
        fastc_begin(&a, &in, NULL);
        ui_set_tooltip(&a, "Canvas line 1\nCanvas line 2");
        out = fastc_end(&a);
        assert(out.tooltip_text && cstr_eq(out.tooltip_text, "Canvas line 1\nCanvas line 2"));

        /* Mouse drag suppresses tooltip. */
        in.mouse_held = 1u << MOUSE_BUTTON_LEFT;
        fastc_begin(&a, &in, NULL);
        ui_set_tooltip(&a, "Suppressed");
        out = fastc_end(&a);
        assert(!out.tooltip_text || !out.tooltip_text[0]);
        a.window.event_driven = 0;
    }

    fastc_begin(&a, &in, NULL);
    fastc_end(&a);
    for(u32 i=0;i<ds.cmd_count;i++) assert(ds.cmds[i].type!=DRAW_CMD_SDF);
    fastc_shutdown(&a);
    assert(!a.ui);
    /* Full 1023 widget capacity with live DrawStream (no 256 KiB microui cap). */
    fastc_init(&a, &ds, NULL);
    fastc_begin(&a, &in, NULL);
    for(int i=0;i<1023;i++) { char key[24]; cstr_fmt(key, sizeof(key), "item-%d", i); assert(ui_label(&a, key, "item")); }
    fastc_end(&a);
    fastc_shutdown(&a);

    /* Key-path UIStateSnapshot save/restore across fastc_reset_ui and fastc_invalidate_ui_cache. */
    {
        fastc_init(&a, &ds, NULL);
        FrameInput fi = {0};
        fi.screen_w = 640;
        fi.screen_h = 480;
        const char *opts[3] = { "Alpha", "Beta", "Gamma" };
        i32 val = 0, preview = 0;

        /* Frame 1: lay out dropdown inside nested container. */
        fastc_begin(&a, &fi, NULL);
        UIWidget *pane = ui_column(&a, "plugin_pane");
        ui_begin(&a, pane);
        UIWidget *dd = ui_dropdown(&a, "mode_dd", &val, &preview, opts, 3);
        dd->width = ui_px(140);
        dd->height = ui_px(26);
        ui_end(&a);
        fastc_end(&a);

        int cx = 0, cy = 0;
        assert(fastc_find_widget_center(&a, "mode_dd", &cx, &cy));
        fi.mouse_x = (f32)cx;
        fi.mouse_y = (f32)cy;
        fi.mouse_went_down = 1u << MOUSE_BUTTON_LEFT;
        fi.mouse_held = 1u << MOUSE_BUTTON_LEFT;

        /* Frame 2: click dropdown to open it and highlight option 1 with Down arrow. */
        fastc_begin(&a, &fi, NULL);
        pane = ui_column(&a, "plugin_pane");
        ui_begin(&a, pane);
        dd = ui_dropdown(&a, "mode_dd", &val, &preview, opts, 3);
        dd->width = ui_px(140);
        dd->height = ui_px(26);
        ui_end(&a);
        fastc_end(&a);
        assert(fastc_find_widget_center(&a, "mode_dd:Beta", &cx, &cy));

        fi.mouse_went_down = 0;
        fi.mouse_held = 0;
        fi.mouse_x = 0;
        fi.mouse_y = 0;
        fi.keys_went_down[KEY_DOWN >> 5] |= 1u << (KEY_DOWN & 31);
        /* Single Down press moves keyboard highlight directly from current selection (0) to 1. */
        fastc_begin(&a, &fi, NULL);
        pane = ui_column(&a, "plugin_pane");
        ui_begin(&a, pane);
        dd = ui_dropdown(&a, "mode_dd", &val, &preview, opts, 3);
        dd->width = ui_px(140);
        dd->height = ui_px(26);
        ui_end(&a);
        fastc_end(&a);
        assert(preview == 1);
        fi.keys_went_down[KEY_DOWN >> 5] = 0;

        /* Save UI state, wipe UI completely (simulating Guest/Host restart), restore UI state. */
        UIStateSnapshot snap;
        fastc_ui_state_save(&a, &snap);
        assert(cstr_eq(snap.dropdown_path, "plugin_pane/mode_dd"));
        assert(snap.dropdown_kbd == 1);
        assert(snap.dropdown_rect[2] == 140 && snap.dropdown_rect[3] == 26);

        fastc_reset_ui(&a);
        fastc_ui_state_restore(&a, &snap);

        /* Re-saving before Frame 1 must preserve pending state (handoff/resume double-snapshot). */
        UIStateSnapshot snap2;
        fastc_ui_state_save(&a, &snap2);
        assert(cstr_eq(snap2.dropdown_path, "plugin_pane/mode_dd"));
        assert(snap2.dropdown_kbd == 1);

        /* Frame 1 after restore: dropdown must immediately be open with kbd highlight = 1. */
        preview = 0;
        fastc_begin(&a, &fi, NULL);
        pane = ui_column(&a, "plugin_pane");
        ui_begin(&a, pane);
        dd = ui_dropdown(&a, "mode_dd", &val, &preview, opts, 3);
        dd->width = ui_px(140);
        dd->height = ui_px(26);
        ui_end(&a);
        fastc_end(&a);
        assert(preview == 1);
        assert(fastc_find_widget_center(&a, "mode_dd:Gamma", &cx, &cy));

        /* Plugin hot-reload cache invalidation must also keep the dropdown open on Frame 1. */
        fastc_invalidate_ui_cache(&a);
        preview = 0;
        fastc_begin(&a, &fi, NULL);
        pane = ui_column(&a, "plugin_pane");
        ui_begin(&a, pane);
        dd = ui_dropdown(&a, "mode_dd", &val, &preview, opts, 3);
        dd->width = ui_px(140);
        dd->height = ui_px(26);
        ui_end(&a);
        fastc_end(&a);
        assert(preview == 1);
        assert(fastc_find_widget_center(&a, "mode_dd:Gamma", &cx, &cy));

        fastc_shutdown(&a);
    }

    /* Zero dead-space hit-testing in lists, rows, and floating dropdown menus. */
    {
        App a;
        fastc_init(&a, &ds, NULL);
        FrameInput fi = {0};
        fi.screen_w = 480;
        fi.screen_h = 360;

        /* 1. Vertical list with 6px gaps: every pixel from top of item_0 to bottom of item_2 hits one item. */
        int x_mid = 60;
        fastc_begin(&a, &fi, NULL);
        UIWidget *col = ui_column(&a, "vlist");
        col->width = ui_px(160);
        col->gap = 6;
        ui_begin(&a, col);
        for (int i = 0; i < 3; ++i) {
            char key[16];
            cstr_fmt(key, sizeof(key), "v_%d", i);
            UIWidget *btn = ui_button(&a, key, "Item %d", i);
            btn->width = ui_fill();
            btn->height = ui_px(24);
        }
        ui_end(&a);
        fastc_end(&a);

        /* Items sit at y=10..34, 40..64, 70..94 (gaps at 34..40 and 64..70). */
        for (int y = 10; y < 94; ++y) {
            fi.mouse_x = (f32)x_mid;
            fi.mouse_y = (f32)y;
            fastc_begin(&a, &fi, NULL);
            col = ui_column(&a, "vlist");
            col->width = ui_px(160);
            col->gap = 6;
            ui_begin(&a, col);
            int hits = 0;
            int hit_idx = -1;
            for (int i = 0; i < 3; ++i) {
                char key[16];
                cstr_fmt(key, sizeof(key), "v_%d", i);
                UIWidget *btn = ui_button(&a, key, "Item %d", i);
                btn->width = ui_fill();
                btn->height = ui_px(24);
                if (ui_signal(&a, btn).hovered) {
                    hits++;
                    hit_idx = i;
                }
            }
            ui_end(&a);
            fastc_end(&a);
            assert(hits == 1);
            if (y < 37) assert(hit_idx == 0);
            else if (y < 67) assert(hit_idx == 1);
            else assert(hit_idx == 2);
        }

        /* 2. Horizontal row with 6px gaps + non-interactive spacer isolation. */
        fi.mouse_x = 0;
        fi.mouse_y = 0;
        fastc_begin(&a, &fi, NULL);
        UIWidget *row = ui_row(&a, "hlist");
        row->width = ui_px(300);
        row->height = ui_px(26);
        row->gap = 6;
        ui_begin(&a, row);
        UIWidget *h0 = ui_button(&a, "h0", "A");
        h0->width = ui_px(40);
        h0->height = ui_px(26);
        UIWidget *h1 = ui_button(&a, "h1", "B");
        h1->width = ui_px(40);
        h1->height = ui_px(26);
        UIWidget *sp = ui_label(&a, "sp", "");
        sp->width = ui_fill();
        UIWidget *h2 = ui_button(&a, "h2", "C");
        h2->width = ui_px(40);
        h2->height = ui_px(26);
        ui_end(&a);
        fastc_end(&a);

        /* h0 is x=10..50, gap 50..56, h1 is x=56..96. Every pixel x=10..95 must hit h0 or h1. */
        for (int x = 10; x < 96; ++x) {
            fi.mouse_x = (f32)x;
            fi.mouse_y = 22.0f;
            fastc_begin(&a, &fi, NULL);
            row = ui_row(&a, "hlist");
            row->width = ui_px(300);
            row->height = ui_px(26);
            row->gap = 6;
            ui_begin(&a, row);
            h0 = ui_button(&a, "h0", "A");
            h0->width = ui_px(40);
            h0->height = ui_px(26);
            h1 = ui_button(&a, "h1", "B");
            h1->width = ui_px(40);
            h1->height = ui_px(26);
            sp = ui_label(&a, "sp", "");
            sp->width = ui_fill();
            h2 = ui_button(&a, "h2", "C");
            h2->width = ui_px(40);
            h2->height = ui_px(26);
            int hits = (ui_signal(&a, h0).hovered ? 1 : 0) + (ui_signal(&a, h1).hovered ? 1 : 0);
            ui_end(&a);
            fastc_end(&a);
            assert(hits == 1);
        }
        /* Center of spacer (x=180) must NOT hit h1 or h2. */
        fi.mouse_x = 180.0f;
        fi.mouse_y = 22.0f;
        fastc_begin(&a, &fi, NULL);
        row = ui_row(&a, "hlist");
        row->width = ui_px(300);
        row->height = ui_px(26);
        row->gap = 6;
        ui_begin(&a, row);
        h0 = ui_button(&a, "h0", "A");
        h0->width = ui_px(40);
        h0->height = ui_px(26);
        h1 = ui_button(&a, "h1", "B");
        h1->width = ui_px(40);
        h1->height = ui_px(26);
        sp = ui_label(&a, "sp", "");
        sp->width = ui_fill();
        h2 = ui_button(&a, "h2", "C");
        h2->width = ui_px(40);
        h2->height = ui_px(26);
        assert(!ui_signal(&a, h1).hovered && !ui_signal(&a, h2).hovered);
        ui_end(&a);
        fastc_end(&a);

        /* 3. Floating dropdown popup: zero dead pixels across 1px inter-option gaps and 3px border padding. */
        fastc_reset_ui(&a);
        const char *opts[] = { "Alpha", "Beta", "Gamma" };
        i32 val = 2, preview = 2;
        fi.mouse_x = 0;
        fi.mouse_y = 0;
        fi.mouse_went_down = 0;
        fi.mouse_held = 0;
        fastc_begin(&a, &fi, NULL);
        UIWidget *dd = ui_dropdown(&a, "zdd", &val, &preview, opts, 3);
        dd->width = ui_px(140);
        dd->height = ui_px(26);
        fastc_end(&a);
        int dcx = 0, dcy = 0;
        assert(fastc_find_widget_center(&a, "zdd", &dcx, &dcy));
        fi.mouse_x = (f32)dcx;
        fi.mouse_y = (f32)dcy;
        fi.mouse_went_down = 2;
        fi.mouse_held = 2;
        fastc_begin(&a, &fi, NULL);
        dd = ui_dropdown(&a, "zdd", &val, &preview, opts, 3);
        dd->width = ui_px(140);
        dd->height = ui_px(26);
        fastc_end(&a);
        fi.mouse_went_down = 0;
        fi.mouse_held = 0;

        /* Popup is at x=10..150, y=38..38+(3*28+2+6)=130 (row_h=28 at text.size=18, pad=3, gap=1).
         * Sweep y across top padding, row 0, gap 0-1, row 1 (never reverting to val=2!). */
        for (int y = 38; y < 98; ++y) {
            fi.mouse_x = 11.0f; /* inside 3px left border padding! */
            fi.mouse_y = (f32)y;
            fastc_begin(&a, &fi, NULL);
            dd = ui_dropdown(&a, "zdd", &val, &preview, opts, 3);
            dd->width = ui_px(140);
            dd->height = ui_px(26);
            fastc_end(&a);
            assert(preview == 0 || preview == 1);
        }
        /* 4. Dynamic overlays (>2048) & unlimited dropdown options (>64). */
        fastc_reset_ui(&a);
        fi = (FrameInput){ .screen_w = 640, .screen_h = 480, .dt = 0.016f };
        fastc_begin(&a, &fi, NULL);
        for (int i = 0; i < 2500; ++i) {
            app_rect(&a, (f32)(i & 63), (f32)((i >> 6) & 63), 4.0f, 4.0f, draw_color(100, 140, 200, 255));
            app_text(&a, 10.0f, 10.0f, draw_rect(0, 0, 640, 480), draw_color(240, 240, 240, 255), 0, "ov_%d", i);
        }
        fastc_end(&a);
        int found_first = 0, found_last = 0;
        for (u32 i = 0; i < ds.cmd_count; ++i) {
            if (ds.cmds[i].type == DRAW_CMD_TEXT) {
                const char *txt = draw_stream_text_str(&ds, &ds.cmds[i]);
                if (cstr_eq(txt, "ov_0")) found_first = 1;
                if (cstr_eq(txt, "ov_2499")) found_last = 1;
            }
        }
        assert(found_first && found_last);

        fastc_reset_ui(&a);
        char opt_bufs[80][16];
        const char *many_opts[80];
        for (int i = 0; i < 80; ++i) {
            cstr_fmt(opt_bufs[i], sizeof opt_bufs[i], "Item_%d", i);
            many_opts[i] = opt_bufs[i];
        }
        i32 many_val = 0, many_prev = 0;
        fi = (FrameInput){ .screen_w = 640, .screen_h = 480, .dt = 0.016f };
        fastc_begin(&a, &fi, NULL);
        UIWidget *mdd = ui_dropdown(&a, "many_dd", &many_val, &many_prev, many_opts, 80);
        mdd->width = ui_px(140);
        mdd->height = ui_px(26);
        fastc_end(&a);
        int mcx = 0, mcy = 0;
        assert(fastc_find_widget_center(&a, "many_dd", &mcx, &mcy));
        fi.mouse_x = (f32)mcx;
        fi.mouse_y = (f32)mcy;
        fi.mouse_went_down = 2;
        fi.mouse_held = 2;
        fastc_begin(&a, &fi, NULL);
        mdd = ui_dropdown(&a, "many_dd", &many_val, &many_prev, many_opts, 80);
        mdd->width = ui_px(140);
        mdd->height = ui_px(26);
        fastc_end(&a);
        fi.mouse_went_down = 0;
        fi.mouse_held = 0;
        fi.mouse_x = 0;
        fi.mouse_y = 0;
        /* 5 KEY_UP presses wrap cleanly from *value=0 to 75 (past old 64 cap). */
        for (int step = 0; step < 5; ++step) {
            MemoryZero(fi.keys_went_down, sizeof fi.keys_went_down);
            fi.keys_went_down[KEY_UP >> 5] |= 1u << (KEY_UP & 31);
            fastc_begin(&a, &fi, NULL);
            mdd = ui_dropdown(&a, "many_dd", &many_val, &many_prev, many_opts, 80);
            mdd->width = ui_px(140);
            mdd->height = ui_px(26);
            fastc_end(&a);
        }
        assert(many_prev == 75);
        MemoryZero(fi.keys_went_down, sizeof fi.keys_went_down);
        fi.keys_went_down[KEY_ENTER >> 5] |= 1u << (KEY_ENTER & 31);
        fastc_begin(&a, &fi, NULL);
        mdd = ui_dropdown(&a, "many_dd", &many_val, &many_prev, many_opts, 80);
        mdd->width = ui_px(140);
        mdd->height = ui_px(26);
        fastc_end(&a);
        assert(many_val == 75 && many_prev == 75);

        fastc_shutdown(&a);
    }

    /* Multi-slot Undo/Redo (primary slot 0 + aux plugin slot 1) & UI_PASS_THROUGH hit-testing. */
    {
        typedef struct {
            i32 primary_val;
            i32 primary_pad;
        } PrimaryState;
        typedef struct {
            i32 plugin_val;
            i32 plugin_extra;
        } AuxState;

        PrimaryState ps = { .primary_val = 10, .primary_pad = 0 };
        AuxState as = { .plugin_val = 100, .plugin_extra = 200 };

        App a;
        fastc_init(&a, &ds, NULL);
        undo_bind(&a, &ps, sizeof ps);
        undo_bind_slot(&a, 1, &as, sizeof as);

        /* 1. Plugin-only edit -> Ctrl+Z -> Ctrl+Y. */
        undo_push(&a, &as.plugin_val, sizeof as.plugin_val);
        as.plugin_val = 150;
        undo_commit(&a);

        /* 2. Atomic cross-slot edit (slot 0 + slot 1 in one commit). */
        undo_push(&a, &ps.primary_val, sizeof ps.primary_val);
        undo_push(&a, &as.plugin_val, sizeof as.plugin_val);
        undo_push(&a, &as.plugin_extra, sizeof as.plugin_extra);
        ps.primary_val = 25;
        as.plugin_val = 250;
        as.plugin_extra = 350;
        undo_commit(&a);

        /* Serialize multi-slot undo snapshot and restore into fresh App instance. */
        u8 snap[512];
        usize n = undo_save(&a, snap, sizeof snap);
        assert(n > 0 && n <= sizeof snap);
        fastc_shutdown(&a);

        fastc_init(&a, &ds, NULL);
        undo_bind(&a, &ps, sizeof ps);
        undo_bind_slot(&a, 1, &as, sizeof as);
        assert(undo_load(&a, snap, n));

        FrameInput fi = { .screen_w = 400, .screen_h = 300, .dt = 0.016f };
        fi.keys_held[KEY_CTRL >> 5] = 1u << (KEY_CTRL & 31);
        fi.keys_went_down['z' >> 5] = 1u << ('z' & 31);
        fastc_begin(&a, &fi, NULL);
        fastc_end(&a);
        assert(ps.primary_val == 10 && as.plugin_val == 150 && as.plugin_extra == 200);

        /* Second Ctrl+Z undoes the plugin-only edit. */
        fastc_begin(&a, &fi, NULL);
        fastc_end(&a);
        assert(ps.primary_val == 10 && as.plugin_val == 100 && as.plugin_extra == 200);

        /* Two Ctrl+Y redos restore both steps cleanly. */
        MemoryZero(fi.keys_went_down, sizeof fi.keys_went_down);
        fi.keys_went_down['y' >> 5] = 1u << ('y' & 31);
        fastc_begin(&a, &fi, NULL);
        fastc_end(&a);
        assert(ps.primary_val == 10 && as.plugin_val == 150 && as.plugin_extra == 200);
        fastc_begin(&a, &fi, NULL);
        fastc_end(&a);
        assert(ps.primary_val == 25 && as.plugin_val == 250 && as.plugin_extra == 350);

        /* 3. UI_PASS_THROUGH floating overlay lets clicks pass to widgets underneath. */
        MemoryZero(&fi, sizeof fi);
        fi.screen_w = 400;
        fi.screen_h = 300;
        fi.dt = 0.016f;
        fi.mouse_x = 30.0f;
        fi.mouse_y = 20.0f;
        /* Frame 1: lay out underlying button and a floating UI_PASS_THROUGH overlay on top. */
        fastc_begin(&a, &fi, NULL);
        UIWidget *under = ui_button(&a, "under_btn", "Click");
        under->width = ui_px(100);
        under->height = ui_px(40);
        UIWidget *tip = ui_column(&a, "pt_tip");
        tip->flags |= UI_FLOATING | UI_DRAW_BACKGROUND | UI_PASS_THROUGH;
        tip->x = 0;
        tip->y = 0;
        tip->width = ui_px(120);
        tip->height = ui_px(60);
        fastc_end(&a);

        /* Frame 2: click at (30, 20) must reach under_btn right through pt_tip! */
        fi.mouse_went_down = 2;
        fi.mouse_held = 2;
        fastc_begin(&a, &fi, NULL);
        under = ui_button(&a, "under_btn", "Click");
        under->width = ui_px(100);
        under->height = ui_px(40);
        assert(ui_clicked(&a, under));
        tip = ui_column(&a, "pt_tip");
        tip->flags |= UI_FLOATING | UI_DRAW_BACKGROUND | UI_PASS_THROUGH;
        tip->x = 0;
        tip->y = 0;
        tip->width = ui_px(120);
        tip->height = ui_px(60);
        fastc_end(&a);

        /* 4. UISignal.middle_clicked / right_clicked + 4-layer UI_POPUP z-order + ui_pointer_in_popup/ui_has_hover. */
        MemoryZero(&fi, sizeof fi);
        fi.screen_w = 400;
        fi.screen_h = 300;
        fi.dt = 0.016f;
        fi.mouse_x = 40.0f;
        fi.mouse_y = 25.0f;
        /* Frame 1: Layer-1 floating pane with button, overlaid by Layer-2 UI_POPUP at (0,0,60,60). */
        fastc_begin(&a, &fi, NULL);
        UIWidget *fp = ui_column(&a, "float_pane");
        fp->flags |= UI_FLOATING | UI_DRAW_BACKGROUND;
        fp->x = 0;
        fp->y = 0;
        fp->width = ui_px(200);
        fp->height = ui_px(120);
        ui_begin(&a, fp);
        UIWidget *tab_btn = ui_button(&a, "tab_btn", "Tab");
        tab_btn->width = ui_px(160);
        tab_btn->height = ui_px(40);
        ui_end(&a);
        UIWidget *pop = ui_column(&a, "layer2_pop");
        pop->flags |= UI_FLOATING | UI_POPUP | UI_DRAW_BACKGROUND;
        pop->x = 0;
        pop->y = 0;
        pop->width = ui_px(60);
        pop->height = ui_px(60);
        fastc_end(&a);

        /* Pointer at (40,25) is inside Layer-2 popup: ui_pointer_in_popup == 1 and tab_btn underneath is occluded. */
        fastc_begin(&a, &fi, NULL);
        assert(ui_pointer_in_floating(&a));
        assert(ui_pointer_in_popup(&a));
        assert(!ui_has_hover(&a));
        fp = ui_column(&a, "float_pane");
        fp->flags |= UI_FLOATING | UI_DRAW_BACKGROUND;
        fp->x = 0;
        fp->y = 0;
        fp->width = ui_px(200);
        fp->height = ui_px(120);
        ui_begin(&a, fp);
        tab_btn = ui_button(&a, "tab_btn", "Tab");
        tab_btn->width = ui_px(160);
        tab_btn->height = ui_px(40);
        assert(!ui_signal(&a, tab_btn).hovered);
        ui_end(&a);
        pop = ui_column(&a, "layer2_pop");
        pop->flags |= UI_FLOATING | UI_POPUP | UI_DRAW_BACKGROUND;
        pop->x = 0;
        pop->y = 0;
        pop->width = ui_px(60);
        pop->height = ui_px(60);
        fastc_end(&a);

        /* Move pointer to (100,25): over Layer-1 tab_btn (outside Layer-2 popup), middle-click fires cleanly! */
        fi.mouse_x = 100.0f;
        fi.mouse_y = 25.0f;
        fi.mouse_went_down = (1u << MOUSE_BUTTON_MIDDLE);
        fastc_begin(&a, &fi, NULL);
        assert(ui_pointer_in_floating(&a));
        assert(!ui_pointer_in_popup(&a));
        assert(ui_has_hover(&a));
        fp = ui_column(&a, "float_pane");
        fp->flags |= UI_FLOATING | UI_DRAW_BACKGROUND;
        fp->x = 0;
        fp->y = 0;
        fp->width = ui_px(200);
        fp->height = ui_px(120);
        ui_begin(&a, fp);
        tab_btn = ui_button(&a, "tab_btn", "Tab");
        tab_btn->width = ui_px(160);
        tab_btn->height = ui_px(40);
        UISignal tsig = ui_signal(&a, tab_btn);
        assert(tsig.hovered && tsig.middle_clicked && !tsig.clicked && !tsig.right_clicked);
        ui_end(&a);
        fastc_end(&a);

        fastc_shutdown(&a);
    }

    /* Unified UIWidget fat-struct pipeline: UITheme, UIRole, ui_box, pad_x/pad_y, classical vector ui_checkbox. */
    {
        const UITheme *t = ui_theme();
        assert(t != NULL);
        assert(t->panel_bg.a == 255 && t->text.a == 255 && t->primary_bg.a == 255 && t->danger_bg.a == 255);

        App a;
        fastc_init(&a, &ds, NULL);
        struct { b32 folders; } st = { .folders = 0 };
        undo_bind(&a, &st, sizeof(st));

        FrameInput fi = {0};
        fi.screen_w = 320;
        fi.screen_h = 200;

        /* Frame 1: unchecked classical checkbox + role-styled boxes. */
        fastc_begin(&a, &fi, NULL);
        UIWidget *qbtn = ui_box(&a, "qbtn", UI_INTERACTIVE);
        ui_apply_role(qbtn, UI_ROLE_QUIET);
        assert(qbtn->role == UI_ROLE_QUIET && qbtn->background.a == 0 && qbtn->bg_hot.a == 255);
        qbtn->width = ui_px(40);
        qbtn->height = ui_px(24);

        UIWidget *sbtn = ui_box(&a, "sbtn", UI_INTERACTIVE);
        ui_apply_role(sbtn, UI_ROLE_SECONDARY);
        assert(sbtn->role == UI_ROLE_SECONDARY && sbtn->background.a == 255 && sbtn->border.a == 255);
        sbtn->width = ui_px(60);
        sbtn->height = ui_px(24);

        UIWidget *pbtn = ui_box(&a, "pbtn", UI_INTERACTIVE);
        ui_apply_role(pbtn, UI_ROLE_PRIMARY);
        assert(pbtn->role == UI_ROLE_PRIMARY && pbtn->background.b > pbtn->background.r);
        pbtn->width = ui_px(60);
        pbtn->height = ui_px(24);

        UIWidget *dbtn = ui_box(&a, "dbtn", UI_INTERACTIVE);
        ui_apply_role(dbtn, UI_ROLE_DANGER);
        assert(dbtn->role == UI_ROLE_DANGER && dbtn->background.r > dbtn->background.b);
        dbtn->width = ui_px(60);
        dbtn->height = ui_px(24);

        UIWidget *chk = ui_checkbox(&a, "chk_folders", &st.folders, "Folders");
        assert((chk->flags & UI_DRAW_CHECKBOX) != 0);
        assert((chk->flags & UI_CHECKED) == 0);
        assert(cstr_eq(chk->text, "Folders"));
        chk->pad_x = 6.0f;
        chk->pad_y = 2.0f;
        fastc_end(&a);

        /* Unchecked: must NOT emit UI_ICON_CHECK. */
        int check_icons = 0;
        for (u32 i = 0; i < ds.cmd_count; ++i) {
            if (ds.cmds[i].type == DRAW_CMD_ICON && ds.cmds[i].u.icon.id == UI_ICON_CHECK) check_icons++;
        }
        assert(check_icons == 0);

        /* Click checkbox via resolved hitbox center. */
        int cx = 0, cy = 0;
        assert(fastc_find_widget_center(&a, "chk_folders", &cx, &cy));
        fi.mouse_x = (f32)cx;
        fi.mouse_y = (f32)cy;
        fi.mouse_went_down = (1u << MOUSE_BUTTON_LEFT);
        fastc_begin(&a, &fi, NULL);
        chk = ui_checkbox(&a, "chk_folders", &st.folders, "Folders");
        assert(st.folders == 1);
        assert((chk->flags & UI_CHECKED) != 0);
        assert(ui_signal(&a, chk).changed);
        fastc_end(&a);

        /* Checked: MUST emit UI_ICON_CHECK inside the classical recessed square. */
        check_icons = 0;
        for (u32 i = 0; i < ds.cmd_count; ++i) {
            if (ds.cmds[i].type == DRAW_CMD_ICON && ds.cmds[i].u.icon.id == UI_ICON_CHECK) check_icons++;
        }
        assert(check_icons == 1);

        /* Ctrl+Z undoes checkbox toggle cleanly. */
        shortcut(&a, 'z', 0);
        assert(st.folders == 0);
        shortcut(&a, 'y', 0);
        assert(st.folders == 1);

        fastc_shutdown(&a);
    }

    /* Slider mouse wheel adjustment (normal 5%, Shift fine 1%, undo) & ui_set_root_padding(0). */
    {
        typedef struct { f32 gain; } WheelState;
        WheelState st = { .gain = 0.50f };
        App a;
        fastc_init(&a, &ds, NULL);
        undo_bind(&a, &st, sizeof st);
        FrameInput fi = {0};
        fi.screen_w = 400;
        fi.screen_h = 200;

        fastc_begin(&a, &fi, NULL);
        ui_set_root_padding(&a, 0.0f);
        UIWidget *sl = ui_slider(&a, "gain_sl", &st.gain, 0.0f, 1.0f);
        sl->width = ui_px(120);
        sl->height = ui_px(24);
        sl->radius = 4.0f;
        sl->flags |= UI_NO_TEXT;
        fastc_end(&a);

        int cx = 0, cy = 0;
        assert(fastc_find_widget_center(&a, "gain_sl", &cx, &cy));
        /* Root padding = 0 places the 120x24 slider at x=0..120, y=0..24 -> center (60, 12). */
        assert(cx == 60 && cy == 12);

        /* Normal scroll up (+1) -> +0.05 */
        fi.mouse_x = (f32)cx;
        fi.mouse_y = (f32)cy;
        fi.wheel_y = 1.0f;
        fastc_begin(&a, &fi, NULL);
        ui_set_root_padding(&a, 0.0f);
        sl = ui_slider(&a, "gain_sl", &st.gain, 0.0f, 1.0f);
        sl->width = ui_px(120);
        sl->height = ui_px(24);
        assert(ui_signal(&a, sl).changed);
        fastc_end(&a);
        assert(st.gain > 0.549f && st.gain < 0.551f);

        /* Shift+scroll down (-1) -> -0.01 */
        fi.modifiers = MODIFIER_SHIFT;
        fi.wheel_y = -1.0f;
        fastc_begin(&a, &fi, NULL);
        ui_set_root_padding(&a, 0.0f);
        sl = ui_slider(&a, "gain_sl", &st.gain, 0.0f, 1.0f);
        sl->width = ui_px(120);
        sl->height = ui_px(24);
        assert(ui_signal(&a, sl).changed);
        fastc_end(&a);
        assert(st.gain > 0.539f && st.gain < 0.541f);

        /* Ctrl+Z undoes Shift step, then normal step. */
        shortcut(&a, 'z', 0);
        assert(st.gain > 0.549f && st.gain < 0.551f);
        shortcut(&a, 'z', 0);
        assert(st.gain > 0.499f && st.gain < 0.501f);

        fastc_shutdown(&a);
    }

    /* Semantic contextual cursors (automatic per widget + ui_set_cursor override). */
    {
        App a;
        fastc_init(&a, &ds, NULL);
        char text_buf[32] = "hello";
        f32 sl_val = 0.5f;
        FrameInput fi = {0};
        fi.screen_w = 400;
        fi.screen_h = 200;

        /* Frame 1: seed hitboxes; pointer away from widgets -> UI_CURSOR_DEFAULT. */
        fi.mouse_x = 380.0f;
        fi.mouse_y = 180.0f;
        fastc_begin(&a, &fi, NULL);
        UIWidget *b = ui_button(&a, "cur_btn", "Click");
        b->width = ui_px(80);
        b->height = ui_px(24);
        UIWidget *tb = ui_textbox(&a, "cur_tb", text_buf, sizeof text_buf);
        tb->width = ui_px(120);
        tb->height = ui_px(24);
        UIWidget *sl = ui_slider(&a, "cur_sl", &sl_val, 0.0f, 1.0f);
        sl->width = ui_px(120);
        sl->height = ui_px(24);
        FrameOutput out = fastc_end(&a);
        assert(out.cursor_kind == UI_CURSOR_DEFAULT);
        assert(out.want_hand_cursor == 0);

        int bx = 0, by = 0, tx = 0, ty = 0, sx = 0, sy = 0;
        assert(fastc_find_widget_center(&a, "cur_btn", &bx, &by));
        assert(fastc_find_widget_center(&a, "cur_tb", &tx, &ty));
        assert(fastc_find_widget_center(&a, "cur_sl", &sx, &sy));

        /* Hover button -> UI_CURSOR_HAND */
        fi.mouse_x = (f32)bx;
        fi.mouse_y = (f32)by;
        fastc_begin(&a, &fi, NULL);
        b = ui_button(&a, "cur_btn", "Click");
        b->width = ui_px(80);
        b->height = ui_px(24);
        tb = ui_textbox(&a, "cur_tb", text_buf, sizeof text_buf);
        tb->width = ui_px(120);
        tb->height = ui_px(24);
        sl = ui_slider(&a, "cur_sl", &sl_val, 0.0f, 1.0f);
        sl->width = ui_px(120);
        sl->height = ui_px(24);
        out = fastc_end(&a);
        assert(out.cursor_kind == UI_CURSOR_HAND);
        assert(out.want_hand_cursor == 1);

        /* Hover textbox -> UI_CURSOR_TEXT */
        fi.mouse_x = (f32)tx;
        fi.mouse_y = (f32)ty;
        fastc_begin(&a, &fi, NULL);
        b = ui_button(&a, "cur_btn", "Click");
        b->width = ui_px(80);
        b->height = ui_px(24);
        tb = ui_textbox(&a, "cur_tb", text_buf, sizeof text_buf);
        tb->width = ui_px(120);
        tb->height = ui_px(24);
        sl = ui_slider(&a, "cur_sl", &sl_val, 0.0f, 1.0f);
        sl->width = ui_px(120);
        sl->height = ui_px(24);
        out = fastc_end(&a);
        assert(out.cursor_kind == UI_CURSOR_TEXT);
        assert(out.want_hand_cursor == 0);

        /* Hold slider -> UI_CURSOR_GRABBING */
        fi.mouse_x = (f32)sx;
        fi.mouse_y = (f32)sy;
        fi.mouse_went_down = (1u << MOUSE_BUTTON_LEFT);
        fi.mouse_held = (1u << MOUSE_BUTTON_LEFT);
        fastc_begin(&a, &fi, NULL);
        b = ui_button(&a, "cur_btn", "Click");
        b->width = ui_px(80);
        b->height = ui_px(24);
        tb = ui_textbox(&a, "cur_tb", text_buf, sizeof text_buf);
        tb->width = ui_px(120);
        tb->height = ui_px(24);
        sl = ui_slider(&a, "cur_sl", &sl_val, 0.0f, 1.0f);
        sl->width = ui_px(120);
        sl->height = ui_px(24);
        out = fastc_end(&a);
        assert(out.cursor_kind == UI_CURSOR_GRABBING);

        /* Explicit ui_set_cursor override wins for that frame and resets next frame. */
        fi.mouse_went_down = 0;
        fi.mouse_held = 0;
        fi.mouse_x = 380.0f;
        fi.mouse_y = 180.0f;
        fastc_begin(&a, &fi, NULL);
        ui_set_cursor(&a, UI_CURSOR_RESIZE_EW);
        out = fastc_end(&a);
        assert(out.cursor_kind == UI_CURSOR_RESIZE_EW);

        fastc_begin(&a, &fi, NULL);
        out = fastc_end(&a);
        assert(out.cursor_kind == UI_CURSOR_DEFAULT);

        fastc_shutdown(&a);
    }

    /* Scoped per-widget font_px (ui_push_font_px / ui_pop_font_px):
     * A live-preview font-size dropdown pinned to 14px keeps both its trigger and open
     * popup items at 14px even when app.text.size previews 22px, while sibling widgets
     * outside the scope inherit app.text.size (cmd.u.text.font_px == 0.0f). */
    {
        fastc_init(&a, &ds, NULL);
        FrameInput fi = {0};
        fi.screen_w = 640;
        fi.screen_h = 480;
        const char *sizes[3] = { "14 px", "18 px", "22 px" };
        const f32 px_vals[3] = { 14.0f, 18.0f, 22.0f };
        i32 val = 0, preview = 0;

        /* Frame 1: lay out dropdown inside pinned 14px scope + sibling label outside. */
        a.text.size = px_vals[preview];
        fastc_begin(&a, &fi, NULL);
        UIWidget *lbl = ui_label(&a, "app_lbl", "App Body");
        lbl->height = ui_px(28);
        ui_push_font_px(&a, 14.0f);
        UIWidget *dd = ui_dropdown(&a, "font_dd", &val, &preview, sizes, 3);
        dd->width = ui_px(90);
        dd->height = ui_px(26);
        ui_pop_font_px(&a);
        fastc_end(&a);

        int cx = 0, cy = 0;
        assert(fastc_find_widget_center(&a, "font_dd", &cx, &cy));
        fi.mouse_x = (f32)cx;
        fi.mouse_y = (f32)cy;
        fi.mouse_went_down = 1u << MOUSE_BUTTON_LEFT;
        fi.mouse_held = 1u << MOUSE_BUTTON_LEFT;

        /* Frame 2: click trigger to open popup. */
        fastc_begin(&a, &fi, NULL);
        lbl = ui_label(&a, "app_lbl", "App Body");
        lbl->height = ui_px(28);
        ui_push_font_px(&a, 14.0f);
        dd = ui_dropdown(&a, "font_dd", &val, &preview, sizes, 3);
        dd->width = ui_px(90);
        dd->height = ui_px(26);
        ui_pop_font_px(&a);
        fastc_end(&a);

        int ox = 0, oy = 0;
        assert(fastc_find_widget_center(&a, "font_dd:22 px", &ox, &oy));
        fi.mouse_went_down = 0;
        fi.mouse_held = 0;
        fi.mouse_x = (f32)ox;
        fi.mouse_y = (f32)oy;

        /* Frame 3: hover "22 px" -> preview becomes 2. Frame 4: draw with app.text.size = 22.0f. */
        for (int step = 0; step < 2; ++step) {
            a.text.size = px_vals[preview];
            fastc_begin(&a, &fi, NULL);
            lbl = ui_label(&a, "app_lbl", "App Body");
            lbl->height = ui_px(28);
            ui_push_font_px(&a, 14.0f);
            dd = ui_dropdown(&a, "font_dd", &val, &preview, sizes, 3);
            dd->width = ui_px(90);
            dd->height = ui_px(26);
            ui_pop_font_px(&a);
            fastc_end(&a);
        }
        assert(preview == 2 && val == 0);
        assert(a.text.size == 22.0f);

        int saw_body = 0, saw_pinned = 0;
        for (u32 i = 0; i < ds.cmd_count; ++i) {
            if (ds.cmds[i].type != DRAW_CMD_TEXT) continue;
            const char *txt = ds.text + ds.cmds[i].u.text.text_off;
            if (ds.cmds[i].u.text.text_len == 8 && MemoryMatch(txt, "App Body", 8)) {
                assert(ds.cmds[i].u.text.font_px == 0.0f);
                saw_body++;
            } else if (ds.cmds[i].u.text.text_len == 5 && MemoryMatch(txt, "22 px", 5)) {
                assert(ds.cmds[i].u.text.font_px == 14.0f);
                saw_pinned++;
            }
        }
        assert(saw_body == 1 && saw_pinned >= 2); /* trigger label + popup item both pinned at 14px */
        assert(ds.font_px == 22.0f);

        /* Blitting child DrawStream (22px) into a 14px parent (e.g. Applet Preview in ManagerC)
         * must resolve child's inherited 0.0f text to 22px while keeping pinned dropdown text at 14px! */
        DrawStream parent_ds = {0};
        draw_stream_init(&parent_ds);
        App parent;
        fastc_init(&parent, &parent_ds, NULL);
        parent.text.size = 14.0f;
        fastc_begin(&parent, &fi, NULL);
        UIWidget *host_surf = ui_column(&parent, "preview_surf");
        host_surf->width = ui_fill();
        host_surf->height = ui_fill();
        const DrawStream *child_ptr = &ds;
        ui_custom_draw(&parent, host_surf, blit_child_stream_cb, &child_ptr, sizeof(child_ptr));
        fastc_end(&parent);

        int blit_body = 0, blit_pinned = 0;
        for (u32 i = 0; i < parent_ds.cmd_count; ++i) {
            if (parent_ds.cmds[i].type != DRAW_CMD_TEXT) continue;
            const char *txt = parent_ds.text + parent_ds.cmds[i].u.text.text_off;
            if (parent_ds.cmds[i].u.text.text_len == 8 && MemoryMatch(txt, "App Body", 8)) {
                assert(parent_ds.cmds[i].u.text.font_px == 22.0f);
                blit_body++;
            } else if (parent_ds.cmds[i].u.text.text_len == 5 && MemoryMatch(txt, "22 px", 5)) {
                assert(parent_ds.cmds[i].u.text.font_px == 14.0f);
                blit_pinned++;
            }
        }
        assert(blit_body == 1 && blit_pinned >= 2);
        fastc_shutdown(&parent);
        draw_stream_free(&parent_ds);
        fastc_shutdown(&a);
    }

    draw_stream_free(&ds);

    /* Freestanding cstr_fmt / sb_fmt formatting coverage. */
    {
        char buf[128];
        isize n = cstr_fmt(buf, sizeof buf, "%d %u %lld %llu %04x %04X %% %c",
                           -42, 7u, (i64)-9000000000LL, (u64)123456789012ULL,
                           0x2aU, 0x2aU, 'Z');
        assert(n > 0 && cstr_eq(buf, "-42 7 -9000000000 123456789012 002a 002A % Z"));

        cstr_fmt(buf, sizeof buf, "%.2f %+d %-4s %4s %.*s %*d",
                 3.14159, 5, "hi", "ok", 3, "abcdef", 4, 9);
        assert(cstr_eq(buf, "3.14 +5 hi     ok abc    9"));

        cstr_fmt(buf, sizeof buf, "%g %g %.1f", 0.0, 12.5, -0.05);
        assert(cstr_eq(buf, "0 12.5 -0.1"));

        cstr_fmt(buf, sizeof buf, "%p", (void *)(uptr)0x1234);
        assert(cstr_eq(buf, "0x1234"));

        char tiny[6];
        isize truncated = cstr_fmt(tiny, sizeof tiny, "hello world");
        assert(truncated == 11 && cstr_eq(tiny, "hello"));

        char sbuf_mem[32];
        StrBuf sb = sb_from_buf(sbuf_mem, sizeof sbuf_mem);
        sb_fmt(&sb, "a=%d", 1);
        sb_fmt(&sb, " b=%s", "two");
        assert(cstr_eq(sb_cstr_out(&sb), "a=1 b=two"));
    }

    /* Textbox selection, caret navigation, mouse drag/double/triple click, and Ctrl+A/C/X/V. */
    {
        DrawStream tds;
        draw_stream_init(&tds);
        HostAPI thost;
        MemoryZero(&thost, sizeof(thost));
        thost.api_version = PLATFORM_PLUGIN_API_VERSION;
        thost.struct_size = (u32)sizeof(thost);
        thost.set_clipboard = ui_test_set_clipboard;

        App ta;
        fastc_init(&ta, &tds, &thost);
        ta.text.size = 16.0f;
        char path[256] = "C:/Users/Alice/Music";
        undo_bind(&ta, path, sizeof(path));

        FrameInput fi = {0};
        fi.screen_w = 400;
        fi.screen_h = 200;
        fi.time_ns = 100000000ULL;

        /* Frame 1: author mono textbox and focus it. */
        fastc_begin(&ta, &fi, NULL);
        UIWidget *tb = ui_textbox(&ta, "path", path, (i32)sizeof(path));
        tb->flags |= UI_MONO;
        tb->width = ui_px(300);
        tb->height = ui_px(28);
        ui_focus(&ta, tb);
        fastc_end(&ta);

        /* Ctrl+A -> Ctrl+C copies entire path. */
        g_ui_test_clip[0] = '\0';
        fi = (FrameInput){ .screen_w = 400, .screen_h = 200, .modifiers = MODIFIER_CTRL };
        fi.keys_went_down['a' >> 5] |= 1u << ('a' & 31);
        fastc_begin(&ta, &fi, NULL);
        tb = ui_textbox(&ta, "path", path, (i32)sizeof(path));
        tb->flags |= UI_MONO;
        tb->width = ui_px(300);
        tb->height = ui_px(28);
        fastc_end(&ta);

        fi = (FrameInput){ .screen_w = 400, .screen_h = 200, .modifiers = MODIFIER_CTRL };
        fi.keys_went_down['c' >> 5] |= 1u << ('c' & 31);
        fastc_begin(&ta, &fi, NULL);
        tb = ui_textbox(&ta, "path", path, (i32)sizeof(path));
        tb->flags |= UI_MONO;
        tb->width = ui_px(300);
        tb->height = ui_px(28);
        fastc_end(&ta);
        assert(cstr_eq(g_ui_test_clip, "C:/Users/Alice/Music"));

        /* Typing/pasting with full selection replaces the entire buffer! */
        fi = (FrameInput){ .screen_w = 400, .screen_h = 200 };
        const char *pasted = "/home/bob/tracks";
        fi.text_len = (u32)cstr_len(pasted);
        MemoryCopy(fi.text, pasted, fi.text_len);
        fastc_begin(&ta, &fi, NULL);
        tb = ui_textbox(&ta, "path", path, (i32)sizeof(path));
        tb->flags |= UI_MONO;
        tb->width = ui_px(300);
        tb->height = ui_px(28);
        fastc_end(&ta);
        assert(cstr_eq(path, "/home/bob/tracks"));

        /* Ctrl+Shift+Left selects last word ("tracks"), Ctrl+X cuts it to clipboard. */
        fi = (FrameInput){ .screen_w = 400, .screen_h = 200, .modifiers = MODIFIER_CTRL | MODIFIER_SHIFT };
        fi.keys_went_down[KEY_LEFT >> 5] |= 1u << (KEY_LEFT & 31);
        fastc_begin(&ta, &fi, NULL);
        tb = ui_textbox(&ta, "path", path, (i32)sizeof(path));
        tb->flags |= UI_MONO;
        tb->width = ui_px(300);
        tb->height = ui_px(28);
        fastc_end(&ta);

        fi = (FrameInput){ .screen_w = 400, .screen_h = 200, .modifiers = MODIFIER_CTRL };
        fi.keys_went_down['x' >> 5] |= 1u << ('x' & 31);
        fastc_begin(&ta, &fi, NULL);
        tb = ui_textbox(&ta, "path", path, (i32)sizeof(path));
        tb->flags |= UI_MONO;
        tb->width = ui_px(300);
        tb->height = ui_px(28);
        fastc_end(&ta);
        assert(cstr_eq(g_ui_test_clip, "tracks"));
        assert(cstr_eq(path, "/home/bob/"));

        /* Home -> Right -> Delete removes 'h' ("/ome/bob/"), then typing 'h' inserts mid-string. */
        fi = (FrameInput){ .screen_w = 400, .screen_h = 200 };
        fi.keys_went_down[KEY_HOME >> 5] |= 1u << (KEY_HOME & 31);
        fastc_begin(&ta, &fi, NULL);
        tb = ui_textbox(&ta, "path", path, (i32)sizeof(path));
        tb->flags |= UI_MONO;
        tb->width = ui_px(300);
        tb->height = ui_px(28);
        fastc_end(&ta);

        fi = (FrameInput){ .screen_w = 400, .screen_h = 200 };
        fi.keys_went_down[KEY_RIGHT >> 5] |= 1u << (KEY_RIGHT & 31);
        fastc_begin(&ta, &fi, NULL);
        tb = ui_textbox(&ta, "path", path, (i32)sizeof(path));
        tb->flags |= UI_MONO;
        tb->width = ui_px(300);
        tb->height = ui_px(28);
        fastc_end(&ta);

        fi = (FrameInput){ .screen_w = 400, .screen_h = 200 };
        fi.keys_went_down[KEY_DELETE >> 5] |= 1u << (KEY_DELETE & 31);
        fastc_begin(&ta, &fi, NULL);
        tb = ui_textbox(&ta, "path", path, (i32)sizeof(path));
        tb->flags |= UI_MONO;
        tb->width = ui_px(300);
        tb->height = ui_px(28);
        fastc_end(&ta);
        assert(cstr_eq(path, "/ome/bob/"));

        fi = (FrameInput){ .screen_w = 400, .screen_h = 200, .text_len = 1 };
        fi.text[0] = 'h';
        fastc_begin(&ta, &fi, NULL);
        tb = ui_textbox(&ta, "path", path, (i32)sizeof(path));
        tb->flags |= UI_MONO;
        tb->width = ui_px(300);
        tb->height = ui_px(28);
        fastc_end(&ta);
        assert(cstr_eq(path, "/home/bob/"));

        /* Double-click over "home" (x around 10+6+30=46) selects "home", Ctrl+C copies "home". */
        fi = (FrameInput){ .screen_w = 400, .screen_h = 200, .time_ns = 200000000ULL,
                           .mouse_x = 42.0f, .mouse_y = 24.0f,
                           .mouse_went_down = 1u << MOUSE_BUTTON_LEFT,
                           .mouse_held = 1u << MOUSE_BUTTON_LEFT };
        fastc_begin(&ta, &fi, NULL);
        tb = ui_textbox(&ta, "path", path, (i32)sizeof(path));
        tb->flags |= UI_MONO;
        tb->width = ui_px(300);
        tb->height = ui_px(28);
        fastc_end(&ta);

        fi.time_ns = 300000000ULL;
        fastc_begin(&ta, &fi, NULL);
        tb = ui_textbox(&ta, "path", path, (i32)sizeof(path));
        tb->flags |= UI_MONO;
        tb->width = ui_px(300);
        tb->height = ui_px(28);
        fastc_end(&ta);

        fi = (FrameInput){ .screen_w = 400, .screen_h = 200, .modifiers = MODIFIER_CTRL };
        fi.keys_went_down['c' >> 5] |= 1u << ('c' & 31);
        fastc_begin(&ta, &fi, NULL);
        tb = ui_textbox(&ta, "path", path, (i32)sizeof(path));
        tb->flags |= UI_MONO;
        tb->width = ui_px(300);
        tb->height = ui_px(28);
        fastc_end(&ta);
        assert(cstr_eq(g_ui_test_clip, "home"));

        fastc_shutdown(&ta);
        draw_stream_free(&tds);
    }

    /* Read-only textbox: select/copy only, no edits, multi-click grows selection. */
    {
        DrawStream rds;
        draw_stream_init(&rds);
        HostAPI rhost;
        MemoryZero(&rhost, sizeof(rhost));
        rhost.api_version = PLATFORM_PLUGIN_API_VERSION;
        rhost.struct_size = (u32)sizeof(rhost);
        rhost.set_clipboard = ui_test_set_clipboard;

        App ra;
        fastc_init(&ra, &rds, &rhost);
        ra.text.size = 16.0f;

        FrameInput fi = {0};
        fi.screen_w = 400;
        fi.screen_h = 200;
        fi.time_ns = 100000000ULL;

        fastc_begin(&ra, &fi, NULL);
        UIWidget *rtb = ro_textbox(&ra, "/home/bob/");
        assert((rtb->flags & UI_READONLY) && !(rtb->flags & UI_FOCUS_UNDERLINE));
        ui_focus(&ra, rtb);
        fastc_end(&ra);

        /* Ctrl+A -> Ctrl+C copies all. */
        g_ui_test_clip[0] = '\0';
        fi = (FrameInput){ .screen_w = 400, .screen_h = 200, .modifiers = MODIFIER_CTRL };
        fi.keys_went_down['a' >> 5] |= 1u << ('a' & 31);
        fastc_begin(&ra, &fi, NULL);
        rtb = ro_textbox(&ra, "/home/bob/");
        fastc_end(&ra);
        fi = (FrameInput){ .screen_w = 400, .screen_h = 200, .modifiers = MODIFIER_CTRL };
        fi.keys_went_down['c' >> 5] |= 1u << ('c' & 31);
        fastc_begin(&ra, &fi, NULL);
        rtb = ro_textbox(&ra, "/home/bob/");
        fastc_end(&ra);
        assert(cstr_eq(g_ui_test_clip, "/home/bob/"));

        /* Typing, backspace, delete, paste and cut are ignored. */
        fi = (FrameInput){ .screen_w = 400, .screen_h = 200 };
        fi.text_len = 3;
        MemoryCopy(fi.text, "xyz", 3);
        fi.keys_went_down[KEY_BACKSPACE >> 5] |= 1u << (KEY_BACKSPACE & 31);
        fi.keys_went_down[KEY_DELETE >> 5] |= 1u << (KEY_DELETE & 31);
        fastc_begin(&ra, &fi, NULL);
        rtb = ro_textbox(&ra, "/home/bob/");
        assert(!ui_signal(&ra, rtb).changed);
        fastc_end(&ra);
        fi = (FrameInput){ .screen_w = 400, .screen_h = 200, .modifiers = MODIFIER_CTRL };
        fi.keys_went_down['x' >> 5] |= 1u << ('x' & 31);
        g_ui_test_clip[0] = '\0';
        fastc_begin(&ra, &fi, NULL);
        rtb = ro_textbox(&ra, "/home/bob/");
        fastc_end(&ra);
        assert(g_ui_test_clip[0] == '\0');
        fi = (FrameInput){ .screen_w = 400, .screen_h = 200, .modifiers = MODIFIER_CTRL };
        fi.keys_went_down['a' >> 5] |= 1u << ('a' & 31);
        fastc_begin(&ra, &fi, NULL);
        rtb = ro_textbox(&ra, "/home/bob/");
        fastc_end(&ra);
        fi = (FrameInput){ .screen_w = 400, .screen_h = 200, .modifiers = MODIFIER_CTRL };
        fi.keys_went_down['c' >> 5] |= 1u << ('c' & 31);
        fastc_begin(&ra, &fi, NULL);
        rtb = ro_textbox(&ra, "/home/bob/");
        fastc_end(&ra);
        assert(cstr_eq(g_ui_test_clip, "/home/bob/"));

        /* Double-click selects a word; the next click grows to the whole value. */
        fi = (FrameInput){ .screen_w = 400, .screen_h = 200, .time_ns = 200000000ULL,
                           .mouse_x = 42.0f, .mouse_y = 24.0f,
                           .mouse_went_down = 1u << MOUSE_BUTTON_LEFT,
                           .mouse_held = 1u << MOUSE_BUTTON_LEFT };
        fastc_begin(&ra, &fi, NULL);
        rtb = ro_textbox(&ra, "/home/bob/");
        fastc_end(&ra);
        fi.time_ns = 300000000ULL;
        fastc_begin(&ra, &fi, NULL);
        rtb = ro_textbox(&ra, "/home/bob/");
        fastc_end(&ra);
        fi = (FrameInput){ .screen_w = 400, .screen_h = 200, .modifiers = MODIFIER_CTRL };
        fi.keys_went_down['c' >> 5] |= 1u << ('c' & 31);
        g_ui_test_clip[0] = '\0';
        fastc_begin(&ra, &fi, NULL);
        rtb = ro_textbox(&ra, "/home/bob/");
        fastc_end(&ra);
        assert(cstr_eq(g_ui_test_clip, "home"));
        fi = (FrameInput){ .screen_w = 400, .screen_h = 200, .time_ns = 400000000ULL,
                           .mouse_x = 42.0f, .mouse_y = 24.0f,
                           .mouse_went_down = 1u << MOUSE_BUTTON_LEFT,
                           .mouse_held = 1u << MOUSE_BUTTON_LEFT };
        fastc_begin(&ra, &fi, NULL);
        rtb = ro_textbox(&ra, "/home/bob/");
        fastc_end(&ra);
        fi = (FrameInput){ .screen_w = 400, .screen_h = 200, .modifiers = MODIFIER_CTRL };
        fi.keys_went_down['c' >> 5] |= 1u << ('c' & 31);
        g_ui_test_clip[0] = '\0';
        fastc_begin(&ra, &fi, NULL);
        rtb = ro_textbox(&ra, "/home/bob/");
        fastc_end(&ra);
        assert(cstr_eq(g_ui_test_clip, "/home/bob/"));

        fastc_shutdown(&ra);
        draw_stream_free(&rds);
    }

    /* Mutable UITheme presets, contrast checks, switching, and OKLab accent derivation. */
    {
        assert(ui_theme_active_id() == UI_THEME_SLATE_DARK);
        for (int id = 0; id < UI_THEME_COUNT; ++id) {
            const UITheme *p = ui_theme_preset((UIThemeId)id);
            const char *name = ui_theme_preset_name((UIThemeId)id);
            assert(p != NULL && name != NULL && name[0] != '\0');
            assert(p->canvas_bg.a == 255 && p->panel_bg.a == 255 && p->text.a == 255);
            assert(p->ok.a == 255 && p->warn.a == 255 && p->err.a == 255);
            assert(p->accent_subtle.a == 255 && p->row_hover.a == 255);
            assert(p->row_selected.a == 255 && p->row_playing.a == 255);
            assert(p->text_on_accent.a == 255 && p->scrim.a > 0);
            f32 bg_l = oklab_from_srgb(p->canvas_bg).L;
            f32 fg_l = oklab_from_srgb(p->text).L;
            if (id == UI_THEME_PAPER_LIGHT) {
                assert(p->is_light == 1);
                assert(bg_l > fg_l + 0.50f);
            } else {
                assert(p->is_light == 0);
                assert(fg_l > bg_l + 0.50f);
            }
            /* Primary button text_on_accent must contrast cleanly with primary_bg. */
            f32 pbg_l = oklab_from_srgb(p->primary_bg).L;
            f32 pfg_l = oklab_from_srgb(p->text_on_accent).L;
            assert((pfg_l - pbg_l > 0.35f) || (pbg_l - pfg_l > 0.35f));
        }

        /* Switching presets updates ui_theme() and ui_theme_active_id(). */
        ui_set_theme_preset(UI_THEME_PAPER_LIGHT);
        assert(ui_theme_active_id() == UI_THEME_PAPER_LIGHT);
        assert(ui_theme()->is_light == 1);
        assert(oklab_from_srgb(ui_theme()->canvas_bg).L > oklab_from_srgb(ui_theme()->text).L);

        /* Deriving a custom accent updates accent tokens without corrupting canvas_bg/panel_bg/text. */
        const UITheme *light_base = ui_theme_preset(UI_THEME_PAPER_LIGHT);
        UITheme light_amber = ui_theme_with_accent(light_base, draw_color(210, 130, 24, 255));
        assert(light_amber.canvas_bg.r == light_base->canvas_bg.r);
        assert(light_amber.canvas_bg.g == light_base->canvas_bg.g);
        assert(light_amber.canvas_bg.b == light_base->canvas_bg.b);
        assert(light_amber.text.r == light_base->text.r && light_amber.text.b == light_base->text.b);
        assert(light_amber.primary_bg.r > light_amber.primary_bg.b);
        assert(light_amber.accent_fill.r > light_amber.accent_fill.b);
        assert(light_amber.is_light == 1);

        ui_set_theme(&light_amber);
        assert(ui_theme()->primary_bg.r > ui_theme()->primary_bg.b);

        const UITheme *dark_base = ui_theme_preset(UI_THEME_SLATE_DARK);
        UITheme dark_green = ui_theme_with_accent(dark_base, draw_color(48, 190, 120, 255));
        assert(dark_green.canvas_bg.r == dark_base->canvas_bg.r);
        assert(dark_green.canvas_bg.g == dark_base->canvas_bg.g);
        assert(dark_green.canvas_bg.b == dark_base->canvas_bg.b);
        assert(dark_green.panel_bg.r == dark_base->panel_bg.r);
        assert(dark_green.primary_bg.g > dark_green.primary_bg.r);
        assert(dark_green.accent_fill.g > dark_green.accent_fill.r);
        assert(oklab_from_srgb(dark_green.text_on_accent).L > oklab_from_srgb(dark_green.primary_bg).L + 0.40f);

        /* Reset to default Slate Dark so subsequent runs/tests remain deterministic. */
        ui_set_theme_preset(UI_THEME_SLATE_DARK);
        assert(ui_theme_active_id() == UI_THEME_SLATE_DARK);
        assert(ui_theme()->is_light == 0);
    }

    /* Mouse Back/Forward buttons trigger Undo/Redo cleanly and yield to active left-mouse drag. */
    {
        typedef struct {
            i32 val;
        } MouseUndoState;
        DrawStream mds;
        draw_stream_init(&mds);
        App ma;
        fastc_init(&ma, &mds, NULL);
        MouseUndoState ms = { 10 };
        undo_bind(&ma, &ms, sizeof(ms));

        undo_push(&ma, &ms.val, sizeof(ms.val));
        ms.val = 20;
        undo_commit(&ma);

        undo_push(&ma, &ms.val, sizeof(ms.val));
        ms.val = 30;
        undo_commit(&ma);

        /* Active left-mouse drag suppresses Mouse Back undo. */
        FrameInput fi = (FrameInput){ .screen_w = 320, .screen_h = 240,
                                      .mouse_held = 1u << MOUSE_BUTTON_LEFT,
                                      .mouse_went_down = 1u << MOUSE_BUTTON_BACK };
        fastc_begin(&ma, &fi, NULL);
        fastc_end(&ma);
        assert(ms.val == 30);

        /* Simultaneous Back+Forward press is a no-op. */
        fi = (FrameInput){ .screen_w = 320, .screen_h = 240,
                           .mouse_went_down = (1u << MOUSE_BUTTON_BACK) | (1u << MOUSE_BUTTON_FORWARD) };
        fastc_begin(&ma, &fi, NULL);
        fastc_end(&ma);
        assert(ms.val == 30);

        /* Pending edit is committed before Mouse Back undoes. */
        undo_push(&ma, &ms.val, sizeof(ms.val));
        ms.val = 40;
        fi = (FrameInput){ .screen_w = 320, .screen_h = 240,
                           .mouse_went_down = 1u << MOUSE_BUTTON_BACK };
        fastc_begin(&ma, &fi, NULL);
        fastc_end(&ma);
        assert(ms.val == 30);

        /* Two more Mouse Back clicks undo back to 20, then 10. */
        fastc_begin(&ma, &fi, NULL);
        fastc_end(&ma);
        assert(ms.val == 20);
        fastc_begin(&ma, &fi, NULL);
        fastc_end(&ma);
        assert(ms.val == 10);

        /* Active left-mouse drag suppresses Mouse Forward redo. */
        fi = (FrameInput){ .screen_w = 320, .screen_h = 240,
                           .mouse_held = 1u << MOUSE_BUTTON_LEFT,
                           .mouse_went_down = 1u << MOUSE_BUTTON_FORWARD };
        fastc_begin(&ma, &fi, NULL);
        fastc_end(&ma);
        assert(ms.val == 10);

        /* Mouse Forward restores 20, then 30, then 40. */
        fi = (FrameInput){ .screen_w = 320, .screen_h = 240,
                           .mouse_went_down = 1u << MOUSE_BUTTON_FORWARD };
        fastc_begin(&ma, &fi, NULL);
        fastc_end(&ma);
        assert(ms.val == 20);
        fastc_begin(&ma, &fi, NULL);
        fastc_end(&ma);
        assert(ms.val == 30);
        fastc_begin(&ma, &fi, NULL);
        fastc_end(&ma);
        assert(ms.val == 40);

        fastc_shutdown(&ma);
        draw_stream_free(&mds);
    }

    os_stdout_fmt("ui tests passed\n");
    return 0;
}
