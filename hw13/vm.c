#include <assert.h>
#include <stdio.h>

#include "compiler.h"
#include "memory.h"
#include "vm.h"
#include "object.h"
#include "native.h"
#include "gc.h"

VM vm;

void initVM(void) {
  vm.frameCount = 0;
  vm.openUpvalues = NULL;
  initTable(&vm.globals);
  initTable(&vm.constGlobals);

  vm.stackCapacity = 8;
  vm.stack = GROW_ARRAY(Value, NULL, 0, vm.stackCapacity);
  vm.stackTop = vm.stack;

  vm.result = NIL_VAL;
  vm.quiet = false;
  defineNatives();
}

static void closeUpvalues(int first);

void freeVM(void) {
  closeUpvalues(0);
  freeTable(&vm.globals);
  freeTable(&vm.constGlobals);
  freeObjects();

  FREE_ARRAY(Value, vm.stack, vm.stackCapacity);

  vm.stack = NULL;
  vm.stackTop = NULL;
  vm.stackCapacity = 0;
  vm.frameCount = 0;
}

void push(Value value) {
  int used = (int)(vm.stackTop - vm.stack);

  if (used == vm.stackCapacity) {
    int old = vm.stackCapacity;
    vm.stackCapacity = GROW_CAPACITY(old);

    vm.stack = GROW_ARRAY(Value, vm.stack,
        old, vm.stackCapacity);

    // realloc may have moved the whole stack
    vm.stackTop = vm.stack + used;
  }

  *vm.stackTop++ = value;
}

Value pop(void) {
  assert(vm.stackTop > vm.stack);
  return *--vm.stackTop;
}

static ObjUpvalue* captureUpvalue(int slot) {
  ObjUpvalue** link = &vm.openUpvalues;

  while (*link != NULL && (*link)->slot > slot) {
    link = &(*link)->next;
  }

  if (*link != NULL && (*link)->slot == slot) return *link;

  ObjUpvalue* upvalue = newUpvalue(slot);
  upvalue->next = *link;
  *link = upvalue;
  return upvalue;
}

static void closeUpvalues(int first) {
  while (vm.openUpvalues != NULL && vm.openUpvalues->slot >= first) {
    ObjUpvalue* upvalue = vm.openUpvalues;
    upvalue->closed = vm.stack[upvalue->slot];
    upvalue->slot = -1;
    vm.openUpvalues = upvalue->next;
    upvalue->next = NULL;
  }
}

static Value* upvalueValue(ObjUpvalue* upvalue) {
  return upvalue->slot < 0 ? &upvalue->closed : &vm.stack[upvalue->slot];
}

static Value wrapFunction(ObjFunction* function) {
#ifndef ALWAYS_CLOSURE
  if (function->upvalueCount == 0) return OBJ_VAL(function);
#endif
  return OBJ_VAL(newClosure(function));
}

static InterpretResult runtimeError(const char* msg) {
  fprintf(stderr, "%s\n", msg);

  for (int i = vm.frameCount - 1; i >= 0; i--) {
    CallFrame* frame = &vm.frames[i];
    int offset = (int)(frame->ip - frame->function->chunk.code) - 1;

    fprintf(stderr, "[line %d] in ",
        getLine(&frame->function->chunk, offset));

    ObjString* name = frame->function->name;

    if (name == NULL) fprintf(stderr, "script\n");
    else fprintf(stderr, "%.*s()\n", name->length, stringChars(name));
  }

  closeUpvalues(0);
  vm.stackTop = vm.stack;
  vm.frameCount = 0;
  return INTERPRET_RUNTIME_ERROR;
}

