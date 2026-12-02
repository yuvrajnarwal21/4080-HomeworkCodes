#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler.h"
#include "memory.h"
#include "object.h"
#include "scanner.h"
#include "table.h"
#include "vm.h"

static struct {
  Token current;
  Token previous;
  bool hadError;
  bool panicMode;
} parser;

static Table readOnlyGlobals;
static Table declaredGlobals;

typedef struct {
  Token name;
  int depth;
  bool constant;
  bool captured;
} Local;

typedef struct {
  int index;
  bool isLocal;
  bool constant;
} Upvalue;

typedef struct Loop {
  struct Loop* enclosing;
  int start;
  int depth;
} Loop;

typedef struct Compiler {
  struct Compiler* enclosing;
  ObjFunction* function;
  Table names;
  Local* localList;
  int count, capacity, depth;
  Loop* loop;
  Upvalue* captures;
  int captureCapacity;
} Compiler;

static Compiler* currentCompiler;

#define currentChunk (&currentCompiler->function->chunk)
#define nameConstants (currentCompiler->names)
#define locals (currentCompiler->localList)
#define localCount (currentCompiler->count)
#define localCapacity (currentCompiler->capacity)
#define scopeDepth (currentCompiler->depth)
#define currentLoop (currentCompiler->loop)

typedef enum {
  PREC_NONE, PREC_ASSIGNMENT, PREC_CONDITIONAL,
  PREC_OR, PREC_AND, PREC_EQUALITY, PREC_COMPARISON,
  PREC_TERM, PREC_FACTOR, PREC_UNARY, PREC_CALL, PREC_PRIMARY
} Precedence;

typedef void (*ParseFn)(bool canAssign);

typedef struct {
  ParseFn prefix;
  ParseFn infix;
  Precedence precedence;
} ParseRule;

static void expression(void);
static void declaration(void);
static void statement(void);
static void block(void);
static void parsePrecedence(Precedence precedence);
static ParseRule* getRule(TokenType type);

static void errorAt(Token* token, const char* msg) {
  if (parser.panicMode) return;
  parser.panicMode = true;

  fprintf(stderr, "[line %d] Error", token->line);
  if (token->type == TOKEN_EOF) fprintf(stderr, " at end");
  else if (token->type != TOKEN_ERROR) {
    fprintf(stderr, " at '%.*s'", token->length, token->start);
  }

  fprintf(stderr, ": %s\n", msg);
  parser.hadError = true;
}

static void advance(void) {
  parser.previous = parser.current;

  for (;;) {
    parser.current = scanToken();
    if (parser.current.type != TOKEN_ERROR) break;
    errorAt(&parser.current, parser.current.start);
  }
}

static bool match(TokenType type) {
  if (parser.current.type != type) return false;
  advance();
  return true;
}

static void consume(TokenType type, const char* msg) {
  if (parser.current.type == type) advance();
  else errorAt(&parser.current, msg);
}

static void emitAt(uint8_t byte, int line) {
  writeChunk(currentChunk, byte, line);
}

static void emitByte(uint8_t byte) {
  emitAt(byte, parser.previous.line);
}

static void emitIndex(uint8_t shortOp, uint8_t longOp,
    int index, int line) {
  if (index <= UINT8_MAX) {
    emitAt(shortOp, line);
    emitAt((uint8_t)index, line);
  } else {
    emitAt(longOp, line);
    emitAt((uint8_t)(index & 0xff), line);
    emitAt((uint8_t)((index >> 8) & 0xff), line);
    emitAt((uint8_t)((index >> 16) & 0xff), line);
  }
}

static int makeConstant(Value value) {
  if (currentChunk->constants.count > 0xffffff) {
    errorAt(&parser.previous, "Too many constants in one chunk.");
    return 0;
  }
  return addConstant(currentChunk, value);
}

