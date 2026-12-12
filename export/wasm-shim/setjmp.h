#pragma once
typedef struct { unsigned long __buf[16]; } jmp_buf;
int setjmp(jmp_buf env);
void longjmp(jmp_buf env, int val);
