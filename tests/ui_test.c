#include "fastc.h"
#include <assert.h>
#include <stdio.h>
static int width(mu_Font f,const char *s,int len) { (void)f; if(len<0) { len=0; while(s[len])len++; } return len*9; }
static int height(mu_Font f) { (void)f; return 18; }
static UIWidget *scene(App *a) {
    UIWidget *col=ui_column(a,"column"); col->width=ui_fill();
    ui_begin(a,col); UIWidget *row=ui_row(a,"row"); row->width=ui_fill();
    ui_begin(a,row); ui_push_size(a,ui_fill(),ui_px(32));
    UIWidget *b=ui_button(a,"button","Button %d",1); ui_button(a,"other","Other");
    ui_pop_size(a); ui_end(a); ui_end(a); return b;
}
static void paint(App *a, mu_Rect bounds, void *data) {
    assert(bounds.x==10 && bounds.y==10 && bounds.w==147 && bounds.h==32);
    (*(int *)data)++;
    assert(app_rect(a,0,0,320,240,mu_color(1,2,3,255)));
}
int main(void) {
    static mu_Context ctx; mu_init(&ctx); ctx.text_width=width; ctx.text_height=height;
    App a; fastc_init(&a,&ctx,NULL); assert(a.text.size==18);
    FrameInput in={0}; in.screen_w=320; in.screen_h=240; in.mouse_x=20; in.mouse_y=20;
    fastc_begin(&a,&in,NULL); UIWidget *b=scene(&a); assert(!ui_signal(&a,b).hovered); fastc_end(&a);
    mu_Command *cmd=NULL; int rects=0;
    while(mu_next_command(&ctx,&cmd)) if(cmd->type==MU_COMMAND_RECT) { if(cmd->rect.rect.y==10 && cmd->rect.rect.h==32) { assert(cmd->rect.rect.w==147); rects++; } }
    assert(rects==2);
    int calls=0, seen=0;
    fastc_begin(&a,&in,NULL); b=scene(&a);
    b->custom_draw=paint; b->draw_data=&calls;
    assert(app_rect(&a,0,0,4,4,mu_color(1,2,3,255)));
    fastc_end(&a);
    mu_Rect clip={0}; cmd=NULL;
    while(mu_next_command(&ctx,&cmd)) {
        if(cmd->type==MU_COMMAND_CLIP) clip=cmd->clip.rect;
        if(cmd->type==MU_COMMAND_SDF) {
            assert(clip.w==(seen?320:147));
            assert(cmd->sdf.rect.w==(seen?4:320));
            seen++;
        }
    }
    assert(calls==1 && seen==2);
    in.mouse_went_down=2; in.mouse_held=2;
    fastc_begin(&a,&in,NULL); b=scene(&a); assert(ui_signal(&a,b).pressed); assert(!ui_clicked(&a,b)); fastc_end(&a);
    in.mouse_went_down=0; in.mouse_held=0; in.mouse_went_up=2;
    fastc_begin(&a,&in,NULL); b=scene(&a); assert(ui_clicked(&a,b)); assert(ui_clicked(&a,b)); fastc_end(&a);
    in.resized=1; fastc_begin(&a,&in,NULL); b=scene(&a); assert(!ui_signal(&a,b).hovered); fastc_end(&a);
    fastc_reset_ui(&a); in.resized=0; fastc_begin(&a,&in,NULL); b=scene(&a); assert(!ui_clicked(&a,b)); fastc_end(&a);
    /* Disabled widgets neither click nor retain capture. */
    in.mouse_went_up=0; in.mouse_went_down=2; in.mouse_held=2;
    fastc_begin(&a,&in,NULL); b=scene(&a); b->flags|=UI_DISABLED;
    assert(!ui_signal(&a,b).pressed); fastc_end(&a);
    in.mouse_went_down=0; in.mouse_went_up=2; in.mouse_held=0;
    fastc_begin(&a,&in,NULL); b=scene(&a); assert(!ui_clicked(&a,b)); fastc_end(&a);

    /* UTF-8 insertion is atomic even when only part of a codepoint fits. */
    fastc_reset_ui(&a); in.mouse_went_up=0;
    char text[5]="";
    fastc_begin(&a,&in,NULL); ui_textbox(&a,"edit",text,sizeof(text)); fastc_end(&a);
    in.mouse_went_down=2; in.mouse_held=2;
    in.text_len=3; in.text[0]=0xe2; in.text[1]=0x82; in.text[2]=0xac;
    fastc_begin(&a,&in,NULL); b=ui_textbox(&a,"edit",text,sizeof(text));
    assert(ui_signal(&a,b).changed); assert((unsigned char)text[0]==0xe2 && text[3]==0); fastc_end(&a);
    in.mouse_went_down=0;
    fastc_begin(&a,&in,NULL); b=ui_textbox(&a,"edit",text,sizeof(text));
    assert(!ui_signal(&a,b).changed && text[3]==0); fastc_end(&a);
    in.text_len=0; in.keys_went_down[KEY_BACKSPACE/32]|=1u<<(KEY_BACKSPACE%32);
    fastc_begin(&a,&in,NULL); b=ui_textbox(&a,"edit",text,sizeof(text));
    assert(ui_signal(&a,b).changed && text[0]==0); b->flags|=UI_DISABLED; fastc_end(&a);
    in.keys_went_down[KEY_BACKSPACE/32]=0;
    in.text_len=1; in.text[0]='x';
    fastc_begin(&a,&in,NULL); b=ui_textbox(&a,"edit",text,sizeof(text));
    assert(!ui_signal(&a,b).changed && text[3]==0); fastc_end(&a);
    fastc_reset_ui(&a); a.text.size=16;
    fastc_begin(&a,&in,NULL);
    UIWidget *modal=ui_column(&a,"modal");
    modal->flags|=UI_FLOATING; modal->x=2; modal->y=3;
    modal->width=ui_px(120); modal->height=ui_px(40);
    ui_begin(&a,modal);
    b=ui_label(&a,"mono","Wi"); b->flags|=UI_MONO|UI_DRAW_BACKGROUND;
    ui_end(&a);
    ui_button(&a,"behind","Behind");
    fastc_end(&a);
    int mono=0, flow=0; cmd=NULL;
    while(mu_next_command(&ctx,&cmd)) {
        if(cmd->type==MU_COMMAND_RECT && cmd->rect.rect.x==2) {
            assert(cmd->rect.rect.y==3 && cmd->rect.rect.w==20); mono++;
        }
        if(cmd->type==MU_COMMAND_TEXT) {
            if(cmd->text.font==FONT_MONO_TAG) { assert(flow); mono++; }
            else { assert(cmd->text.pos.y==16); flow++; }
        }
    }
    assert(mono==2 && flow==1);
    fastc_begin(&a,&in,NULL);
    assert(!ui_signal(&a,ui_button(&a,"behind","Behind")).hovered);
    ui_focus(&a,ui_textbox(&a,"focus",text,sizeof(text)));
    fastc_end(&a);
    int underline=0; cmd=NULL;
    while(mu_next_command(&ctx,&cmd)) if(cmd->type==MU_COMMAND_RECT && cmd->rect.rect.h==2) underline++;
    assert(underline==1);
    fastc_begin(&a,&in,NULL);
    ui_textbox(&a,"focus",text,sizeof(text)); assert(text[0]=='x');
    ui_focus(&a,NULL); fastc_end(&a);
    fastc_begin(&a,&in,NULL);
    ui_textbox(&a,"focus",text,sizeof(text)); assert(!text[1]); fastc_end(&a);
    mu_Color color=mu_color(1,2,3,255);
    assert(!app_rect(&a,0,0,1,1,color));
    fastc_begin(&a,&in,NULL);
    ui_label(&a,"clip","Clipped")->width=ui_px(3);
    AppRect *r=app_rect(&a,-2.5f,8,60,30,color);
    assert(r && r->colors[3].b==3 && r->border==0);
    r->colors[2].g=55; r->radii[3]=9; r->border=3; r->softness=2;
    for(int i=1;i<1024;i++) assert(app_rect(&a,i,0,2,2,color));
    assert(!app_rect(&a,0,0,1,1,color));
    fastc_end(&a);
    int count=0; cmd=NULL; clip=(mu_Rect){0};
    while(mu_next_command(&ctx,&cmd)) {
        if(cmd->type==MU_COMMAND_CLIP) clip=cmd->clip.rect;
        if(cmd->type!=MU_COMMAND_SDF) continue;
        assert(clip.x==0 && clip.y==0 && clip.w==320 && clip.h==240);
        AppRect v=cmd->sdf.rect;
        if(!count) {
            assert(v.x==-2.5f && v.w==60 && v.colors[2].g==55);
            assert(v.radii[3]==9 && v.border==3 && v.softness==2);
        } else assert(v.x==count);
        count++;
    }
    assert(count==1024);
    fastc_begin(&a,&in,NULL); fastc_end(&a);
    cmd=NULL; while(mu_next_command(&ctx,&cmd)) assert(cmd->type!=MU_COMMAND_SDF);
    fastc_shutdown(&a); assert(!a.ui);
    /* Full supported capacity, without the independent renderer command limit. */
    fastc_init(&a,NULL,NULL); fastc_begin(&a,&in,NULL);
    for(int i=0;i<1023;i++) { char key[24]; snprintf(key,sizeof(key),"item-%d",i); assert(ui_label(&a,key,"item")); }
    fastc_end(&a); fastc_shutdown(&a);
    puts("ui tests passed"); return 0;
}