static void emitConstant(Value value) {
  int index = makeConstant(value);
  emitIndex(OP_CONSTANT, OP_CONSTANT_LONG, index, parser.previous.line);
}

static int identifierConstant(Token name) {
  Value key = OBJ_VAL(copyString(name.start, name.length));
  Value existing;

  if (tableGet(&nameConstants, key, &existing)) {
    return (int)AS_NUMBER(existing);
  }

  int index = makeConstant(key);
  tableSet(&nameConstants, key, NUMBER_VAL(index));
  return index;
}

static void number(bool canAssign) {
  (void)canAssign;
  emitConstant(NUMBER_VAL(strtod(parser.previous.start, NULL)));
}

static void string(bool canAssign) {
  (void)canAssign;
  emitConstant(OBJ_VAL(borrowString(
      parser.previous.start + 1, parser.previous.length - 2)));
}

static void grouping(bool canAssign) {
  (void)canAssign;
  expression();
  consume(TOKEN_RIGHT_PAREN, "Expect ')' after expression.");
}

static void literal(bool canAssign) {
  (void)canAssign;

  switch (parser.previous.type) {
    case TOKEN_FALSE: emitByte(OP_FALSE); break;
    case TOKEN_TRUE: emitByte(OP_TRUE); break;
    case TOKEN_NIL: emitByte(OP_NIL); break;
    default: return;
  }
}

static bool sameName(Token a, Token b) {
  return a.length == b.length && memcmp(a.start, b.start, a.length) == 0;
}

static int resolveLocal(Compiler* compiler, Token name) {
  for (int i = compiler->count - 1; i >= 0; i--) {
    Local* local = &compiler->localList[i];
    if (!sameName(name, local->name)) continue;

    if (local->depth == -1) {
      errorAt(&name, "Can't read a local in its own initializer.");
    }
    return i;
  }
  return -1;
}

static int addUpvalue(Compiler* compiler,
    int index, bool isLocal, bool constant) {
  int count = compiler->function->upvalueCount;

  for (int i = 0; i < count; i++) {
    Upvalue* upvalue = &compiler->captures[i];
    if (upvalue->index == index && upvalue->isLocal == isLocal) {
      return i;
    }
  }

  if (count > 0xffffff) {
    errorAt(&parser.previous, "Too many captured variables.");
    return 0;
  }

  if (count == compiler->captureCapacity) {
    int old = compiler->captureCapacity;
    compiler->captureCapacity = GROW_CAPACITY(old);
    compiler->captures = GROW_ARRAY(Upvalue, compiler->captures,
        old, compiler->captureCapacity);
  }

  compiler->captures[count] = (Upvalue){index, isLocal, constant};
  compiler->function->upvalueCount++;
  return count;
}

static int resolveUpvalue(Compiler* compiler, Token name) {
  Compiler* outer = compiler->enclosing;
  if (outer == NULL) return -1;

  int local = resolveLocal(outer, name);
  if (local != -1) {
    outer->localList[local].captured = true;
    return addUpvalue(compiler, local, true,
        outer->localList[local].constant);
  }

  int upvalue = resolveUpvalue(outer, name);
  if (upvalue == -1) return -1;

  return addUpvalue(compiler, upvalue, false,
      outer->captures[upvalue].constant);
}

static void variable(bool canAssign) {
  Token name = parser.previous;
  int index = resolveLocal(currentCompiler, name);
  uint8_t get, getLong, set, setLong;
  bool constant;

  if (index != -1) {
    get = OP_GET_LOCAL;
    getLong = OP_GET_LOCAL_LONG;
    set = OP_SET_LOCAL;
    setLong = OP_SET_LOCAL_LONG;
    constant = locals[index].constant;
  } else if ((index = resolveUpvalue(currentCompiler, name)) != -1) {
    get = OP_GET_UPVALUE;
    getLong = OP_GET_UPVALUE_LONG;
    set = OP_SET_UPVALUE;
    setLong = OP_SET_UPVALUE_LONG;
    constant = currentCompiler->captures[index].constant;
  } else {
    index = identifierConstant(name);
    Value ignored;
    constant = tableGet(&readOnlyGlobals,
        currentChunk->constants.values[index], &ignored);

    get = OP_GET_GLOBAL;
    getLong = OP_GET_GLOBAL_LONG;
    set = OP_SET_GLOBAL;
    setLong = OP_SET_GLOBAL_LONG;
  }

  if (canAssign && match(TOKEN_EQUAL)) {
    if (constant) errorAt(&name, "Can't assign to a const variable.");
    expression();
    emitIndex(set, setLong, index, name.line);
  } else {
    emitIndex(get, getLong, index, name.line);
  }
}

