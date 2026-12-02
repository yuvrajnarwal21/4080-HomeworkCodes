#ifndef clox_object_h
#define clox_object_h

#include "value.h"
#include "chunk.h"

typedef enum {
  OBJ_STRING, OBJ_FUNCTION, OBJ_NATIVE, OBJ_CLOSURE, OBJ_UPVALUE
} ObjType;

struct Obj {
  ObjType type;
  bool isMarked;
#ifdef GC_RC
  size_t refs;
#endif
  struct Obj* next;
};

typedef struct {
  Obj obj;
  int length;
  const char* borrowed; // NULL means the characters live right below
  char chars[];
} ObjString;

typedef struct {
  Obj obj;
  int arity;
  int upvalueCount;
  Chunk chunk;
  ObjString* name;
} ObjFunction;

// false means the native filled in an error instead of a result
typedef bool (*NativeFn)(int count, Value* args, Value* result,
    const char** error);

typedef struct {
  Obj obj;
  int arity;
  NativeFn function;
  ObjString* name;
} ObjNative;

typedef struct ObjUpvalue {
  Obj obj;
  int slot;
  Value closed;
  struct ObjUpvalue* next;
} ObjUpvalue;

typedef struct {
  Obj obj;
  ObjFunction* function;
  ObjUpvalue** upvalues;
  int upvalueCount;
} ObjClosure;

#define IS_CLOSURE(v) (IS_OBJ(v) && AS_OBJ(v)->type == OBJ_CLOSURE)
#define AS_CLOSURE(v) ((ObjClosure*)AS_OBJ(v))

#define IS_FUNCTION(v) (IS_OBJ(v) && AS_OBJ(v)->type == OBJ_FUNCTION)
#define IS_NATIVE(v) (IS_OBJ(v) && AS_OBJ(v)->type == OBJ_NATIVE)
#define AS_FUNCTION(v) ((ObjFunction*)AS_OBJ(v))
#define AS_NATIVE(v) ((ObjNative*)AS_OBJ(v))

#define IS_STRING(v) (IS_OBJ(v) && AS_OBJ(v)->type == OBJ_STRING)
#define AS_STRING(v) ((ObjString*)AS_OBJ(v))

ObjClosure* newClosure(ObjFunction* function);
ObjUpvalue* newUpvalue(int slot);
ObjFunction* newFunction(void);
ObjNative* newNative(const char* name, int arity, NativeFn function);

const char* stringChars(const ObjString* string);
ObjString* copyString(const char* chars, int length);
ObjString* borrowString(const char* chars, int length);
ObjString* joinStrings(const ObjString* a, const ObjString* b);
const char* keepSource(const char* source);
void printObject(Value value);

Obj** objectList(void);
void removeDeadStrings(bool color);
void freeObject(Obj* object);
void freeObjects(void);

#endif