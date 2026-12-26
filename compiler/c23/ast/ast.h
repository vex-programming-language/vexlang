#ifndef VEX_AST_H
#define VEX_AST_H

#include "lex/lex.h"

typedef struct VexExpr VexExpr;
typedef struct VexStmt VexStmt;
typedef struct VexParam VexParam;

/**
 * Annotation retention lifecycle level.
 */
typedef enum VexAnnotRetention {
    VEX_ANNOT_RET_SOURCE  = 0,
    VEX_ANNOT_RET_VEXC    = 1,
    VEX_ANNOT_RET_RUNTIME = 2
} VexAnnotRetention;

/**
 * Attached annotation use (e.g. #hotcode, #notnull, #ClassName.annot(...)).
 * @field owner optional qualifying class name
 * @field name  annotation name
 * @field args  arena-allocated parsed argument expressions
 * @field line  1-based source line
 */
typedef struct VexAnnotUse {
    VexStr    owner;
    VexStr    name;
    VexStr    firstArg;
    VexExpr **args;
    bytes     argCount;
    bool      hasArgs;
    u32       intArgs[4];
    bool      intArgValid[4];
    u32       line;
} VexAnnotUse;

/**
 * Generic type parameter constraint kind.
 */
typedef enum VexGenericBound {
    VEX_GBOUND_NONE      = 0,
    VEX_GBOUND_HANDLE    = 1,
    VEX_GBOUND_PRIMITIVE = 2,
    VEX_GBOUND_SCALAR    = 3
} VexGenericBound;

/**
 * Expression node kinds in the vex lang AST.
 */
typedef enum VexExprKind {
    VEX_EXPR_INT = 0,
    VEX_EXPR_FLOAT,
    VEX_EXPR_STRING,
    VEX_EXPR_CHAR,
    VEX_EXPR_BOOL,
    VEX_EXPR_NULL,
    VEX_EXPR_EMPTY_BLOCK,
    VEX_EXPR_SELF,
    VEX_EXPR_IDENT,
    VEX_EXPR_MEMBER,
    VEX_EXPR_INDEX,
    VEX_EXPR_SLICE,
    VEX_EXPR_FN_REF,
    VEX_EXPR_CALL,
    VEX_EXPR_CAST,
    VEX_EXPR_UNARY,
    VEX_EXPR_POSTFIX,
    VEX_EXPR_BINARY,
    VEX_EXPR_TERNARY,
    VEX_EXPR_LAMBDA,
    VEX_EXPR_VIEW_LIT
} VexExprKind;

/**
 * AST expression node.
 */
struct VexExpr {
    VexExprKind kind;
    u32         line;
    u32         col;
    u8          parenDepth;
    union {
        VexStr lit;
        bool   boolVal;
        struct {
            VexExpr *object;
            VexStr   field;
        } member;
        struct {
            VexExpr *object;
            VexExpr *index;
            VexStr  *genericArgs;
            bytes    genericArgCount;
        } index;
        struct {
            VexExpr *object;
            VexExpr *start;
            VexExpr *end;
            VexExpr *step;
        } slice;
        struct {
            VexStr owner;
            VexStr target;
        } fnRef;
        struct {
            VexExpr  *callee;
            VexStr   *genericArgs;
            bytes     genericArgCount;
            VexExpr **args;
            bytes     argCount;
            bool      isConstructDelegate;
        } call;
        struct {
            VexStr   typeName;
            VexStr  *genericArgs;
            bytes    genericArgCount;
            bool     isSlice;
            bool     isAtomicCast;
            bool     isDiscard;
            VexExpr *operand;
        } cast;
        struct {
            VexTokenKind op;
            VexExpr     *operand;
        } unary;
        struct {
            VexTokenKind op;
            VexExpr     *operand;
        } postfix;
        struct {
            VexTokenKind op;
            VexExpr     *left;
            VexExpr     *right;
        } binary;
        struct {
            VexExpr *cond;
            VexExpr *thenExpr;
            VexExpr *elseExpr;
        } ternary;
        struct {
            VexStr typeName;
            bool   isAlign;
        } sizeQuery;
        struct {
            u32       lambdaId;
            VexStr    returnType;
            bool      returnIsSlice;
            VexParam *params;
            bytes     paramCount;
            VexStmt **body;
            bytes     bodyCount;
        } lambda;
        struct {
            VexExpr **items;
            bytes     itemCount;
        } viewLit;
    } as;
};

/**
 * Single variable initializer inside a C-style for-loop header.
 */
