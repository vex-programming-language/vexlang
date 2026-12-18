#ifndef VEX_INSTANCE_METHOD_H
#define VEX_INSTANCE_METHOD_H

#include "base/base.h"

/**
 * Canonical identifiers for built-in runtime/stdlib classes recognized by the compiler.
 */
typedef enum BuiltinClassId {
    BUILTIN_CLASS_NONE = 0,
    BUILTIN_CLASS_CONSOLE,
    BUILTIN_CLASS_OBJECT,
    BUILTIN_CLASS_FUNCTION,
    BUILTIN_CLASS_SYSTEM,
    BUILTIN_CLASS_CLASS,
    BUILTIN_CLASS_ARRAY,
    BUILTIN_CLASS_STRING,
    BUILTIN_CLASS_UTF8,
    BUILTIN_CLASS_RANGE,
    BUILTIN_CLASS_ENUM,
    BUILTIN_CLASS_ANNOTATION,
    BUILTIN_CLASS_MATH,
    BUILTIN_CLASS_MEMORY,
    BUILTIN_CLASS_F16,
    BUILTIN_CLASS_F32,
    BUILTIN_CLASS_F64,
    BUILTIN_CLASS_OBJC,
    BUILTIN_CLASS_BOOL,
    BUILTIN_CLASS_NUMBER,
    BUILTIN_CLASS_STRUCT,
    BUILTIN_CLASS_COMPILER,
    BUILTIN_CLASS_TYPE,
    BUILTIN_CLASS_FIELD,
    BUILTIN_CLASS_RELATIONAL
} BuiltinClassId;

/**
 * Behavioral flags for built-in methods (used by checker, doctor, substrate, and emitter).
 */
typedef enum MethodFlags {
    METH_FLAG_NONE        = 0u,
    METH_FLAG_ALLOCATES   = 1u << 0,
    METH_FLAG_NON_NEG     = 1u << 1,
    METH_FLAG_NEVER_NULL  = 1u << 2,
    METH_FLAG_PURE        = 1u << 3,
    METH_FLAG_NO_HOTCODE  = 1u << 4,
    METH_FLAG_TERMINATES  = 1u << 5
} MethodFlags;

/**
 * Declarative row for a built-in class name.
 *
 * BuiltinClassId id         - canonical class enum
 * string         name       - vexlang class name
 * bool           isStateless - true when direct instantiation Class() is forbidden
 */
typedef struct BuiltinClassRule {
    BuiltinClassId id;
    string         name;
    bool           isStateless;
} BuiltinClassRule;

/**
 * Declarative row for a built-in intrinsic method.
 *
 * BuiltinClassId owner      - owning built-in class
 * string         name       - method name
 * string         returnType - return type name ("fn" for void, "" for polymorphic)
 * bool           returnSlice - true if return type is T[]
 * u32            flags      - MethodFlags bitmask
 */
typedef struct BuiltinMethodRule {
    BuiltinClassId owner;
    string         name;
    string         returnType;
    bool           returnSlice;
    u32            flags;
} BuiltinMethodRule;

extern readonly BuiltinClassRule  BUILTIN_CLASS_TABLE[];
extern readonly bytes             BUILTIN_CLASS_TABLE_COUNT;

extern readonly BuiltinMethodRule BUILTIN_METHOD_TABLE[];
extern readonly bytes             BUILTIN_METHOD_TABLE_COUNT;

/**
 * Looks up a built-in class rule by name.
 * @param name class name slice
 * @return pointer to BuiltinClassRule, or nullptr if not built-in
 */
readonly BuiltinClassRule *Method_findBuiltinClass(VexStr name);

/**
 * Looks up a built-in method rule by class name and method name.
 * @param className  class name slice
 * @param methodName method name slice
 * @return pointer to BuiltinMethodRule, or nullptr if not built-in
 */
readonly BuiltinMethodRule *Method_find(VexStr className, VexStr methodName);

/**
 * Returns true if a built-in method is guaranteed to return a non-negative length or count.
 * @param className  class name slice
 * @param methodName method name slice
 * @return true when result >= 0 is guaranteed
 */
bool Method_isNonNegLength(VexStr className, VexStr methodName);

#endif
