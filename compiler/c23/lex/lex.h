#ifndef VEX_LEX_H
#define VEX_LEX_H

#include "base/base.h"
#include "instance/instance.h"

typedef TokenKind VexTokenKind;

#define VEX_TOK_EOF            TOK_EOF
#define VEX_TOK_ERROR          TOK_ERROR
#define VEX_TOK_DOC_COMMENT    TOK_DOC_COMMENT
#define VEX_TOK_DIR_PACKAGE    TOK_DIR_PACKAGE
#define VEX_TOK_DIR_IMPORT     TOK_DIR_IMPORT
#define VEX_TOK_DIR_OVERRIDE   TOK_DIR_OVERRIDE
#define VEX_TOK_DIR_ANNOTATION TOK_DIR_ANNOTATION
#define VEX_TOK_KW_CLASS       TOK_KW_CLASS
#define VEX_TOK_KW_ABSTRACT    TOK_KW_ABSTRACT
#define VEX_TOK_KW_STRUCT      TOK_KW_STRUCT
#define VEX_TOK_KW_INTERNAL    TOK_KW_INTERNAL
#define VEX_TOK_KW_PRIVATE     TOK_KW_PRIVATE
#define VEX_TOK_KW_ATOMIC      TOK_KW_ATOMIC
#define VEX_TOK_KW_CONSTRUCT   TOK_KW_CONSTRUCT
#define VEX_TOK_KW_DECONSTRUCT TOK_KW_DECONSTRUCT
#define VEX_TOK_KW_EXTERN      TOK_KW_EXTERN
#define VEX_TOK_KW_FN          TOK_KW_FN
#define VEX_TOK_KW_SELF        TOK_KW_SELF
#define VEX_TOK_KW_RETURN      TOK_KW_RETURN
#define VEX_TOK_KW_IF          TOK_KW_IF
#define VEX_TOK_KW_ELSE        TOK_KW_ELSE
#define VEX_TOK_KW_WHILE       TOK_KW_WHILE
#define VEX_TOK_KW_FOR         TOK_KW_FOR
#define VEX_TOK_KW_SWITCH      TOK_KW_SWITCH
#define VEX_TOK_KW_CASE        TOK_KW_CASE
#define VEX_TOK_KW_DEFAULT     TOK_KW_DEFAULT
#define VEX_TOK_KW_BREAK       TOK_KW_BREAK
#define VEX_TOK_KW_CONTINUE    TOK_KW_CONTINUE
#define VEX_TOK_KW_TRUE        TOK_KW_TRUE
#define VEX_TOK_KW_FALSE       TOK_KW_FALSE
#define VEX_TOK_KW_NULL        TOK_KW_NULL
#define VEX_TOK_IDENT          TOK_IDENT
#define VEX_TOK_INT            TOK_INT
#define VEX_TOK_FLOAT          TOK_FLOAT
#define VEX_TOK_STRING         TOK_STRING
#define VEX_TOK_CHAR           TOK_CHAR
#define VEX_TOK_LBRACE         TOK_LBRACE
#define VEX_TOK_RBRACE         TOK_RBRACE
#define VEX_TOK_LPAREN         TOK_LPAREN
#define VEX_TOK_RPAREN         TOK_RPAREN
#define VEX_TOK_LBRACKET       TOK_LBRACKET
#define VEX_TOK_RBRACKET       TOK_RBRACKET
#define VEX_TOK_SEMI           TOK_SEMI
#define VEX_TOK_COMMA          TOK_COMMA
#define VEX_TOK_COLON          TOK_COLON
#define VEX_TOK_COLON_COLON    TOK_COLON_COLON
#define VEX_TOK_DOT            TOK_DOT
#define VEX_TOK_DOT_DOT        TOK_DOT_DOT
#define VEX_TOK_ELLIPSIS       TOK_ELLIPSIS
#define VEX_TOK_QUESTION       TOK_QUESTION
#define VEX_TOK_ASSIGN         TOK_ASSIGN
#define VEX_TOK_PLUS           TOK_PLUS
#define VEX_TOK_MINUS          TOK_MINUS
#define VEX_TOK_STAR           TOK_STAR
#define VEX_TOK_STAR_STAR      TOK_STAR_STAR
#define VEX_TOK_SLASH          TOK_SLASH
#define VEX_TOK_PERCENT        TOK_PERCENT
#define VEX_TOK_CARET          TOK_CARET
#define VEX_TOK_TILDE          TOK_TILDE
#define VEX_TOK_BANG           TOK_BANG
#define VEX_TOK_AMP            TOK_AMP
#define VEX_TOK_PIPE           TOK_PIPE
#define VEX_TOK_SHL            TOK_SHL
#define VEX_TOK_SHR            TOK_SHR
#define VEX_TOK_EQ             TOK_EQ
#define VEX_TOK_NEQ            TOK_NEQ
#define VEX_TOK_LT             TOK_LT
#define VEX_TOK_LTE            TOK_LTE
#define VEX_TOK_GT             TOK_GT
#define VEX_TOK_GTE            TOK_GTE
#define VEX_TOK_AND            TOK_AND
#define VEX_TOK_OR             TOK_OR
#define VEX_TOK_PLUS_ASSIGN    TOK_PLUS_ASSIGN
#define VEX_TOK_MINUS_ASSIGN   TOK_MINUS_ASSIGN
#define VEX_TOK_STAR_ASSIGN    TOK_STAR_ASSIGN
#define VEX_TOK_SLASH_ASSIGN   TOK_SLASH_ASSIGN
#define VEX_TOK_PERCENT_ASSIGN TOK_PERCENT_ASSIGN
#define VEX_TOK_AMP_ASSIGN     TOK_AMP_ASSIGN
#define VEX_TOK_PIPE_ASSIGN    TOK_PIPE_ASSIGN
#define VEX_TOK_CARET_ASSIGN   TOK_CARET_ASSIGN
#define VEX_TOK_SHL_ASSIGN     TOK_SHL_ASSIGN
#define VEX_TOK_SHR_ASSIGN     TOK_SHR_ASSIGN
#define VEX_TOK_PLUS_PLUS      TOK_PLUS_PLUS
#define VEX_TOK_MINUS_MINUS    TOK_MINUS_MINUS