static bool callValue(Value callee, int count) {
  if (!IS_FUNCTION(callee) && !IS_CLOSURE(callee) && !IS_NATIVE(callee)) {
    runtimeError("Can only call functions.");
    return false;
  }

  ObjClosure* closure = IS_CLOSURE(callee) ? AS_CLOSURE(callee) : NULL;
  ObjFunction* function = closure != NULL ? closure->function :
      IS_FUNCTION(callee) ? AS_FUNCTION(callee) : NULL;

  int arity = function != NULL ? function->arity : AS_NATIVE(callee)->arity;

  if (count != arity) {
    char message[100];
    snprintf(message, sizeof(message),
        "Expected %d arguments but got %d.", arity, count);
    runtimeError(message);
    return false;
  }

  int base = (int)(vm.stackTop - vm.stack) - count - 1;

  if (IS_NATIVE(callee)) {
    Value result = NIL_VAL;
    const char* error = NULL;

    if (!AS_NATIVE(callee)->function(
        count, vm.stack + base + 1, &result, &error)) {
      runtimeError(error != NULL ? error : "Native call failed.");
      return false;
    }

    vm.stackTop = vm.stack + base;
    push(result);
    return true;
  }

  if (vm.frameCount == FRAMES_MAX) {
    runtimeError("Stack overflow: too many function calls.");
    return false;
  }

  vm.frames[vm.frameCount++] =
      (CallFrame){function, closure, function->chunk.code, base};

  return true;
}

static bool isFalsey(Value value) {
  return IS_NIL(value) || (IS_BOOL(value) && !AS_BOOL(value));
}

