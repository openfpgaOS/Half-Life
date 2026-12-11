/* Minimal engine declarations for testing the actual platform backends. */
#ifndef HLP_TEST_COMMON_H
#define HLP_TEST_COMMON_H
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
typedef int qboolean;
typedef struct { float value; } convar_t;
convar_t *Cvar_FindVar(const char *name);
#define Mem_Calloc(pool, size) calloc(1, size)
#define Mem_Free(ptr) free(ptr)
#define Con_Printf printf
#endif
