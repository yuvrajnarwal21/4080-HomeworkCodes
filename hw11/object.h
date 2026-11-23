#ifndef clox_object_h
#define clox_object_h

#include "value.h"
#include "chunk.h"

typedef enum {
  OBJ_STRING, OBJ_FUNCTION, OBJ_NATIVE
} ObjType;

struct Obj {
  ObjType type;
  struct Obj* next;
};

typedef struct {
  Obj obj;
  int length;
  const char* borrowed;
  char chars[];
} ObjString;

typedef struct {
  Obj obj;
  int arity;
  Chunk chunk;
  ObjString* name;
} ObjFunction;

// false means the native filled in an error instead of a result
typedef bool (*NativeFn)(int count, Value* args,
    Value* result, const char** error);

typedef struct {
  Obj obj;
  int arity;
  NativeFn function;
  ObjString* name;
} ObjNative;

#define IS_STRING(v) (IS_OBJ(v) && AS_OBJ(v)->type == OBJ_STRING)
#define IS_FUNCTION(v) (IS_OBJ(v) && AS_OBJ(v)->type == OBJ_FUNCTION)
#define IS_NATIVE(v) (IS_OBJ(v) && AS_OBJ(v)->type == OBJ_NATIVE)

#define AS_STRING(v) ((ObjString*)AS_OBJ(v))
#define AS_FUNCTION(v) ((ObjFunction*)AS_OBJ(v))
#define AS_NATIVE(v) ((ObjNative*)AS_OBJ(v))

ObjFunction* newFunction(void);
ObjNative* newNative(const char* name, int arity, NativeFn function);

const char* stringChars(const ObjString* string);
ObjString* copyString(const char* chars, int length);
ObjString* borrowString(const char* chars, int length);
ObjString* joinStrings(const ObjString* a, const ObjString* b);
const char* keepSource(const char* source);
void printObject(Value value);
void freeObjects(void);

#endif