typedef struct VexForInitVar {
    VexStr   typeName;
    VexStr  *genericArgs;
    bytes    genericArgCount;
    bool     isSlice;
    bool     isFinal;
    bool     isAtomic;
    bool     isNotNull;
    bool     isNonZero;
    bool     isAbsolute;
    VexStr   varName;
    VexExpr *init;
} VexForInitVar;

/**
 * Single case arm inside a switch statement.
 */
typedef struct VexSwitchCase {
    VexExpr **values;
    bytes     valueCount;
    bool      isDefault;
    bool      isTypeCase;
    VexStr    caseTypeName;
    VexStr   *caseGenericArgs;
    bytes     caseGenericArgCount;
    bool      caseIsSlice;
    VexStr    caseVarName;
    VexExpr  *guard;
    VexStmt **body;
    bytes     bodyCount;
    u32       line;
} VexSwitchCase;

/**
 * Statement node kinds in the vex lang AST.
 */
typedef enum VexStmtKind {
    VEX_STMT_VAR_DECL = 0,
    VEX_STMT_ASSIGN,
    VEX_STMT_RETURN,
    VEX_STMT_IF,
    VEX_STMT_WHILE,
    VEX_STMT_FOR_C,
    VEX_STMT_FOR_IN,
    VEX_STMT_SWITCH,
    VEX_STMT_BREAK,
    VEX_STMT_CONTINUE,
    VEX_STMT_DECONSTRUCT,
    VEX_STMT_EXPR,
    VEX_STMT_BLOCK
} VexStmtKind;

/**
 * AST statement node.
 */
struct VexStmt {
    VexStmtKind kind;
    u32         line;
    u32         col;
    union {
        struct {
            VexStr   typeName;
            VexStr  *genericArgs;
            bytes    genericArgCount;
            VexStr   varName;
            VexStr   arrayLen;
            bool     isSlice;
            bool     isFinal;
            bool     isAtomic;
            bool     isNonZero;
            bool     isAbsolute;
            bool     hasIntention;
            bool     isFnVar;
            bool     fnVariadic;
            VexStr   fnReturnType;
            VexStr  *fnParamTypes;
            VexStr  *fnParamNames;
            bool    *fnParamSlices;
            bytes    fnParamCount;
            VexExpr *init;
        } varDecl;
        struct {
            VexExpr     *target;
            VexTokenKind op;
            VexExpr     *value;
        } assign;
        struct {
            VexExpr *value;
        } ret;
        struct {
            VexExpr  *cond;
            VexStmt **thenStmts;
            bytes     thenCount;
            VexStmt **elseStmts;
            bytes     elseCount;
        } ifStmt;
        struct {
            VexExpr  *cond;
            VexStmt **body;
            bytes     bodyCount;
        } whileStmt;
        struct {
            VexForInitVar *inits;
            bytes          initCount;
            VexExpr       *cond;
            VexExpr       *step;
            VexStmt       *stepStmt;
            VexStmt      **body;
            bytes          bodyCount;
        } forC;
        struct {
            VexStr    typeName;
            VexStr   *genericArgs;
            bytes     genericArgCount;
            bool      isSlice;
            bool      isFinal;
            bool      isAtomic;
            bool      isNotNull;
            VexStr    varName;
            VexExpr  *iterable;
            VexStmt **body;
            bytes     bodyCount;
        } forIn;
        struct {
            VexStr         bindName;
            VexExpr       *expr;
            VexSwitchCase *cases;
            bytes          caseCount;
        } switchStmt;
        struct {
            VexStr rawBody;
        } asmStmt;
        struct {
            VexExpr *target;
            VexExpr *replacement;
            bool     isNullSafe;
        } decon;
        struct {
            VexExpr  *arenaExpr;
            VexStmt **body;
            bytes     bodyCount;
        } pushCtx;
        struct {
            VexExpr *expr;
        } exprStmt;
        struct {
            VexStmt **stmts;
            bytes     count;
            bool      isFlatChain;
        } block;
    } as;
};

/**
 * Function or annotation parameter entry.
 */
struct VexParam {
    VexStr       typeName;
    VexStr      *genericArgs;
    bytes        genericArgCount;
    VexStr       name;
    VexStr       arrayLen;
    bool         isSlice;
    bool         isSelf;
    bool         isFinal;
    bool         isAtomic;
    bool         isVariadic;
    u32          variadicMax;
    bool         isFnParam;
    bool         isNotNull;
    bool         isNonZero;
    bool         isAbsolute;
    bool         isBounded;
    bool         isHandle;
    bool         isDiscrete;
    VexStr       fnReturnType;
    VexStr      *fnReturnGenericArgs;
    bytes        fnReturnGenericArgCount;
    VexStr      *fnParamTypes;
    bool        *fnParamSlices;
    bool         fnParamHasPack;
    bytes        fnParamCount;
    VexStr       paramVariantName;
    bool         paramQualExplicit;
    bool         isAnonParam;
    VexStr      *paramFieldTypes;
    VexStr      *paramFieldNames;
    bytes        paramFieldCount;
    VexAnnotUse *annots;
    bytes        annotCount;
    u32          line;
};