static InterpretResult run(void) {
  CallFrame* frame = &vm.frames[vm.frameCount - 1];
  Chunk* chunk = &frame->function->chunk;

#ifdef FRAME_IP
#define IP (frame->ip)
#define SAVE_IP() ((void)0)
#define LOAD_IP() ((void)0)
#else
  register uint8_t* ip = frame->ip;
#define IP ip
#define SAVE_IP() (frame->ip = ip)
#define LOAD_IP() (ip = frame->ip)
#endif

#define FAIL(msg) \
  do { SAVE_IP(); return runtimeError(msg); } while (false)

#define REQUIRE(n) \
  do { \
    if (vm.stackTop - (vm.stack + frame->base) < (n)) { \
      FAIL("Stack underflow."); \
    } \
  } while (false)

#define BINARY_OP(wrap, op) \
  do { \
    REQUIRE(2); \
    if (!IS_NUMBER(vm.stackTop[-1]) || !IS_NUMBER(vm.stackTop[-2])) { \
      FAIL("Operands must be numbers."); \
    } \
    double b = AS_NUMBER(pop()); \
    double a = AS_NUMBER(pop()); \
    push(wrap(a op b)); \
  } while (false)

  for (;;) {
    maybeCollect();

    int offset = (int)(IP - chunk->code);

    if (offset >= chunk->count) {
      FAIL("Missing OP_RETURN.");
    }

    uint8_t instruction = *IP++;

    switch (instruction) {
      case OP_CONSTANT:
      case OP_CONSTANT_LONG: {
        int bytes = instruction == OP_CONSTANT ? 1 : 3;

        if (chunk->count - offset - 1 < bytes) {
          FAIL("Missing constant operand.");
        }

        uint32_t index = 0;
        for (int i = 0; i < bytes; i++) {
          index |= (uint32_t)(*IP++) << (8 * i);
        }

        if (index >= (uint32_t)chunk->constants.count) {
          FAIL("Invalid constant index.");
        }

        push(chunk->constants.values[index]);
        break;
      }

      case OP_CLOSURE:
      case OP_CLOSURE_LONG: {
        int bytes = instruction == OP_CLOSURE ? 1 : 3;

        if (chunk->count - offset - 1 < bytes) {
          FAIL("Missing function operand.");
        }

        uint32_t index = 0;
        for (int i = 0; i < bytes; i++) {
          index |= (uint32_t)*IP++ << (8 * i);
        }

        if (index >= (uint32_t)chunk->constants.count ||
            !IS_FUNCTION(chunk->constants.values[index])) {
          FAIL("Invalid function constant.");
        }

        ObjFunction* function = AS_FUNCTION(chunk->constants.values[index]);

        if (function->upvalueCount >
            (chunk->count - (int)(IP - chunk->code)) / 4) {
          FAIL("Missing capture operands.");
        }

        Value value = wrapFunction(function);

        // push first so a local recursive function can capture its own slot
        push(value);

        if (function->upvalueCount > 0) {
          ObjClosure* closure = AS_CLOSURE(value);

          for (int i = 0; i < closure->upvalueCount; i++) {
            bool isLocal = *IP++ != 0;
            uint32_t slot = 0;

            for (int j = 0; j < 3; j++) {
              slot |= (uint32_t)*IP++ << (8 * j);
            }

            if (isLocal) {
              if (slot >=
                  (uint32_t)(vm.stackTop - vm.stack - frame->base)) {
                FAIL("Invalid captured local.");
              }

              closure->upvalues[i] =
                  captureUpvalue(frame->base + (int)slot);
            } else {
              if (frame->closure == NULL ||
                  slot >= (uint32_t)frame->closure->upvalueCount) {
                FAIL("Invalid enclosing upvalue.");
              }

              closure->upvalues[i] = frame->closure->upvalues[slot];
            }
          }
        }

        break;
      }

      case OP_GET_UPVALUE:
      case OP_GET_UPVALUE_LONG:
      case OP_SET_UPVALUE:
      case OP_SET_UPVALUE_LONG: {
        bool get = instruction == OP_GET_UPVALUE ||
            instruction == OP_GET_UPVALUE_LONG;

        int bytes = (instruction == OP_GET_UPVALUE_LONG ||
            instruction == OP_SET_UPVALUE_LONG) ? 3 : 1;

        if (chunk->count - offset - 1 < bytes) {
          FAIL("Missing upvalue operand.");
        }

        uint32_t slot = 0;
        for (int i = 0; i < bytes; i++) {
          slot |= (uint32_t)*IP++ << (8 * i);
        }

        if (frame->closure == NULL ||
            slot >= (uint32_t)frame->closure->upvalueCount) {
          FAIL("Invalid upvalue index.");
        }

        if (get) {
          push(*upvalueValue(frame->closure->upvalues[slot]));
        } else {
          REQUIRE(1);
          *upvalueValue(frame->closure->upvalues[slot]) = vm.stackTop[-1];
        }

        break;
      }

      case OP_CLOSE_UPVALUE:
        REQUIRE(1);
        closeUpvalues((int)(vm.stackTop - vm.stack) - 1);
        pop();
        break;

      case OP_FRESH_LOCAL:
      case OP_FRESH_LOCAL_LONG: {
        int bytes = instruction == OP_FRESH_LOCAL ? 1 : 3;

        if (chunk->count - offset - 1 < bytes) {
          FAIL("Missing loop local operand.");
        }

        uint32_t slot = 0;
        for (int i = 0; i < bytes; i++) {
          slot |= (uint32_t)*IP++ << (8 * i);
        }

        if (slot >= (uint32_t)(vm.stackTop - vm.stack - frame->base)) {
          FAIL("Invalid loop local slot.");
        }

        // old closures keep the old cell; the next iteration reuses the slot
        closeUpvalues(frame->base + (int)slot);
        break;
      }

      case OP_GET_LOCAL:
      case OP_GET_LOCAL_LONG:
      case OP_SET_LOCAL:
      case OP_SET_LOCAL_LONG: {
        bool get = instruction == OP_GET_LOCAL ||
            instruction == OP_GET_LOCAL_LONG;

        int bytes = (instruction == OP_GET_LOCAL_LONG ||
            instruction == OP_SET_LOCAL_LONG) ? 3 : 1;

        if (chunk->count - offset - 1 < bytes) {
          FAIL("Missing local operand.");
        }

        uint32_t slot = 0;
        for (int i = 0; i < bytes; i++) {
          slot |= (uint32_t)*IP++ << (8 * i);
        }

        if (slot >= (uint32_t)(vm.stackTop - vm.stack - frame->base)) {
          FAIL("Invalid local slot.");
        }

        if (get) {
          push(vm.stack[frame->base + slot]);
        } else {
          REQUIRE(1);
          vm.stack[frame->base + slot] = vm.stackTop[-1];
        }

        break;
      }

      case OP_DEFINE_CONST:
      case OP_DEFINE_CONST_LONG:
      case OP_DEFINE_GLOBAL:
      case OP_DEFINE_GLOBAL_LONG:
      case OP_GET_GLOBAL:
      case OP_GET_GLOBAL_LONG:
      case OP_SET_GLOBAL:
      case OP_SET_GLOBAL_LONG: {
        bool longIndex =
            instruction == OP_DEFINE_CONST_LONG ||
            instruction == OP_DEFINE_GLOBAL_LONG ||
            instruction == OP_GET_GLOBAL_LONG ||
            instruction == OP_SET_GLOBAL_LONG;

        int bytes = longIndex ? 3 : 1;

        if (chunk->count - offset - 1 < bytes) {
          FAIL("Missing global operand.");
        }

        uint32_t index = 0;
        for (int i = 0; i < bytes; i++) {
          index |= (uint32_t)(*IP++) << (8 * i);
        }

        if (index >= (uint32_t)chunk->constants.count) {
          FAIL("Invalid global name index.");
        }

        Value name = chunk->constants.values[index];

        if (!IS_STRING(name)) {
          FAIL("Global name must be a string.");
        }

        bool constant = instruction == OP_DEFINE_CONST ||
            instruction == OP_DEFINE_CONST_LONG;

        bool define = constant ||
            instruction == OP_DEFINE_GLOBAL ||
            instruction == OP_DEFINE_GLOBAL_LONG;

        bool get = instruction == OP_GET_GLOBAL ||
            instruction == OP_GET_GLOBAL_LONG;

        Value locked;
        if (!get && tableGet(&vm.constGlobals, name, &locked)) {
          FAIL("Can't change a const global.");
        }

        if (define) {
          REQUIRE(1);
          tableSet(&vm.globals, name, vm.stackTop[-1]);

          if (constant) {
            tableSet(&vm.constGlobals, name, BOOL_VAL(true));
          }

          pop();
        } else {
          Value old;

          if (!tableGet(&vm.globals, name, &old)) {
            ObjString* string = AS_STRING(name);
            char message[256];

            snprintf(message, sizeof(message),
                "Undefined variable '%.*s'.",
                string->length, stringChars(string));

            FAIL(message);
          }

          if (get) {
            push(old);
          } else {
            REQUIRE(1);
            tableSet(&vm.globals, name, vm.stackTop[-1]);

            // leave the assigned value on the stack for chained assignments
          }
        }

        break;
      }

      case OP_ADD:
        REQUIRE(2);

        if (IS_STRING(vm.stackTop[-1]) &&
            IS_STRING(vm.stackTop[-2])) {
          ObjString* b = AS_STRING(pop());
          ObjString* a = AS_STRING(pop());
          push(OBJ_VAL(joinStrings(a, b)));
        } else if (IS_NUMBER(vm.stackTop[-1]) &&
                   IS_NUMBER(vm.stackTop[-2])) {
          BINARY_OP(NUMBER_VAL, +);
        } else {
          FAIL("Operands must be two numbers or two strings.");
        }

        break;

      case OP_SUBTRACT:
        BINARY_OP(NUMBER_VAL, -);
        break;

      case OP_MULTIPLY:
        BINARY_OP(NUMBER_VAL, *);
        break;

      case OP_DIVIDE:
        BINARY_OP(NUMBER_VAL, /);
        break;

      case OP_NIL:
        push(NIL_VAL);
        break;

      case OP_TRUE:
        push(BOOL_VAL(true));
        break;

      case OP_FALSE:
        push(BOOL_VAL(false));
        break;

      case OP_EQUAL: {
        REQUIRE(2);
        Value b = pop();
        Value a = pop();
        push(BOOL_VAL(valuesEqual(a, b)));
        break;
      }

      case OP_GREATER:
        BINARY_OP(BOOL_VAL, >);
        break;

      case OP_LESS:
        BINARY_OP(BOOL_VAL, <);
        break;

      case OP_NOT:
        REQUIRE(1);
        vm.stackTop[-1] = BOOL_VAL(isFalsey(vm.stackTop[-1]));
        break;

      case OP_NEGATE:
        REQUIRE(1);

        if (!IS_NUMBER(vm.stackTop[-1])) {
          FAIL("Operand must be a number.");
        }

        vm.stackTop[-1] = NUMBER_VAL(-AS_NUMBER(vm.stackTop[-1]));
        break;

      case OP_POP:
        REQUIRE(1);
        pop();
        break;

      case OP_LOOP: {
        if (chunk->count - offset - 1 < 2) {
          FAIL("Missing loop operand.");
        }

        int distance = (int)IP[0] << 8 | IP[1];
        IP += 2;

        if (distance > IP - chunk->code) {
          FAIL("Invalid loop target.");
        }

        IP -= distance;
        break;
      }

      case OP_JUMP:
      case OP_JUMP_IF_FALSE: {
        if (chunk->count - offset - 1 < 2) {
          FAIL("Missing jump operand.");
        }

        int distance = (int)IP[0] << 8 | IP[1];
        IP += 2;
        bool take = true;

        if (instruction == OP_JUMP_IF_FALSE) {
          REQUIRE(1);
          take = isFalsey(vm.stackTop[-1]);
        }

        if (take) {
          int remaining = chunk->count - (int)(IP - chunk->code);

          if (distance >= remaining) {
            FAIL("Invalid jump target.");
          }

          IP += distance;
        }

        break;
      }

      case OP_PRINT:
        REQUIRE(1);
        vm.result = pop();

        if (!vm.quiet) {
          printValue(vm.result);
          printf("\n");
        }

        break;

      case OP_CALL: {
        if (IP >= chunk->code + chunk->count) {
          FAIL("Missing argument count.");
        }

        int count = *IP++;
        REQUIRE(count + 1);
        SAVE_IP();

        if (!callValue(vm.stackTop[-count - 1], count)) {
          return INTERPRET_RUNTIME_ERROR;
        }

        frame = &vm.frames[vm.frameCount - 1];
        chunk = &frame->function->chunk;
        LOAD_IP();
        break;
      }

      case OP_RETURN: {
        REQUIRE(1);
        Value result = pop();
        int base = frame->base;

        closeUpvalues(base);
        SAVE_IP();

        vm.frameCount--;
        vm.stackTop = vm.stack + base;

        if (vm.frameCount == 0) return INTERPRET_OK;

        push(result);
        frame = &vm.frames[vm.frameCount - 1];
        chunk = &frame->function->chunk;
        LOAD_IP();
        break;
      }

      default:
        FAIL("Unknown opcode.");
    }
  }

#undef IP
#undef SAVE_IP
#undef LOAD_IP
#undef FAIL
#undef REQUIRE
#undef BINARY_OP
}

InterpretResult interpret(const char* source) {
  vm.stackTop = vm.stack;
  vm.frameCount = 0;

  ObjFunction* function = compile(keepSource(source));

  if (function == NULL) {
    collectGarbage();
    return INTERPRET_COMPILE_ERROR;
  }

  Value script = wrapFunction(function);
  push(script);

  if (!callValue(script, 0)) return INTERPRET_RUNTIME_ERROR;

  InterpretResult result = run();
  collectGarbage();
  return result;
}