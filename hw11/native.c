#include <math.h>
#include <time.h>

#include "native.h"
#include "vm.h"

static bool clockNative(int count, Value* args,
    Value* result, const char** error) {
  (void)count;
  (void)args;
  (void)error;

  *result = NUMBER_VAL((double)clock() / CLOCKS_PER_SEC);
  return true;
}

static bool sqrtNative(int count, Value* args,
    Value* result, const char** error) {
  (void)count;

  if (!IS_NUMBER(args[0])) {
    *error = "sqrt() expects a number.";
    return false;
  }

  double number = AS_NUMBER(args[0]);
  if (number < 0) {
    *error = "sqrt() expects a nonnegative number.";
    return false;
  }

  *result = NUMBER_VAL(sqrt(number));
  return true;
}

static bool absNative(int count, Value* args,
    Value* result, const char** error) {
  (void)count;

  if (!IS_NUMBER(args[0])) {
    *error = "abs() expects a number.";
    return false;
  }

  *result = NUMBER_VAL(fabs(AS_NUMBER(args[0])));
  return true;
}

static bool lengthNative(int count, Value* args,
    Value* result, const char** error) {
  (void)count;

  if (!IS_STRING(args[0])) {
    *error = "length() expects a string.";
    return false;
  }

  // byte length, same as our string representation
  *result = NUMBER_VAL(AS_STRING(args[0])->length);
  return true;
}

static void defineNative(const char* name, int arity, NativeFn function) {
  ObjNative* native = newNative(name, arity, function);
  tableSet(&vm.globals, OBJ_VAL(native->name), OBJ_VAL(native));
}

void defineNatives(void) {
  defineNative("clock", 0, clockNative);
  defineNative("sqrt", 1, sqrtNative);
  defineNative("abs", 1, absNative);
  defineNative("length", 1, lengthNative);
}