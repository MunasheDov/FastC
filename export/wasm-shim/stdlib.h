#pragma once
#include <stddef.h>
void *malloc(size_t n);
void free(void *p);
void *calloc(size_t n, size_t sz);
void *realloc(void *p, size_t n);
char *strdup(const char *s);
long strtol(const char *s, char **end, int base);
double strtod(const char *s, char **end);
int atoi(const char *s);
int abs(int x);
void exit(int code);
void abort(void);
#define RAND_MAX 0x7fffffff
void qsort(void *base, size_t nmemb, size_t size, int (*cmp)(const void *, const void *));
