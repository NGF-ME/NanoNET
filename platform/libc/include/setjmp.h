#ifndef NANO_SETJMP_H
#define NANO_SETJMP_H
typedef int jmp_buf[16];
int setjmp(jmp_buf env) __attribute__((returns_twice));
void longjmp(jmp_buf env, int val) __attribute__((noreturn));
#endif
