#ifndef VEX_PARSE_H
#define VEX_PARSE_H

#include "ast/ast.h"

#define VEX_MAX_PARSE_DEPTH 256u

/**
 * Recursive-descent parser cursor state.
 */
typedef struct VexParser {
    VexCompilerArena  *arena;
    readonly VexToken *tokens;
    bytes              count;
    bytes              pos;
    u32                depth;
    u32                ternaryDepth;
    u32                nextLambdaId;
    string             filename;
    bool               hadError;
} VexParser;

bool vex_parse_file(VexCompilerArena *arena, readonly VexTokenList *tokens,
                    string filename, string source, VexFile *out);
fn vex_file_dump_ast(readonly VexFile *file);


VexToken VexParser_advance(VexParser *p);
VexExpr *VexParser_allocExpr(VexParser *p, VexExprKind kind, VexToken t);
VexStmt *VexParser_allocStmt(VexParser *p, VexStmtKind kind, VexToken t);
VexStmt **VexParser_blockStmts(VexParser *p, bytes *outCount);
bool VexParser_check(readonly VexParser *p, VexTokenKind kind);
fn VexParser_error(VexParser *p, VexToken t, string msg);
VexToken VexParser_expect(VexParser *p, VexTokenKind kind, string msg);
VexExpr *VexParser_expr(VexParser *p);
bool VexParser_isAssignOp(VexTokenKind kind);
bool VexParser_isExprStart(VexTokenKind kind);
bool VexParser_match(VexParser *p, VexTokenKind kind);
VexAnnotUse VexParser_parseAnnotationUse(VexParser *p);
bool VexParser_parseGenericArgs(VexParser *p, VexStr **outArgs, bytes *outCount);
VexStr VexParser_parseParameterizedPrimType(VexParser *p, VexToken tyTok);
bool VexParser_parsePostfixBlock(VexParser *p);
VexToken VexParser_peek(readonly VexParser *p);
VexToken VexParser_peekAt(readonly VexParser *p, bytes offset);
VexStmt *VexParser_stmt(VexParser *p);
VexStr VexParser_tokStr(VexToken t);
VexExpr *VexParser_unary(VexParser *p);

#endif
