#ifndef clox_vm_h
#define clox_vm_h

#include "object.h"
#include "table.h"

#define FRAMES_MAX 64

typedef struct {
  ObjFunction* function;
  uint8_t* ip;
  int base; // an index stays valid when the stack grows
} CallFrame;

typedef struct {
  CallFrame frames[FRAMES_MAX];
  int frameCount;
  Value* stack;
  Value* stackTop;
  int stackCapacity;
  Table globals;
  Table constGlobals;
  Value result;
  bool quiet;
} VM;

typedef enum {
  INTERPRET_OK,
  INTERPRET_COMPILE_ERROR,
  INTERPRET_RUNTIME_ERROR
} InterpretResult;

extern VM vm;

void initVM(void);
void freeVM(void);
void push(Value value);
Value pop(void);
InterpretResult interpret(const char* source);

#endif