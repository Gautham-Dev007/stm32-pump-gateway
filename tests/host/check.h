#ifndef CHECK_H
#define CHECK_H
#include <stdio.h>
static int check_failures;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); check_failures++; } } while (0)
#define CHECK_DONE() (printf("%s\n", check_failures ? "FAIL" : "PASS"), check_failures ? 1 : 0)
#endif