static void unary(bool canAssign) {
  (void)canAssign;
  Token op = parser.previous;
  parsePrecedence(PREC_UNARY);
  emitAt(op.type == TOKEN_MINUS ? OP_NEGATE : OP_NOT, op.line);
}

static void binary(bool canAssign) {
  (void)canAssign;
  Token op = parser.previous;
  ParseRule* rule = getRule(op.type);

  parsePrecedence((Precedence)(rule->precedence + 1));

  switch (op.type) {
    case TOKEN_PLUS: emitAt(OP_ADD, op.line); break;
    case TOKEN_MINUS: emitAt(OP_SUBTRACT, op.line); break;
    case TOKEN_STAR: emitAt(OP_MULTIPLY, op.line); break;
    case TOKEN_SLASH: emitAt(OP_DIVIDE, op.line); break;
    case TOKEN_EQUAL_EQUAL: emitAt(OP_EQUAL, op.line); break;
    case TOKEN_BANG_EQUAL:
      emitAt(OP_EQUAL, op.line);
      emitAt(OP_NOT, op.line);
      break;
    case TOKEN_GREATER: emitAt(OP_GREATER, op.line); break;
    case TOKEN_LESS: emitAt(OP_LESS, op.line); break;
    case TOKEN_GREATER_EQUAL:
      emitAt(OP_LESS, op.line);
      emitAt(OP_NOT, op.line);
      break;
    case TOKEN_LESS_EQUAL:
      emitAt(OP_GREATER, op.line);
      emitAt(OP_NOT, op.line);
      break;
    default: return;
  }
}

static int emitJump(uint8_t op, int line) {
  emitAt(op, line);
  emitAt(0xff, line);
  emitAt(0xff, line);
  return currentChunk->count - 2;
}

static void patchJump(int offset) {
  int distance = currentChunk->count - offset - 2;

  if (distance > UINT16_MAX) {
    errorAt(&parser.previous, "Too much code to jump over.");
    return;
  }

  currentChunk->code[offset] = (uint8_t)(distance >> 8);
  currentChunk->code[offset + 1] = (uint8_t)(distance & 0xff);
}

static void conditional(bool canAssign) {
  (void)canAssign;
  int line = parser.previous.line;
  int otherwise = emitJump(OP_JUMP_IF_FALSE, line);

  emitAt(OP_POP, line);
  expression();
  consume(TOKEN_COLON, "Expect ':' after then branch.");

  int end = emitJump(OP_JUMP, line);
  patchJump(otherwise);
  emitAt(OP_POP, line);
  parsePrecedence(PREC_CONDITIONAL);
  patchJump(end);
}

static void andExpression(bool canAssign) {
  (void)canAssign;
  int end = emitJump(OP_JUMP_IF_FALSE, parser.previous.line);
  emitByte(OP_POP);
  parsePrecedence(PREC_EQUALITY);
  patchJump(end);
}

static void orExpression(bool canAssign) {
  (void)canAssign;
  int otherwise = emitJump(OP_JUMP_IF_FALSE, parser.previous.line);
  int end = emitJump(OP_JUMP, parser.previous.line);

  patchJump(otherwise);
  emitByte(OP_POP);
  parsePrecedence(PREC_AND);
  patchJump(end);
}

