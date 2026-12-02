#include <stdio.h>
#include <stdlib.h>

#include "memory.h"

size_t bytesAllocated = 0;

void* reallocate(void* pointer, size_t oldSize, size_t newSize) {
  if (newSize >= oldSize) bytesAllocated += newSize - oldSize;
  else bytesAllocated -= oldSize - newSize;

  if (newSize == 0) {
    free(pointer);
    return NULL;
  }

  void* result = realloc(pointer, newSize);

  if (result == NULL) {
    fprintf(stderr, "Out of memory.\n");
    exit(1);
  }

  return result;
}