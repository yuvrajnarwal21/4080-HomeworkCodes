#ifndef clox_object_h
#define clox_object_h

#include "value.h"
#include "chunk.h"

typedef enum {
  OBJ_STRING,
  OBJ_FUNCTION,
  OBJ_NATIVE,
  OBJ_CLOSURE,
  OBJ_UPVALUE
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
  int upvalueCount;
  Chunk chunk;
  ObjString* name;
} ObjFunction;

typedef bool (*NativeFn)(int count, Value* args,
    Value* result, const char** error);

typedef struct {
  Obj obj;
  int arity;
  NativeFn function;
  ObjString* name;
} ObjNative;

typedef struct ObjUpvalue {
  Obj obj;

  // stack index while open, -1 once the value moves here
  int slot;
  Value closed;

  // separate from the list used to free all objects
  struct ObjUpvalue* next;
} ObjUpvalue;

typedef struct {
  Obj obj;
  ObjFunction* function;
  ObjUpvalue** upvalues;
  int upvalueCount;
} ObjClosure;

#define IS_STRING(v) (IS_OBJ(v) && AS_OBJ(v)->type == OBJ_STRING)
#define IS_FUNCTION(v) (IS_OBJ(v) && AS_OBJ(v)->type == OBJ_FUNCTION)
#define IS_NATIVE(v) (IS_OBJ(v) && AS_OBJ(v)->type == OBJ_NATIVE)
#define IS_CLOSURE(v) (IS_OBJ(v) && AS_OBJ(v)->type == OBJ_CLOSURE)

#define AS_STRING(v) ((ObjString*)AS_OBJ(v))
#define AS_FUNCTION(v) ((ObjFunction*)AS_OBJ(v))
#define AS_NATIVE(v) ((ObjNative*)AS_OBJ(v))
#define AS_CLOSURE(v) ((ObjClosure*)AS_OBJ(v))

ObjFunction* newFunction(void);
ObjNative* newNative(const char* name, int arity, NativeFn function);
ObjClosure* newClosure(ObjFunction* function);
ObjUpvalue* newUpvalue(int slot);

const char* stringChars(const ObjString* string);
ObjString* copyString(const char* chars, int length);
ObjString* borrowString(const char* chars, int length);
ObjString* joinStrings(const ObjString* a, const ObjString* b);
const char* keepSource(const char* source);

void printObject(Value value);
void freeObjects(void);

#endif