/**
 * Single lexed token with source span.
 *
 * TokenKind kind  - token kind
 * string    start - pointer into source text
 * bytes     len   - byte length
 * u32       line  - 1-based line number
 * u32       col   - 1-based column number
 */
typedef struct VexToken {
    VexTokenKind kind;
    string       start;
    bytes        len;
    u32          line;
    u32          col;
} VexToken;

/**
 * Arena-backed dynamic array of tokens.
 *
 * VexToken *items - token array pointer
 * bytes     count - active token count
 * bytes     cap   - allocated token capacity
 */
typedef struct VexTokenList {
    VexToken *items;
    bytes     count;
    bytes     cap;
} VexTokenList;

bool vex_lex_all(VexCompilerArena *arena, string src, bytes srcLen, string filename, VexTokenList *out);
string vex_token_kind_name(VexTokenKind kind);

/**
 * Returns the C/GLSL/MSL operator spelling for a token kind, or empty string if none.
 * @param op token kind
 * @return operator spelling or ""
 */
string vex_tok_op_str(VexTokenKind op);

/**
 * Returns the underlying binary operator spelling for a compound assignment token, or nullptr.
 * @param op compound assignment token kind
 * @return binary operator spelling or nullptr
 */
string vex_tok_compound_bin_str(VexTokenKind op);

/**
 * Returns true if the token kind is '=' or a compound assignment operator.
 * @param op token kind
 * @return true when op is an assignment operator
 */
bool vex_tok_is_assign(VexTokenKind op);

#endif
