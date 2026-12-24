#ifndef VEX_OVERSEER_H
#define VEX_OVERSEER_H

#include "ast/ast.h"

/**
 * Resolved static type metadata for an AST expression or declaration.
 */
typedef struct VexResolvedType {
    VexStr name;
    bool   isSlice;
    bool   isKnown;
    bool   isLValue;
} VexResolvedType;

/**
 * Per-expression metadata entry populated by the Overseer pass.
 */
typedef struct VexExprMeta {
    readonly VexExpr   *expr;
    VexResolvedType     type;
    readonly VexFile   *ownerClass;
    readonly VexMethod *calleeMethod;
    readonly VexField  *resolvedField;
    bool                hasConstInt;
    i64                 constInt;
    bool                hasConstBool;
    bool                constBool;
} VexExprMeta;

/**
 * Resolved compile-time policy descriptor for an Annotation declaration.
 */
typedef struct VexAnnotPolicy {
    readonly VexAnnotationItem *item;
    u32                         allowedTargets;
    u8                          retention;
    bool                        repeatable;
    bool                        inherited;
    u8                          category;
    bool                        hasExplicitPolicy;
} VexAnnotPolicy;

/**
 * Whole-program metadata, symbol ownership, and reachability state produced by Overseer.
 */
typedef struct VexOverseer {
    VexCompilerArena *arena;
    readonly VexFile *files;
    bytes             fileCount;
    VexExprMeta      *exprMeta;
    bytes             exprMetaCount;
    bytes             exprMetaCap;
    VexAnnotPolicy   *annotPolicies;
    bytes             annotPolicyCount;
    bytes             annotPolicyCap;
    bool            **liveMethods;
    bool              isLib;
    bool              hadError;
} VexOverseer;

/**
 * Runs the Overseer metadata, structural validation, and reachability pass.
 * @param ov        overseer state to initialize and populate
 * @param arena     compiler arena for metadata allocations
 * @param files     parsed VexFile units
 * @param fileCount number of parsed units
 * @param isLib     true when building a static library (all non-private methods live)
 * @return true when structural metadata checks pass with zero errors
 */
bool vex_overseer_run(VexOverseer *ov, VexCompilerArena *arena,
                      readonly VexFile *files, bytes fileCount, bool isLib);

/**
 * Finds a class AST unit by exact class name.
 * @param ov   populated overseer state
 * @param name class name to look up
 * @return matching VexFile pointer or nullptr
 */
readonly VexFile *vex_overseer_find_class(readonly VexOverseer *ov, VexStr name);

/**
 * Finds an enum declaration by exact enum/class name.
 * @param ov   populated overseer state
 * @param name enum name to look up
 * @return matching VexEnumDecl pointer or nullptr
 */
readonly VexEnumDecl *vex_overseer_find_enum(readonly VexOverseer *ov, VexStr name);

/**
 * Finds a struct field on a class or its ancestor chain.
 * @param ov       populated overseer state
 * @param cls      starting class
 * @param name     field name
 * @param outOwner optional output receiving the declaring class
 * @return matching VexField pointer or nullptr
 */
readonly VexField *vex_overseer_find_field(readonly VexOverseer *ov,
                                           readonly VexFile *cls,
                                           VexStr name,
                                           readonly VexFile **outOwner);

/**
 * Finds a non-constructor method on a single class.
 * @param cls  class to search
 * @param name method name
 * @return matching VexMethod pointer or nullptr
 */
readonly VexMethod *vex_overseer_find_method(readonly VexFile *cls, VexStr name);

/**
 * Finds a non-constructor method along a class and its ancestor chain.
 * @param ov       populated overseer state
 * @param cls      starting class
 * @param name     method name
 * @param outOwner optional output receiving the declaring class
 * @return matching VexMethod pointer or nullptr
 */