static void callExpression(bool canAssign) {
  (void)canAssign;
  int count = 0;

  if (parser.current.type != TOKEN_RIGHT_PAREN) {
    do {
      expression();
      count++;
      if (count > 255) {
        errorAt(&parser.previous, "Can't have more than 255 arguments.");
      }
    } while (match(TOKEN_COMMA));
  }

  consume(TOKEN_RIGHT_PAREN, "Expect ')' after arguments.");
  emitByte(OP_CALL);
  emitByte((uint8_t)count);
}

static ParseRule rules[TOKEN_COUNT] = {
  [TOKEN_AND]           = {NULL, andExpression, PREC_AND},
  [TOKEN_OR]            = {NULL, orExpression, PREC_OR},
  [TOKEN_LEFT_PAREN]    = {grouping, callExpression, PREC_CALL},
  [TOKEN_MINUS]         = {unary, binary, PREC_TERM},
  [TOKEN_PLUS]          = {NULL, binary, PREC_TERM},
  [TOKEN_SLASH]         = {NULL, binary, PREC_FACTOR},
  [TOKEN_STAR]          = {NULL, binary, PREC_FACTOR},
  [TOKEN_QUESTION]      = {NULL, conditional, PREC_CONDITIONAL},
  [TOKEN_BANG]          = {unary, NULL, PREC_NONE},
  [TOKEN_BANG_EQUAL]    = {NULL, binary, PREC_EQUALITY},
  [TOKEN_EQUAL_EQUAL]   = {NULL, binary, PREC_EQUALITY},
  [TOKEN_GREATER]       = {NULL, binary, PREC_COMPARISON},
  [TOKEN_GREATER_EQUAL] = {NULL, binary, PREC_COMPARISON},
  [TOKEN_LESS]          = {NULL, binary, PREC_COMPARISON},
  [TOKEN_LESS_EQUAL]    = {NULL, binary, PREC_COMPARISON},
  [TOKEN_IDENTIFIER]   = {variable, NULL, PREC_NONE},
  [TOKEN_NUMBER]       = {number, NULL, PREC_NONE},
  [TOKEN_STRING]       = {string, NULL, PREC_NONE},
  [TOKEN_FALSE]        = {literal, NULL, PREC_NONE},
  [TOKEN_TRUE]         = {literal, NULL, PREC_NONE},
  [TOKEN_NIL]          = {literal, NULL, PREC_NONE}
};

static ParseRule* getRule(TokenType type) {
  return &rules[type];
}

static void parsePrecedence(Precedence precedence) {
  advance();
  ParseFn prefix = getRule(parser.previous.type)->prefix;

  if (prefix == NULL) {
    errorAt(&parser.previous, "Expect expression.");
    return;
  }

  bool canAssign = precedence <= PREC_ASSIGNMENT;
  prefix(canAssign);

  while (precedence <= getRule(parser.current.type)->precedence) {
    advance();
    getRule(parser.previous.type)->infix(canAssign);
  }

  if (canAssign && match(TOKEN_EQUAL)) {
    errorAt(&parser.previous, "Invalid assignment target.");
  }
}

static void expression(void) {
  parsePrecedence(PREC_ASSIGNMENT);
}

static void beginScope(void) {
  scopeDepth++;
}

static void endScope(void) {
  scopeDepth--;

  while (localCount > 0 && locals[localCount - 1].depth > scopeDepth) {
    emitByte(locals[localCount - 1].captured ?
        OP_CLOSE_UPVALUE : OP_POP);
    localCount--;
  }
}

static void addLocal(Token name, bool constant) {
  if (localCount > 0xffffff) {
    errorAt(&name, "Too many locals.");
    return;
  }

  if (localCount == localCapacity) {
    int old = localCapacity;
    localCapacity = GROW_CAPACITY(old);
    locals = GROW_ARRAY(Local, locals, old, localCapacity);
  }

  locals[localCount++] = (Local){name, -1, constant, false};
}