/**
 * Instance field inside a class struct block (including function-typed fields).
 */
typedef struct VexField {
    VexStr       typeName;
    VexStr      *genericArgs;
    bytes        genericArgCount;
    VexStr       name;
    VexStr       arrayLen;
    bool         isSlice;
    bool         isPublic;
    bool         isInternal;
    bool         isPrivate;
    bool         isFinal;
    bool         isAtomic;
    bool         isFnField;
    bool         fnVariadic;
    bool         fnParamIsPack;
    bool         isNotNull;
    bool         isNonZero;
    bool         isAbsolute;
    VexStr       fnReturnType;
    VexStr      *fnParamTypes;
    bool        *fnParamSlices;
    bytes        fnParamCount;
    VexAnnotUse *annots;
    bytes        annotCount;
    VexStr       docComment;
    u32          line;
} VexField;

/**
 * Enum declaration with symbolic tag variants.
 */
typedef struct VexEnumDecl {
    VexStr   name;
    VexStr  *variants;
    i64     *variantValues;
    bool    *hasVariantValue;
    bytes    variantCount;
    u32      line;
} VexEnumDecl;

/**
 * Single member pack inside a grouped param declaration.
 *
 * VexStr  name           - member name (e.g. uniforms, x, y)
 * VexStr *fieldTypes     - ordered flat field type names (e.g. u32, u32, f32)
 * bool   *fieldSlices    - slice flag per field
 * bytes   fieldCount     - number of flat fields in this pack
 * VexStr  payloadType    - legacy single-field alias (mirrors fieldTypes[0])
 * bool    payloadIsSlice - legacy single-field slice flag
 * VexStr  payloadField   - legacy single-field name
 * bool    hasPayload     - true when fieldCount > 0
 * u32     line           - source line of the member declaration
 */
typedef struct VexParamVariant {
    VexStr  name;
    VexStr *fieldTypes;
    bool   *fieldSlices;
    bytes   fieldCount;
    VexStr  payloadType;
    bool    payloadIsSlice;
    VexStr  payloadField;
    bool    hasPayload;
    u32     line;
} VexParamVariant;

/**
 * Grouped parameter pack declaration introduced by 'param Name { (T1, T2, ...) member; ... }'.
 *
 * VexStr           name         - group type name (e.g. FireParams, Parameters)
 * VexParamVariant *variants     - ordered member pack table (zero runtime tag)
 * bytes            variantCount - number of member packs
 * u32              line         - source line of the param keyword
 */
typedef struct VexParamDecl {
    VexStr           name;
    VexParamVariant *variants;
    bytes            variantCount;
    u32              line;
} VexParamDecl;

/**
 * Annotation declaration inside an annotation { ... } block.
 */
typedef struct VexAnnotationItem {
    VexStr    name;
    VexParam *params;
    bytes     paramCount;
    VexExpr  *init;
    bool      isInternal;
    bool      isPrivate;
    u32       line;
} VexAnnotationItem;

/**
 * Module-internal variable declared inside class outside struct {}.
 */
typedef struct VexModuleVar {
    VexStr   typeName;
    VexStr  *genericArgs;
    bytes    genericArgCount;
    VexStr   name;
    VexStr   arrayLen;
    bool     isSlice;
    bool     isFinal;
    bool     isAtomic;
    bool     isIntrinsic;
    VexExpr *init;
    u32      line;
} VexModuleVar;

/**
 * Single extern function entry inside an extern "header.h" { ... } block.
 */
typedef struct VexExternFn {
    VexStr    returnType;
    bool      returnIsSlice;
    VexStr    name;
    VexParam *params;
    bytes     paramCount;
    bool      hasParams;
    u32       line;
} VexExternFn;

/**
 * Extern C header block inside a class.
 */
typedef struct VexExternBlock {
    VexStr       header;
    VexExternFn *fns;
    bytes        fnCount;
    u32          line;
} VexExternBlock;

/**
 * Class method, static function, or constructor.
 */
