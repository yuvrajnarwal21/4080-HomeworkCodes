#include <stdio.h>
#include <stdlib.h>

#include "gc.h"
#include "memory.h"
#include "object.h"
#include "vm.h"

static bool color = false;
static size_t nextGC = 1024 * 1024;

static Obj** gray = NULL;
static size_t grayCount = 0;
static size_t grayCapacity = 0;

typedef void (*Visit)(Obj*);

bool gcColor(void) {
  return color;
}

static void queue(Obj* object) {
  if (grayCount == grayCapacity) {
    size_t capacity = grayCapacity < 8 ? 8 : grayCapacity * 2;

    // collector bookkeeping doesn't trigger another collection
    Obj** grown = realloc(gray, sizeof(Obj*) * capacity);

    if (grown == NULL) {
      fprintf(stderr, "Out of memory.\n");
      exit(1);
    }

    gray = grown;
    grayCapacity = capacity;
  }

  gray[grayCount++] = object;
}

static void visitValue(Value value, Visit visit) {
  if (IS_OBJ(value)) visit(AS_OBJ(value));
}

static void visitTable(Table* table, Visit visit) {
  for (int i = 0; i < table->capacity; i++) {
    Entry* entry = &table->entries[i];
    if (entry->state != ENTRY_FULL) continue;

    visitValue(entry->key, visit);
    visitValue(entry->value, visit);
  }
}

static void roots(Visit visit) {
  for (Value* slot = vm.stack; slot < vm.stackTop; slot++) {
    visitValue(*slot, visit);
  }

  visitTable(&vm.globals, visit);
  visitTable(&vm.constGlobals, visit);
  visitValue(vm.result, visit);

  for (int i = 0; i < vm.frameCount; i++) {
    visit((Obj*)vm.frames[i].function);
    visit((Obj*)vm.frames[i].closure);
  }

  for (ObjUpvalue* u = vm.openUpvalues; u != NULL; u = u->next) {
    visit((Obj*)u);
  }
}

static void children(Obj* object, Visit visit) {
  switch (object->type) {
    case OBJ_STRING:
      break;

    case OBJ_FUNCTION: {
      ObjFunction* function = (ObjFunction*)object;
      visit((Obj*)function->name);

      for (int i = 0; i < function->chunk.constants.count; i++) {
        visitValue(function->chunk.constants.values[i], visit);
      }
      break;
    }

    case OBJ_NATIVE:
      visit((Obj*)((ObjNative*)object)->name);
      break;

    case OBJ_CLOSURE: {
      ObjClosure* closure = (ObjClosure*)object;
      visit((Obj*)closure->function);

      for (int i = 0; i < closure->upvalueCount; i++) {
        visit((Obj*)closure->upvalues[i]);
      }
      break;
    }

    case OBJ_UPVALUE: {
      ObjUpvalue* upvalue = (ObjUpvalue*)object;

      // open upvalues already point into the rooted VM stack
      if (upvalue->slot < 0) visitValue(upvalue->closed, visit);
      break;
    }
  }
}

static void mark(Obj* object) {
  if (object == NULL || object->isMarked == color) return;

  object->isMarked = color;
  queue(object);
}

static size_t sweep(void) {
  size_t freed = 0;
  Obj** link = objectList();

  while (*link != NULL) {
    Obj* object = *link;

    if (object->isMarked == color) {
      link = &object->next; // leave the live object's color alone
    } else {
      *link = object->next;
      freeObject(object);
      freed++;
    }
  }

  return freed;
}

#ifdef GC_RC

static void countRef(Obj* object) {
  if (object != NULL) object->refs++;
}

static void dropRef(Obj* object) {
  if (object != NULL && --object->refs == 0) queue(object);
}

static size_t countAndPrune(void) {
  // rebuild counts at a safe point instead of updating every assignment
  for (Obj* o = *objectList(); o != NULL; o = o->next) {
    o->refs = 0;
  }

  roots(countRef);

  for (Obj* o = *objectList(); o != NULL; o = o->next) {
    children(o, countRef);
  }

  for (Obj* o = *objectList(); o != NULL; o = o->next) {
    o->isMarked = color;
    if (o->refs == 0) queue(o);
  }

  // removing one object can make another object's count hit zero
  while (grayCount > 0) {
    Obj* object = gray[--grayCount];
    object->isMarked = !color;
    children(object, dropRef);
  }

  removeDeadStrings(color);
  return sweep();
}

#endif

void collectGarbage(void) {
  size_t before = bytesAllocated;
  size_t rcFreed = 0;

#ifdef GC_RC
  rcFreed = countAndPrune();
#endif

  // survivors from last time now have the wrong color
  color = !color;
  roots(mark);

  while (grayCount > 0) {
    children(gray[--grayCount], mark);
  }

  // interned strings are weak references, not roots
  removeDeadStrings(color);
  size_t tracedFreed = sweep();

  nextGC = bytesAllocated > 512 * 1024 ?
      bytesAllocated * 2 : 1024 * 1024;

#ifdef DEBUG_GC
  fprintf(stderr,
      "gc: rc=%zu trace=%zu freed=%zu bytes live=%zu bytes\n",
      rcFreed, tracedFreed, before - bytesAllocated, bytesAllocated);
#else
  (void)before;
  (void)rcFreed;
  (void)tracedFreed;
#endif
}

void maybeCollect(void) {
#ifdef DEBUG_STRESS_GC
  collectGarbage();
#else
  if (bytesAllocated > nextGC) collectGarbage();
#endif
}

void freeGC(void) {
  free(gray);
  gray = NULL;
  grayCount = 0;
  grayCapacity = 0;

  color = false;
  nextGC = 1024 * 1024;
}