static int declareName(Token name, bool constant) {
  int index = 0;

  if (scopeDepth > 0) {
    for (int i = localCount - 1; i >= 0; i--) {
      if (locals[i].depth >= 0 && locals[i].depth < scopeDepth) break;

      if (sameName(name, locals[i].name)) {
        errorAt(&name, "Already a variable with this name in this scope.");
      }
    }
    addLocal(name, constant);
  } else {
    index = identifierConstant(name);
    Value key = currentChunk->constants.values[index], ignored;

    if (constant) {
      if (tableGet(&declaredGlobals, key, &ignored) ||
          tableGet(&vm.globals, key, &ignored)) {
        errorAt(&name, "Can't redeclare this global as const.");
      }
    } else if (tableGet(&readOnlyGlobals, key, &ignored)) {
      errorAt(&name, "Can't redeclare a const global.");
    }

    tableSet(&declaredGlobals, key, BOOL_VAL(true));
  }

  return index;
}

static void varDeclaration(bool constant) {
  consume(TOKEN_IDENTIFIER, "Expect variable name.");
  Token name = parser.previous;
  int index = declareName(name, constant);

  if (match(TOKEN_EQUAL)) expression();
  else {
    if (constant) errorAt(&name, "A const variable needs an initializer.");
    emitByte(OP_NIL);
  }

  consume(TOKEN_SEMICOLON, "Expect ';' after variable declaration.");

  if (scopeDepth > 0) {
    locals[localCount - 1].depth = scopeDepth;
  } else {
    emitIndex(constant ? OP_DEFINE_CONST : OP_DEFINE_GLOBAL,
        constant ? OP_DEFINE_CONST_LONG : OP_DEFINE_GLOBAL_LONG,
        index, name.line);
  }
}

static void initCompiler(Compiler* compiler) {
  compiler->enclosing = currentCompiler;
  compiler->function = newFunction();
  initTable(&compiler->names);

  compiler->localList = NULL;
  compiler->count = compiler->capacity = compiler->depth = 0;
  compiler->loop = NULL;
  compiler->captures = NULL;
  compiler->captureCapacity = 0;
  currentCompiler = compiler;

  // slot zero holds the function being called
  Token hidden = {TOKEN_IDENTIFIER, "", 0, 1};
  addLocal(hidden, false);
  locals[0].depth = 0;
}

static ObjFunction* endCompiler(void) {
  emitByte(OP_NIL);
  emitByte(OP_RETURN);

  ObjFunction* function = currentCompiler->function;
  FREE_ARRAY(Local, locals, localCapacity);
  freeTable(&nameConstants);
  currentCompiler = currentCompiler->enclosing;
  return function;
}

static void functionDeclaration(void) {
  consume(TOKEN_IDENTIFIER, "Expect function name.");
  Token name = parser.previous;
  int index = declareName(name, false);
  bool local = scopeDepth > 0;

  if (local) locals[localCount - 1].depth = scopeDepth;

  Compiler compiler;
  initCompiler(&compiler);
  compiler.function->name = copyString(name.start, name.length);
  beginScope();

  consume(TOKEN_LEFT_PAREN, "Expect '(' after function name.");

  if (parser.current.type != TOKEN_RIGHT_PAREN) {
    do {
      compiler.function->arity++;

      if (compiler.function->arity > 255) {
        errorAt(&parser.current, "Can't have more than 255 parameters.");
      }

      consume(TOKEN_IDENTIFIER, "Expect parameter name.");
      declareName(parser.previous, false);
      locals[localCount - 1].depth = scopeDepth;
    } while (match(TOKEN_COMMA));
  }

  consume(TOKEN_RIGHT_PAREN, "Expect ')' after parameters.");
  consume(TOKEN_LEFT_BRACE, "Expect '{' before function body.");
  block();

  ObjFunction* function = endCompiler();
  int constant = makeConstant(OBJ_VAL(function));
  emitIndex(OP_CLOSURE, OP_CLOSURE_LONG, constant, name.line);

  for (int i = 0; i < function->upvalueCount; i++) {
    Upvalue upvalue = compiler.captures[i];
    emitByte(upvalue.isLocal ? 1 : 0);

    // captures can refer to local slots beyond 255 too
    emitByte((uint8_t)upvalue.index);
    emitByte((uint8_t)(upvalue.index >> 8));
    emitByte((uint8_t)(upvalue.index >> 16));
  }

  FREE_ARRAY(Upvalue, compiler.captures, compiler.captureCapacity);

  if (!local) {
    emitIndex(OP_DEFINE_GLOBAL, OP_DEFINE_GLOBAL_LONG, index, name.line);
  }
}

