#ifndef clox_gc_h
#define clox_gc_h

#include "common.h"

bool gcColor(void);
void maybeCollect(void);
void collectGarbage(void);
void freeGC(void);

#endif