/**
 * Adopted #reflect method reference inside a class #implements { Owner::method, ... } block.
 * @field ownerClass abstract class declaring the #reflect method
 * @field methodName name of the #reflect method
 * @field line       1-based source line
 */
typedef struct VexImplEntry {
    VexStr ownerClass;
    VexStr methodName;
    u32    line;
} VexImplEntry;

typedef struct VexMethod {
    VexStr       returnType;
    VexStr      *returnGenericArgs;
    bytes        returnGenericArgCount;
    bool         returnIsSlice;
    VexStr       name;
    bool         isConstruct;
    bool         isDeconstruct;
    bool         isPrivate;
    bool         isInternal;
    bool         isAbstract;
    bool         isFinal;
    bool         isOverride;
    bool         isIntrinsic;
    bool         isInterface;
    bool         isExtern;
    VexStr       externAlias;
    bool         isPrimitive;
    bool         isGetter;
    bool         isSetter;
    bool         isHotcode;
    bool         isColdcode;
    bool         isDiscrete;
    u32          discreteLocalX;
    u32          discreteLocalY;
    u32          discreteLocalZ;
    bool         isNotNull;
    bool         isNonZero;
    bool         isAbsolute;
    bool         isExport;
    bool         isTest;
    VexStr       testLabel;
    bool         hasSelf;
    bool         isVariadic;
    VexParam    *params;
    bytes        paramCount;
    VexStmt    **body;
    bytes        bodyCount;
    VexAnnotUse *annots;
    bytes        annotCount;
    VexStr       docComment;
    u32          line;
} VexMethod;

/**
 * Top-level #import entry.
 */
typedef struct VexImport {
    VexStr path;
    VexStr className;
    VexStr externAlias;
    VexStr resolvedClassName;
    bool   isExtern;
    bool   isVexc;
    u32    line;
} VexImport;

/**
 * Root AST for one .vex translation unit (one class per file).
 */
typedef struct VexFile {
    string             filename;
    string             source;
    VexStr             packageName;
    VexImport         *imports;
    bytes              importCount;
    VexAnnotUse       *annots;
    bytes              annotCount;

    VexStr             className;
    VexStr             parentName;
    bool               isFinal;
    bool               isAbstract;
    bool               isInternal;
    bool               isPrivate;
    bool               isHotcode;
    bool               isColdcode;
    bool               isDiscrete;
    bool               isPrimitive;
    bool               isScalar;
    bool               isCloseable;
    bool               isDocument;
    VexStr             packageDoc;
    VexStr             docComment;
    bool               isFromVexc;
    VexStr             vexcAlias;
    VexStr             vexcSymbolPrefix;
    VexStr             primitiveAlias;
    VexStr            *primitiveDecls;
    bytes              primitiveDeclCount;
    bytes              primitiveFieldCount;
    bool               hasStruct;
    bool               hasExplicitStruct;
    bool               hasInterface;
    bool               inheritsStruct;
    VexStr            *genericParams;
    VexGenericBound   *genericParamBounds;
    bytes              genericParamCount;
    bool               hasVariadicGeneric;

    VexModuleVar      *modVars;
    bytes              modVarCount;
    VexEnumDecl       *enums;
    bytes              enumCount;
    VexParamDecl      *paramDecls;
    bytes              paramDeclCount;
    VexAnnotationItem *annotations;
    bytes              annotationCount;
    VexExternBlock    *externs;
    bytes              externCount;
    VexField          *fields;
    bytes              fieldCount;
    VexMethod         *methods;
    bytes              methodCount;
    VexImplEntry      *implEntries;
    bytes              implEntryCount;
    VexStr             outerClassName;
    struct VexFile    *nestedClasses;
    bytes              nestedClassCount;
} VexFile;

/**
 * Expression visitor callback for vex_ast_walk_expr / vex_ast_walk_stmts.
 * Return true to continue recursing into child nodes, or false to stop early.
 */
typedef bool (*VexAstExprFn)(readonly VexExpr *e, any ud);

/**
 * Statement visitor callback for vex_ast_walk_expr / vex_ast_walk_stmts.
 * Return true to continue recursing into child nodes, or false to stop early.
 */
typedef bool (*VexAstStmtFn)(readonly VexStmt *s, any ud);

bool vex_ast_walk_stmts(VexStmt *readonly *stmts,
                        bytes count,
                        VexAstExprFn onExpr,
                        VexAstStmtFn onStmt,
                        any ud);

bool vex_ast_walk_expr(readonly VexExpr *e,
                       VexAstExprFn onExpr,
                       VexAstStmtFn onStmt,
                       any ud);

#endif