static void returnStatement(void) {
  if (currentCompiler->enclosing == NULL) {
    errorAt(&parser.previous, "Can't return from top-level code.");
  }

  if (match(TOKEN_SEMICOLON)) emitByte(OP_NIL);
  else {
    expression();
    consume(TOKEN_SEMICOLON, "Expect ';' after return value.");
  }

  emitByte(OP_RETURN);
}

static void block(void) {
  while (parser.current.type != TOKEN_RIGHT_BRACE &&
      parser.current.type != TOKEN_EOF) {
    declaration();
  }
  consume(TOKEN_RIGHT_BRACE, "Expect '}' after block.");
}

static void emitLoop(int start) {
  emitByte(OP_LOOP);
  int distance = currentChunk->count + 2 - start;

  if (distance > UINT16_MAX) {
    errorAt(&parser.previous, "Loop body too large.");
  }

  emitByte((uint8_t)(distance >> 8));
  emitByte((uint8_t)distance);
}

static void ifStatement(void) {
  consume(TOKEN_LEFT_PAREN, "Expect '(' after 'if'.");
  expression();
  consume(TOKEN_RIGHT_PAREN, "Expect ')' after condition.");

  int otherwise = emitJump(OP_JUMP_IF_FALSE, parser.previous.line);
  emitByte(OP_POP);
  statement();

  int end = emitJump(OP_JUMP, parser.previous.line);
  patchJump(otherwise);
  emitByte(OP_POP);

  if (match(TOKEN_ELSE)) statement();
  patchJump(end);
}

static void whileStatement(void) {
  Loop loop = {currentLoop, currentChunk->count, scopeDepth};
  currentLoop = &loop;

  consume(TOKEN_LEFT_PAREN, "Expect '(' after 'while'.");
  expression();
  consume(TOKEN_RIGHT_PAREN, "Expect ')' after condition.");

  int end = emitJump(OP_JUMP_IF_FALSE, parser.previous.line);
  emitByte(OP_POP);
  statement();
  emitLoop(loop.start);

  patchJump(end);
  emitByte(OP_POP);
  currentLoop = loop.enclosing;
}

static void forStatement(void) {
  beginScope();
  consume(TOKEN_LEFT_PAREN, "Expect '(' after 'for'.");
  int iterationSlot = -1;

  if (match(TOKEN_SEMICOLON)) {
    // no initializer
  } else if (match(TOKEN_VAR) || match(TOKEN_CONST)) {
    bool constant = parser.previous.type == TOKEN_CONST;
    varDeclaration(constant);
    iterationSlot = localCount - 1;
  } else {
    expression();
    consume(TOKEN_SEMICOLON, "Expect ';' after initializer.");
    emitByte(OP_POP);
  }

  int condition = currentChunk->count;
  int end = -1;

  if (!match(TOKEN_SEMICOLON)) {
    expression();
    consume(TOKEN_SEMICOLON, "Expect ';' after condition.");
    end = emitJump(OP_JUMP_IF_FALSE, parser.previous.line);
    emitByte(OP_POP);
  }

  // first iteration skips this transition; continue lands here
  int body = emitJump(OP_JUMP, parser.previous.line);
  int nextIteration = currentChunk->count;

  if (iterationSlot != -1) {
    emitIndex(OP_FRESH_LOCAL, OP_FRESH_LOCAL_LONG,
        iterationSlot, parser.previous.line);
  }

  if (!match(TOKEN_RIGHT_PAREN)) {
    expression();
    emitByte(OP_POP);
    consume(TOKEN_RIGHT_PAREN, "Expect ')' after for clauses.");
  }

  emitLoop(condition);
  patchJump(body);

  Loop loop = {currentLoop, nextIteration, scopeDepth};
  currentLoop = &loop;
  statement();
  emitLoop(nextIteration);

  if (end != -1) {
    patchJump(end);
    emitByte(OP_POP);
  }

  currentLoop = loop.enclosing;
  endScope();
}

