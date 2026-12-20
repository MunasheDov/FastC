#undef draw
#undef setup
void setup(App *app, AppState *st) {}
void draw(App *app, AppState *st) {
    static i32 started;
    if (!started) {
        started = 1;
        MemoryZero(st, sizeof(*st));
        trial_setup(app, st);
    }
    trial_draw(app, st);
}
