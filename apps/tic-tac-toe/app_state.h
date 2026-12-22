/* Cell values: 0 = empty, 1 = X, 2 = O */
typedef struct {
    i32 board[9];       /* 3x3 grid flattened row-major */
    i32 turn;           /* 1 = X's turn, 2 = O's turn */
    i32 winner;         /* 0 = no winner yet, 1 = X wins, 2 = O wins, 3 = draw */
    i32 win_line[3];    /* indices of the winning line (unused if winner == 0 or 3) */
} AppState;
