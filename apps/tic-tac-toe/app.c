#include "fastc_widgets.h"
#include "app_state.h"

/* Win-checking lines: rows, columns, diagonals (row-major indices 0..8). */
static const i32 LINES[8][3] = {
    {0, 1, 2}, {3, 4, 5}, {6, 7, 8},   /* rows */
    {0, 3, 6}, {1, 4, 7}, {2, 5, 8},   /* columns */
    {0, 4, 8}, {2, 4, 6}               /* diagonals */
};

static void check_winner(AppState *st) {
    st->winner = 0;
    for (i32 i = 0; i < 8; i++) {
        const i32 *l = LINES[i];
        if (st->board[l[0]] != 0 &&
            st->board[l[0]] == st->board[l[1]] &&
            st->board[l[1]] == st->board[l[2]]) {
            st->winner = st->board[l[0]];
            st->win_line[0] = l[0];
            st->win_line[1] = l[1];
            st->win_line[2] = l[2];
            return;
        }
    }
    b32 full = 1;
    for (i32 i = 0; i < 9; i++) {
        if (st->board[i] == 0) {
            full = 0;
            break;
        }
    }
    st->winner = full ? 3 : 0;
}

static void reset_game(App *app, AppState *st) {
    undo_push(app, st, sizeof(*st));
    for (i32 i = 0; i < 9; i++) st->board[i] = 0;
    st->turn = 1;
    st->winner = 0;
    st->win_line[0] = st->win_line[1] = st->win_line[2] = -1;
    undo_commit(app);
}

void setup(App *app, AppState *state) {
    app->window.title = "Tic Tac Toe";
    app->window.size = (Vec2){480, 560};
    app->text.size = 24.0f;
    state->turn = 1;
    state->winner = 0;
    for (i32 i = 0; i < 9; i++) state->board[i] = 0;
    state->win_line[0] = state->win_line[1] = state->win_line[2] = -1;
}

void draw(App *app, AppState *state) {
    const UITheme *th = ui_theme();

    UIWidget *root = ui_column(app, "root");
    root->width = ui_fill();
    root->height = ui_fill();
    root->padding = 16.0f;
    root->gap = 12.0f;
    root->flags |= UI_DRAW_BACKGROUND;
    root->background = th->canvas_bg;
    ui_begin(app, root);

    const char *status_text;
    if (state->winner == 1) {
        status_text = "X wins!";
    } else if (state->winner == 2) {
        status_text = "O wins!";
    } else if (state->winner == 3) {
        status_text = "Draw!";
    } else {
        status_text = state->turn == 1 ? "X's turn" : "O's turn";
    }

    UIWidget *status = ui_label(app, "status", "%s", status_text);
    status->width = ui_fill();
    status->height = ui_px(32.0f);
    status->font_px = 20.0f;
    status->flags |= UI_BOLD | UI_ALIGN_CENTER;
    if (state->winner != 0) {
        status->color = th->accent_fill;
    } else {
        status->color = th->text;
    }

    /* Board takes the remaining space between status and New Game, so it
     * fills the window instead of sitting fixed-size in one corner. */
    UIWidget *board = ui_column(app, "board");
    board->width = ui_fill();
    board->height = ui_fill();
    board->gap = 8.0f;
    ui_begin(app, board);

    for (i32 row = 0; row < 3; row++) {
        char row_key[16];
        cstr_fmt(row_key, sizeof row_key, "row_%d", row);
        UIWidget *board_row = ui_row(app, row_key);
        board_row->width = ui_fill();
        board_row->height = ui_fill();
        board_row->gap = 8.0f;
        ui_begin(app, board_row);

        for (i32 col = 0; col < 3; col++) {
            i32 idx = row * 3 + col;
            char key[16];
            cstr_fmt(key, sizeof key, "cell_%d", idx);

            const char *label = "";
            if (state->board[idx] == 1) label = "X";
            else if (state->board[idx] == 2) label = "O";

            UIWidget *btn = ui_button(app, key, "%s", label);
            btn->width = ui_fill();
            btn->height = ui_fill();
            btn->font_px = 56.0f;
            btn->radius = 6.0f;
            btn->flags |= UI_BOLD | UI_ALIGN_CENTER;
            btn->background = th->control_bg;
            btn->border = th->seam;

            b32 is_winning = 0;
            for (i32 w = 0; w < 3; w++) {
                if (state->win_line[w] == idx) {
                    is_winning = 1;
                    break;
                }
            }
            if (is_winning) {
                btn->background = th->row_selected;
                btn->border = th->accent_fill;
            } else if (state->board[idx] != 0) {
                btn->background = th->sunken_bg;
            }

            b32 playable = state->winner == 0 && state->board[idx] == 0;
            if (!playable) {
                btn->flags |= UI_DISABLED;
            }
            if (playable && ui_clicked(app, btn)) {
                undo_push(app, state, sizeof(*state));
                state->board[idx] = state->turn;
                check_winner(state);
                if (state->winner == 0) {
                    state->turn = (state->turn == 1) ? 2 : 1;
                }
                undo_commit(app);
            }
        }

        ui_end(app); /* board_row */
    }

    ui_end(app); /* board */

    /* Full-width bar centres the label and matches the board width. */
    UIWidget *new_game = ui_button(app, "new_game", "New Game");
    new_game->width = ui_fill();
    new_game->height = ui_px(36.0f);
    new_game->radius = 6.0f;
    new_game->flags |= UI_BOLD | UI_ALIGN_CENTER;
    new_game->background = th->primary_bg;
    new_game->border = th->primary_border;
    if (ui_clicked(app, new_game)) {
        reset_game(app, state);
    }

    ui_end(app); /* root */
}