static void continueStatement(void) {
  Token keyword = parser.previous;
  consume(TOKEN_SEMICOLON, "Expect ';' after 'continue'.");

  if (currentLoop == NULL) {
    errorAt(&keyword, "Can't use 'continue' outside a loop.");
    return;
  }

  for (int i = localCount - 1; i >= 0; i--) {
    if (locals[i].depth <= currentLoop->depth) break;
    emitByte(locals[i].captured ? OP_CLOSE_UPVALUE : OP_POP);
  }

  emitLoop(currentLoop->start);
}

static void switchStatement(void) {
  beginScope();
  consume(TOKEN_LEFT_PAREN, "Expect '(' after 'switch'.");
  expression();
  consume(TOKEN_RIGHT_PAREN, "Expect ')' after switch value.");
  consume(TOKEN_LEFT_BRACE, "Expect '{' before cases.");

  Token hidden = {TOKEN_IDENTIFIER, "", 0, parser.previous.line};
  addLocal(hidden, true);
  locals[localCount - 1].depth = scopeDepth;
  int slot = localCount - 1;

  int* ends = NULL;
  int count = 0, capacity = 0;
  bool hasDefault = false;

  while (parser.current.type != TOKEN_RIGHT_BRACE &&
      parser.current.type != TOKEN_EOF) {
    int next = -1;

    if (match(TOKEN_CASE)) {
      if (hasDefault) errorAt(&parser.previous, "Default must be last.");

      emitIndex(OP_GET_LOCAL, OP_GET_LOCAL_LONG, slot, parser.previous.line);
      expression();
      consume(TOKEN_COLON, "Expect ':' after case value.");
      emitByte(OP_EQUAL);

      next = emitJump(OP_JUMP_IF_FALSE, parser.previous.line);
      emitByte(OP_POP);
    } else if (match(TOKEN_DEFAULT)) {
      if (hasDefault) {
        errorAt(&parser.previous, "Only one default is allowed.");
      }

      hasDefault = true;
      consume(TOKEN_COLON, "Expect ':' after default.");
    } else {
      errorAt(&parser.current, "Expect 'case' or 'default'.");
      advance();
      continue;
    }

    while (parser.current.type != TOKEN_CASE &&
        parser.current.type != TOKEN_DEFAULT &&
        parser.current.type != TOKEN_RIGHT_BRACE &&
        parser.current.type != TOKEN_EOF) {
      statement();

      if (parser.panicMode) {
        while (parser.current.type != TOKEN_EOF &&
            parser.current.type != TOKEN_CASE &&
            parser.current.type != TOKEN_DEFAULT &&
            parser.current.type != TOKEN_RIGHT_BRACE &&
            parser.current.type != TOKEN_SEMICOLON) {
          advance();
        }

        match(TOKEN_SEMICOLON);
        parser.panicMode = false;
      }
    }

    if (count == capacity) {
      int old = capacity;
      capacity = GROW_CAPACITY(old);
      ends = GROW_ARRAY(int, ends, old, capacity);
    }

    ends[count++] = emitJump(OP_JUMP, parser.previous.line);

    if (next != -1) {
      patchJump(next);
      emitByte(OP_POP);
    }
  }

  consume(TOKEN_RIGHT_BRACE, "Expect '}' after switch.");
  for (int i = 0; i < count; i++) patchJump(ends[i]);
  FREE_ARRAY(int, ends, capacity);
  endScope();
}

