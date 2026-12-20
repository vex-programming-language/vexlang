#ifndef VEX_INSTANCE_ANNOTATION_H
#define VEX_INSTANCE_ANNOTATION_H

#include "base/base.h"

/**
 * Canonical identifiers for every built-in vexlang #annotation.
 */
typedef enum AnnotationId {
    ANNOT_UNKNOWN = 0,
    ANNOT_ABSOLUTE,
    ANNOT_BOUNDED,
    ANNOT_CLOSEABLE,
    ANNOT_COLDCODE,
    ANNOT_DISCRETE,
    ANNOT_DOCUMENT,
    ANNOT_EXPORT,
    ANNOT_FINAL,
    ANNOT_GETTER,
    ANNOT_HANDLE,
    ANNOT_HOTCODE,
    ANNOT_IMPLEMENTS,
    ANNOT_INTENTION,
    ANNOT_INTERFACE,
    ANNOT_INTRINSIC,
    ANNOT_MANIFEST,
    ANNOT_NONZERO,
    ANNOT_NOTNULL,
    ANNOT_OVERLOAD,
    ANNOT_OVERRIDE,
    ANNOT_PACKED,
    ANNOT_PLATFORM_APPLE_SILICON,
    ANNOT_PLATFORM_APPLE_X86,
    ANNOT_PLATFORM_LINUX,
    ANNOT_PLATFORM_LINUX_ARM,
    ANNOT_PLATFORM_LINUX_X86,
    ANNOT_PLATFORM_MACOS,
    ANNOT_PLATFORM_WIN_ARM,
    ANNOT_PLATFORM_WIN_X86,
    ANNOT_PLATFORM_WINDOWS,
    ANNOT_PRAGMA,
    ANNOT_PRIMITIVE,
    ANNOT_SCALAR,
    ANNOT_SEALED,
    ANNOT_SETTER
} AnnotationId;

/**
 * Bitmask of AST declaration or statement targets where an annotation is allowed.
 */
typedef enum AnnotationTarget {
    ANNOT_TARGET_NONE     = 0u,
    ANNOT_TARGET_CLASS    = 1u << 0,
    ANNOT_TARGET_STRUCT   = 1u << 1,
    ANNOT_TARGET_FIELD    = 1u << 2,
    ANNOT_TARGET_FN_FIELD = 1u << 3,
    ANNOT_TARGET_METHOD   = 1u << 4,
    ANNOT_TARGET_CTOR     = 1u << 5,
    ANNOT_TARGET_PARAM    = 1u << 6,
    ANNOT_TARGET_VAR      = 1u << 7,
    ANNOT_TARGET_TYPE     = 1u << 8,
    ANNOT_TARGET_STMT     = 1u << 9,
    ANNOT_TARGET_FILE     = 1u << 10,
    ANNOT_TARGET_ANY      = 0x7FFu
} AnnotationTarget;

/**
 * Bitmask describing which compiler phases interpret an annotation.
 */
typedef enum AnnotationRole {
    ANNOT_ROLE_NONE   = 0u,
    ANNOT_ROLE_META   = 1u << 0,
    ANNOT_ROLE_PARSE  = 1u << 1,
    ANNOT_ROLE_CHECK  = 1u << 2,
    ANNOT_ROLE_DOCTOR = 1u << 3,
    ANNOT_ROLE_EMIT   = 1u << 4,
    ANNOT_ROLE_GPU    = 1u << 5
} AnnotationRole;

/**
 * Declarative rule row for a single vexlang #annotation.
 *
 * string       name           - bare annotation name without leading '#'
 * string       prefixed       - source spelling with leading '#'
 * AnnotationId id             - canonical AnnotationId enum value
 * u32          allowedTargets - AnnotationTarget bitmask
 * u8           minArgs        - minimum argument count
 * u8           maxArgs        - maximum argument count (255 = variadic)
 * u32          roles          - AnnotationRole bitmask
 */
typedef struct AnnotationRule {
    string       name;
    string       prefixed;
    AnnotationId id;
    u32          allowedTargets;
    u8           minArgs;
    u8           maxArgs;
    u32          roles;
} AnnotationRule;

extern readonly AnnotationRule ANNOTATION_TABLE[];
extern readonly bytes          ANNOTATION_TABLE_COUNT;

/**
 * Looks up an annotation rule by bare or '#'-prefixed name.
 * @param name annotation name slice (e.g. "hotcode" or "#hotcode")
 * @return pointer to AnnotationRule, or nullptr if user-defined or unknown
 */
readonly AnnotationRule *Annotation_find(VexStr name);

/**
 * Resolves an annotation name slice to its canonical AnnotationId.
 * @param name annotation name slice (bare or '#'-prefixed)
 * @return AnnotationId or ANNOT_UNKNOWN
 */
AnnotationId Annotation_findId(VexStr name);

/**
 * Looks up an AnnotationRule by canonical AnnotationId.
 * @param id canonical AnnotationId
 * @return pointer to AnnotationRule, or nullptr if ANNOT_UNKNOWN
 */
readonly AnnotationRule *Annotation_byId(AnnotationId id);

/**
 * Checks whether a built-in annotation is permitted on a given AST target.
 * User-defined annotations (ANNOT_UNKNOWN) return true so custom annotations stay open.
 * @param id     canonical AnnotationId
 * @param target single AnnotationTarget bit
 * @return true when permitted
 */
bool Annotation_allowsTarget(AnnotationId id, u32 target);

/**
 * Checks whether an annotation name matches a specific canonical AnnotationId.
 * @param name annotation name slice (bare or '#'-prefixed)
 * @param id   expected AnnotationId
 * @return true when name resolves to id
 */
bool Annotation_is(VexStr name, AnnotationId id);

/**
 * Canonical compilation target OS/architecture identifiers for #platform_* gating.
 */
typedef enum VexTarget {
    VEX_TARGET_HOST = 0,
    VEX_TARGET_APPLE_SILICON,
    VEX_TARGET_APPLE_X86,
    VEX_TARGET_LINUX_ARM,
    VEX_TARGET_LINUX_X86,
    VEX_TARGET_WIN_ARM,
    VEX_TARGET_WIN_X86
} VexTarget;

/**
 * Returns the host machine's canonical VexTarget.
 * @return host VexTarget
 */
VexTarget Annotation_hostTarget(void);

/**
 * Returns the currently active compilation VexTarget (host if not overridden).
 * @return active VexTarget
 */
VexTarget Annotation_getTarget(void);

/**
 * Overrides the active compilation VexTarget (pass VEX_TARGET_HOST to reset).
 * @param target target OS/arch
 */
fn Annotation_setTarget(VexTarget target);

/**
 * Parses a CLI --target string (e.g. "macos-arm64", "linux-x86_64", "windows-x86_64").
 * @param spec   target triple/slug string
 * @param outVal receives parsed VexTarget on success
 * @return true when spec is recognized
 */
bool Annotation_parseTarget(string spec, VexTarget *outVal);

/**
 * Returns true when id is one of the 9 built-in #platform_* annotations.
 * @param id canonical AnnotationId
 * @return true when id is a platform gate annotation
 */
bool Annotation_isPlatformAnnot(AnnotationId id);

/**
 * Returns true when a #platform_* annotation matches the active compilation target.
 * @param id canonical AnnotationId
 * @return true when active target matches id
 */
bool Annotation_matchesActiveTarget(AnnotationId id);

#endif
