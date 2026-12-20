#include "test_api.h"

b32 scenario_demo(void) {
    STEP();
    CHECK("dump state counter", "counter = 0\n");
    CLICK("increment");
    STEP();
    CHECK("dump state counter", "counter = 1\n");
    CHECK("dump layout text", "Counter: 1 ");
    CHECK("input keydown ctrl", "OK");
    KEY("z");
    STEP();
    CHECK("input keyup ctrl", "OK");
    STEP();
    CHECK("dump state counter", "counter = 0\n");
    CHECK("input keydown ctrl", "OK");
    KEY("y");
    STEP();
    CHECK("input keyup ctrl", "OK");
    STEP();
    CHECK("dump state counter", "counter = 1\n");
    CHECK("reload force", "state_migrated=1");
    STEP();
    CHECK("dump state counter", "counter = 1\n");
    CHECK("dump layout text", "Counter: 1 ");
    CLICK("reset");
    STEP();
    CHECK("dump state counter", "counter = 0\n");
    return 1;
}

b32 scenario_restore(void) {
    CHECK("fixture save clean", "OK fixture save");
    for (i32 i = 0; i < 2; ++i) {
        STEP();
        CLICK("increment");
        STEP();
        CHECK("dump state counter", "counter = 1\n");
        CLICK("increment");
        CHECK("fixture restore clean", "OK fixture restore");
        STEP();
        CHECK("dump state counter", "counter = 0\n");
        CHECK("dump layout text", "Counter: 0 ");
    }
    return 1;
}
