#include <stdio.h>

#include "debug.h"
#include "object.h"

static int operand(const char* name, Chunk* chunk, int offset,
    int bytes, bool constant) {
  if (chunk->count - offset - 1 < bytes) {
    printf("%s <missing operand>\n", name);
    return chunk->count;
  }

  uint32_t index = 0;
  for (int i = 0; i < bytes; i++) {
    index |= (uint32_t)chunk->code[offset + 1 + i] << (8 * i);
  }

  printf("%-22s %u", name, (unsigned)index);

  if (constant) {
    printf(" '");
    if (index < (uint32_t)chunk->constants.count) {
      printValue(chunk->constants.values[index]);
    } else {
      printf("invalid constant");
    }
    printf("'");
  }

  printf("\n");
  return offset + 1 + bytes;
}

static int closureInstruction(Chunk* chunk, int offset, int bytes) {
  const char* name = bytes == 1 ? "OP_CLOSURE" : "OP_CLOSURE_LONG";

  if (chunk->count - offset - 1 < bytes) {
    printf("%s <missing operand>\n", name);
    return chunk->count;
  }

  uint32_t index = 0;
  for (int i = 0; i < bytes; i++) {
    index |= (uint32_t)chunk->code[offset + 1 + i] << (8 * i);
  }

  int next = operand(name, chunk, offset, bytes, true);

  if (index >= (uint32_t)chunk->constants.count ||
      !IS_FUNCTION(chunk->constants.values[index])) {
    return chunk->count;
  }

  ObjFunction* function = AS_FUNCTION(chunk->constants.values[index]);

  for (int i = 0; i < function->upvalueCount; i++) {
    if (chunk->count - next < 4) {
      printf("<missing capture>\n");
      return chunk->count;
    }

    int start = next;
    bool isLocal = chunk->code[next++] != 0;
    uint32_t slot = 0;

    for (int j = 0; j < 3; j++) {
      slot |= (uint32_t)chunk->code[next++] << (8 * j);
    }

    printf("%04d    | capture %s %u\n",
        start, isLocal ? "local" : "upvalue", (unsigned)slot);
  }

  return next;
}

void disassembleChunk(Chunk* chunk, const char* name) {
  printf("== %s ==\n", name);

  for (int offset = 0; offset < chunk->count;) {
    offset = disassembleInstruction(chunk, offset);
  }
}

int disassembleInstruction(Chunk* chunk, int offset) {
  printf("%04d ", offset);
  int line = getLine(chunk, offset);

  if (offset > 0 && line == getLine(chunk, offset - 1)) {
    printf("   | ");
  } else {
    printf("%4d ", line);
  }

#define SIMPLE(op) case op: printf(#op "\n"); return offset + 1
#define INDEX(op, bytes, constant) \
  case op: return operand(#op, chunk, offset, bytes, constant)

  switch (chunk->code[offset]) {
    case OP_CLOSURE:
      return closureInstruction(chunk, offset, 1);
    case OP_CLOSURE_LONG:
      return closureInstruction(chunk, offset, 3);

    INDEX(OP_GET_UPVALUE, 1, false);
    INDEX(OP_GET_UPVALUE_LONG, 3, false);
    INDEX(OP_SET_UPVALUE, 1, false);
    INDEX(OP_SET_UPVALUE_LONG, 3, false);
    INDEX(OP_FRESH_LOCAL, 1, false);
    INDEX(OP_FRESH_LOCAL_LONG, 3, false);
    SIMPLE(OP_CLOSE_UPVALUE);

    INDEX(OP_CALL, 1, false);
    INDEX(OP_CONSTANT, 1, true);
    INDEX(OP_CONSTANT_LONG, 3, true);
    INDEX(OP_DEFINE_GLOBAL, 1, true);
    INDEX(OP_DEFINE_GLOBAL_LONG, 3, true);
    INDEX(OP_DEFINE_CONST, 1, true);
    INDEX(OP_DEFINE_CONST_LONG, 3, true);
    INDEX(OP_GET_GLOBAL, 1, true);
    INDEX(OP_GET_GLOBAL_LONG, 3, true);
    INDEX(OP_SET_GLOBAL, 1, true);
    INDEX(OP_SET_GLOBAL_LONG, 3, true);
    INDEX(OP_GET_LOCAL, 1, false);
    INDEX(OP_GET_LOCAL_LONG, 3, false);
    INDEX(OP_SET_LOCAL, 1, false);
    INDEX(OP_SET_LOCAL_LONG, 3, false);

    SIMPLE(OP_NIL);
    SIMPLE(OP_TRUE);
    SIMPLE(OP_FALSE);
    SIMPLE(OP_EQUAL);
    SIMPLE(OP_GREATER);
    SIMPLE(OP_LESS);
    SIMPLE(OP_NOT);
    SIMPLE(OP_POP);
    SIMPLE(OP_ADD);
    SIMPLE(OP_SUBTRACT);
    SIMPLE(OP_MULTIPLY);
    SIMPLE(OP_DIVIDE);
    SIMPLE(OP_NEGATE);
    SIMPLE(OP_PRINT);
    SIMPLE(OP_RETURN);

    case OP_JUMP:
    case OP_JUMP_IF_FALSE:
    case OP_LOOP: {
      int op = chunk->code[offset];
      const char* name = op == OP_LOOP ? "OP_LOOP" :
          op == OP_JUMP ? "OP_JUMP" : "OP_JUMP_IF_FALSE";

      if (chunk->count - offset - 1 < 2) {
        printf("%s <missing operand>\n", name);
        return chunk->count;
      }

      int distance = (int)chunk->code[offset + 1] << 8 |
          chunk->code[offset + 2];

      printf("%-22s %d -> %d\n", name, offset,
          offset + 3 + (op == OP_LOOP ? -distance : distance));
      return offset + 3;
    }

    default:
      printf("Unknown opcode %u\n", (unsigned)chunk->code[offset]);
      return offset + 1;
  }

#undef SIMPLE
#undef INDEX
}