static void statement(void) {
  if (match(TOKEN_RETURN)) returnStatement();
  else if (match(TOKEN_PRINT)) {
    expression();
    consume(TOKEN_SEMICOLON, "Expect ';' after value.");
    emitByte(OP_PRINT);
  } else if (match(TOKEN_LEFT_BRACE)) {
    beginScope();
    block();
    endScope();
  } else if (match(TOKEN_IF)) ifStatement();
  else if (match(TOKEN_WHILE)) whileStatement();
  else if (match(TOKEN_FOR)) forStatement();
  else if (match(TOKEN_SWITCH)) switchStatement();
  else if (match(TOKEN_CONTINUE)) continueStatement();
  else {
    expression();
    consume(TOKEN_SEMICOLON, "Expect ';' after expression.");
    emitByte(OP_POP);
  }
}

static void synchronize(void) {
  parser.panicMode = false;

  while (parser.current.type != TOKEN_EOF) {
    if (parser.previous.type == TOKEN_SEMICOLON) return;

    switch (parser.current.type) {
      case TOKEN_VAR: case TOKEN_CONST: case TOKEN_PRINT:
      case TOKEN_IF: case TOKEN_WHILE: case TOKEN_FOR:
      case TOKEN_SWITCH: case TOKEN_CONTINUE: case TOKEN_RIGHT_BRACE:
        return;
      default: advance();
    }
  }
}

static void declaration(void) {
  if (match(TOKEN_FUN)) functionDeclaration();
  else if (match(TOKEN_VAR)) varDeclaration(false);
  else if (match(TOKEN_CONST)) varDeclaration(true);
  else statement();

  if (parser.panicMode) synchronize();
}

static void collectConstants(const char* source) {
  initScanner(source);
  int braces = 0, parens = 0;
  Token token;

  while ((token = scanToken()).type != TOKEN_EOF) {
    if (token.type == TOKEN_LEFT_BRACE) braces++;
    else if (token.type == TOKEN_RIGHT_BRACE) braces--;
    else if (token.type == TOKEN_LEFT_PAREN) parens++;
    else if (token.type == TOKEN_RIGHT_PAREN) parens--;
    else if (token.type == TOKEN_CONST && braces == 0 && parens == 0) {
      Token name = scanToken();

      if (name.type == TOKEN_IDENTIFIER) {
        tableSet(&readOnlyGlobals,
            OBJ_VAL(copyString(name.start, name.length)), BOOL_VAL(true));
      }
    }
  }
}

ObjFunction* compile(const char* source) {
  initTable(&readOnlyGlobals);
  initTable(&declaredGlobals);
  tableAddAll(&vm.constGlobals, &readOnlyGlobals);

  collectConstants(source);
  initScanner(source);
  currentCompiler = NULL;

  Compiler compiler;
  initCompiler(&compiler);

  parser.hadError = parser.panicMode = false;
  parser.current = (Token){TOKEN_EOF, source, 0, 1};
  parser.previous = parser.current;
  advance();

  while (!match(TOKEN_EOF)) declaration();

#ifdef DEBUG_CONSTANTS
  if (!parser.hadError) {
    printf("constant slots: %d\n", currentChunk->constants.count);
  }
#endif

  ObjFunction* function = endCompiler();
  FREE_ARRAY(Upvalue, compiler.captures, compiler.captureCapacity);
  freeTable(&readOnlyGlobals);
  freeTable(&declaredGlobals);
  return parser.hadError ? NULL : function;
}