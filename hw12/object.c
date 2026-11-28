#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "memory.h"
#include "object.h"
#include "table.h"

static Obj* objects = NULL;
static Table strings = {0};

typedef struct Source {
  struct Source* next;
  size_t length;
  char chars[];
} Source;

static Source* sources = NULL;

const char* stringChars(const ObjString* string) {
  return string->borrowed != NULL ? string->borrowed : string->chars;
}

static Obj* allocateObject(size_t size, ObjType type) {
  Obj* object = reallocate(NULL, 0, size);
  object->type = type;
  object->next = objects;
  objects = object;
  return object;
}

ObjFunction* newFunction(void) {
  ObjFunction* function =
      (ObjFunction*)allocateObject(sizeof(ObjFunction), OBJ_FUNCTION);

  function->arity = 0;
  function->upvalueCount = 0;
  function->name = NULL;
  initChunk(&function->chunk);
  return function;
}

ObjNative* newNative(const char* name, int arity, NativeFn function) {
  ObjNative* native =
      (ObjNative*)allocateObject(sizeof(ObjNative), OBJ_NATIVE);

  native->arity = arity;
  native->function = function;
  native->name = copyString(name, (int)strlen(name));
  return native;
}

ObjClosure* newClosure(ObjFunction* function) {
  ObjClosure* closure =
      (ObjClosure*)allocateObject(sizeof(ObjClosure), OBJ_CLOSURE);

  closure->function = function;
  closure->upvalueCount = function->upvalueCount;
  closure->upvalues = NULL;

  if (closure->upvalueCount > 0) {
    closure->upvalues = GROW_ARRAY(
        ObjUpvalue*, NULL, 0, closure->upvalueCount);

    for (int i = 0; i < closure->upvalueCount; i++) {
      closure->upvalues[i] = NULL;
    }
  }

  return closure;
}

ObjUpvalue* newUpvalue(int slot) {
  ObjUpvalue* upvalue =
      (ObjUpvalue*)allocateObject(sizeof(ObjUpvalue), OBJ_UPVALUE);

  upvalue->slot = slot;
  upvalue->closed = NIL_VAL;
  upvalue->next = NULL;
  return upvalue;
}

static ObjString* allocateString(int length, const char* borrowed) {
  size_t extra = borrowed == NULL ? (size_t)length + 1 : 0;
  ObjString* string = reallocate(NULL, 0, sizeof(ObjString) + extra);

  string->obj.type = OBJ_STRING;
  string->obj.next = objects;
  objects = (Obj*)string;

  string->length = length;
  string->borrowed = borrowed;
  return string;
}

ObjString* copyString(const char* chars, int length) {
  Obj* found = tableFindString(&strings, chars, length);
  if (found != NULL) return (ObjString*)found;

  ObjString* string = allocateString(length, NULL);
  memcpy(string->chars, chars, (size_t)length);
  string->chars[length] = '\0';

  tableSet(&strings, OBJ_VAL(string), NIL_VAL);
  return string;
}

ObjString* borrowString(const char* chars, int length) {
  Obj* found = tableFindString(&strings, chars, length);
  if (found != NULL) return (ObjString*)found;

  ObjString* string = allocateString(length, chars);
  tableSet(&strings, OBJ_VAL(string), NIL_VAL);
  return string;
}

ObjString* joinStrings(const ObjString* a, const ObjString* b) {
  if (a->length > INT_MAX - b->length) {
    fprintf(stderr, "String is too long.\n");
    exit(1);
  }

  ObjString* string = allocateString(a->length + b->length, NULL);

  memcpy(string->chars, stringChars(a), (size_t)a->length);
  memcpy(string->chars + a->length, stringChars(b), (size_t)b->length);
  string->chars[string->length] = '\0';

  Obj* found = tableFindString(&strings, string->chars, string->length);

  if (found != NULL) {
    // already have this string, so discard the new copy
    objects = string->obj.next;
    reallocate(string, sizeof(ObjString) + (size_t)string->length + 1, 0);
    return (ObjString*)found;
  }

  tableSet(&strings, OBJ_VAL(string), NIL_VAL);
  return string;
}

const char* keepSource(const char* source) {
  size_t length = strlen(source);
  Source* saved = reallocate(NULL, 0, sizeof(Source) + length + 1);

  saved->next = sources;
  saved->length = length;
  memcpy(saved->chars, source, length + 1);
  sources = saved;
  return saved->chars;
}

static void printFunction(ObjFunction* function) {
  if (function->name == NULL) {
    printf("<script>");
  } else {
    printf("<fn %.*s>", function->name->length,
        stringChars(function->name));
  }
}

void printObject(Value value) {
  switch (AS_OBJ(value)->type) {
    case OBJ_STRING: {
      ObjString* string = AS_STRING(value);
      fwrite(stringChars(string), 1, (size_t)string->length, stdout);
      break;
    }

    case OBJ_FUNCTION:
      printFunction(AS_FUNCTION(value));
      break;

    case OBJ_CLOSURE:
      printFunction(AS_CLOSURE(value)->function);
      break;

    case OBJ_NATIVE: {
      ObjString* name = AS_NATIVE(value)->name;
      printf("<native %.*s>", name->length, stringChars(name));
      break;
    }

    case OBJ_UPVALUE:
      printf("<upvalue>");
      break;
  }
}

void freeObjects(void) {
  freeTable(&strings);

  while (objects != NULL) {
    Obj* next = objects->next;

    switch (objects->type) {
      case OBJ_STRING: {
        ObjString* string = (ObjString*)objects;
        size_t extra = string->borrowed == NULL ?
            (size_t)string->length + 1 : 0;

        reallocate(string, sizeof(ObjString) + extra, 0);
        break;
      }

      case OBJ_FUNCTION:
        freeChunk(&((ObjFunction*)objects)->chunk);
        reallocate(objects, sizeof(ObjFunction), 0);
        break;

      case OBJ_NATIVE:
        reallocate(objects, sizeof(ObjNative), 0);
        break;

      case OBJ_CLOSURE: {
        ObjClosure* closure = (ObjClosure*)objects;

        // the upvalues themselves are shared and freed separately
        FREE_ARRAY(ObjUpvalue*, closure->upvalues, closure->upvalueCount);
        reallocate(closure, sizeof(ObjClosure), 0);
        break;
      }

      case OBJ_UPVALUE:
        reallocate(objects, sizeof(ObjUpvalue), 0);
        break;
    }

    objects = next;
  }

  while (sources != NULL) {
    Source* next = sources->next;
    reallocate(sources, sizeof(Source) + sources->length + 1, 0);
    sources = next;
  }
}