readonly VexMethod *vex_overseer_find_method_ancestors(readonly VexOverseer *ov,
                                                       readonly VexFile *cls,
                                                       VexStr name,
                                                       readonly VexFile **outOwner);

/**
 * Finds an adopted #reflect method along a class and its ancestor #implements blocks.
 * @param ov       populated overseer state
 * @param cls      starting class
 * @param name     adopted method name
 * @param outOwner optional output receiving the abstract class declaring the #reflect method
 * @return matching #reflect VexMethod pointer or nullptr
 */
readonly VexMethod *vex_overseer_find_impl_method(readonly VexOverseer *ov,
                                                  readonly VexFile *cls,
                                                  VexStr name,
                                                  readonly VexFile **outOwner);

/**
 * Finds a module-level variable declared inside a class outside struct {}.
 * @param cls  class to search
 * @param name module variable name
 * @return matching VexModuleVar pointer or nullptr
 */
readonly VexModuleVar *vex_overseer_find_mod_var(readonly VexFile *cls, VexStr name);

/**
 * Checks whether subName equals or inherits from baseName.
 * @param ov       populated overseer state
 * @param subName  candidate subclass name
 * @param baseName candidate base class name
 * @return true when subName is a subclass of baseName
 */
bool vex_overseer_is_subclass_of(readonly VexOverseer *ov, VexStr subName, VexStr baseName);

/**
 * Records resolved metadata for an expression node.
 * @param ov   overseer state
 * @param meta metadata entry to store
 */
fn vex_overseer_record_expr(VexOverseer *ov, VexExprMeta meta);

/**
 * Looks up previously recorded metadata for an AST expression pointer.
 * @param ov   populated overseer state
 * @param expr AST expression pointer
 * @return matching VexExprMeta pointer or nullptr
 */
readonly VexExprMeta *vex_overseer_lookup_expr(readonly VexOverseer *ov, readonly VexExpr *expr);

/**
 * Returns whether a method is reachable from program entrypoints.
 * @param ov      populated overseer state
 * @param fileIdx index into (*ov).files
 * @param methIdx index into (*ov).files[fileIdx].methods
 * @return true if the method is live
 */
bool vex_overseer_is_method_live(readonly VexOverseer *ov, bytes fileIdx, bytes methIdx);

/**
 * Checks whether a type name is declared as a `#primitive` in `core.primitive.Primitive`.
 * @param ov   populated overseer state
 * @param name candidate primitive type name
 * @return true when declared in the parsed `Primitive.vex` registry
 */
bool vex_overseer_is_primitive_type(readonly VexOverseer *ov, VexStr name);

/**
 * Resolves an annotation declaration by reflecting `core.primitive.Annotation`,
 * the current class, and imported classes in the parsed AST.
 * @param ov           populated overseer state
 * @param ctxFile      file where the annotation is used
 * @param ownerName    optional explicit owner class name (empty when unqualified)
 * @param annotName    annotation identifier without leading '#'
 * @param outOwner     optional output receiving the declaring class
 * @param outAmbiguous optional output set to true when multiple imports match
 * @return matching VexAnnotationItem pointer or nullptr
 */
readonly VexAnnotationItem *vex_overseer_find_annotation(readonly VexOverseer *ov,
                                                         readonly VexFile *ctxFile,
                                                         VexStr ownerName,
                                                         VexStr annotName,
                                                         readonly VexFile **outOwner,
                                                         bool *outAmbiguous);

/**
 * Looks up the resolved policy descriptor for an annotation declaration item.
 * @param ov   populated overseer state
 * @param item annotation declaration item pointer
 * @param out  output policy struct
 * @return true when a policy entry was found
 */
bool vex_overseer_get_annot_policy(readonly VexOverseer *ov,
                                   readonly VexAnnotationItem *item,
                                   VexAnnotPolicy *out);

/**
 * Checks whether a type name resolves to a declared primitive in `Primitive.vex`,
 * a loaded class or `#primitive` wrapper alias, an enum, a builtin runtime class,
 * or an in-scope generic parameter of `ctxFile`.
 * @param ov      populated overseer state
 * @param ctxFile enclosing class file for generic parameter lookup (may be nullptr)
 * @param name    type name to resolve
 * @return true when the type is known
 */
bool vex_overseer_is_known_type(readonly VexOverseer *ov, readonly VexFile *ctxFile, VexStr name);

/**
 * Checks whether a class declares a struct block or inherits one from an ancestor class.
 * @param ov  populated overseer state (may be nullptr, falls back to local hasStruct)
 * @param cls class file to inspect
 * @return true when cls or any ancestor declares a struct block
 */
bool vex_overseer_has_struct(readonly VexOverseer *ov, readonly VexFile *cls);

/**
 * Looks up a param tagged union declaration by name in ctxFile or any loaded file.
 * @param ov       populated overseer state
 * @param ctxFile  enclosing class file searched first (may be nullptr)
 * @param name     param tagged union name (e.g. Shape)
 * @param outOwner optional output receiving the declaring class file
 * @return matching VexParamDecl pointer or nullptr
 */
readonly VexParamDecl *vex_overseer_find_param_decl(readonly VexOverseer *ov,
                                                    readonly VexFile *ctxFile,
                                                    VexStr name,
                                                    readonly VexFile **outOwner);

/**
 * Looks up a variant by name inside a param tagged union declaration.
 * @param decl   param tagged union declaration
 * @param vname  variant name
 * @param outIdx optional output receiving the 0-based tag index
 * @return matching VexParamVariant pointer or nullptr
 */
readonly VexParamVariant *vex_overseer_find_param_variant(readonly VexParamDecl *decl,
                                                          VexStr vname,
                                                          bytes *outIdx);

/**
 * Resolves an unqualified variant name across param declarations in ctxFile (and imports).
 * @param ov       populated overseer state
 * @param ctxFile  enclosing class file
 * @param vname    variant name
 * @param outDecl  optional output receiving the owning VexParamDecl
 * @param outOwner optional output receiving the owning class file
 * @param outIdx   optional output receiving the 0-based tag index
 * @return matching VexParamVariant pointer or nullptr
 */
readonly VexParamVariant *vex_overseer_find_param_variant_unqualified(readonly VexOverseer *ov,
                                                                      readonly VexFile *ctxFile,
                                                                      VexStr vname,
                                                                      readonly VexParamDecl **outDecl,
                                                                      readonly VexFile **outOwner,
                                                                      bytes *outIdx);

/**
 * Returns true when every variant payload of a param tagged union fits in 8 bytes
 * so the union lowers to the zero-heap 16-byte two-register value ABI (tag, payload).
 * @param ov   populated overseer state
 * @param decl param tagged union declaration
 * @return true when register-pair ABI applies
 */
bool vex_overseer_param_fits_regpair(readonly VexOverseer *ov, readonly VexParamDecl *decl);

/**
 * Checks whether a caller in `callerPkg` may access an `internal` declaration
 * owned by `targetPkg`.
 *
 * Access is granted when `callerPkg` equals `targetPkg` or when `targetPkg` is
 * a child subpackage beneath `callerPkg` (i.e. `targetPkg` starts with
 * `callerPkg` followed by `.`). This lets a public parent package (such as
 * `vex.net`) consume `internal` native implementation classes placed in
 * `vex.net.native` while blocking unrelated packages.
 *
 * @param callerPkg package name of the referencing file
 * @param targetPkg package name of the `internal` declaration
 * @return true when `internal` access is permitted, false otherwise
 */
bool vex_overseer_internal_visible(VexStr callerPkg, VexStr targetPkg);


typedef struct VexOverseerReach {
    bool            **marked;
    bool            **scanned;
    readonly VexFile *files;
    bytes             fileCount;
    bool              changed;
} VexOverseerReach;


#endif
