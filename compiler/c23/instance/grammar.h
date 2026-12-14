#ifndef VEX_INSTANCE_GRAMMAR_H
#define VEX_INSTANCE_GRAMMAR_H

#include "base/base.h"

/**
 * Canonical token kinds produced by the lexer and consumed by all compiler stages.
 */
typedef enum TokenKind {
    TOK_EOF = 0,
    TOK_ERROR,
    TOK_DOC_COMMENT,

    TOK_DIR_PACKAGE,
    TOK_DIR_IMPORT,
    TOK_DIR_OVERRIDE,
    TOK_DIR_ANNOTATION,

    TOK_KW_CLASS,
    TOK_KW_ABSTRACT,
    TOK_KW_STRUCT,
    TOK_KW_INTERNAL,
    TOK_KW_PRIVATE,
    TOK_KW_ATOMIC,
    TOK_KW_CONSTRUCT,
    TOK_KW_DECONSTRUCT,
    TOK_KW_EXTERN,
    TOK_KW_FN,
    TOK_KW_SELF,
    TOK_KW_RETURN,
    TOK_KW_IF,
    TOK_KW_ELSE,
    TOK_KW_WHILE,
    TOK_KW_FOR,
    TOK_KW_SWITCH,
    TOK_KW_CASE,
    TOK_KW_DEFAULT,
    TOK_KW_BREAK,
    TOK_KW_CONTINUE,
    TOK_KW_TRUE,
    TOK_KW_FALSE,
    TOK_KW_NULL,

    TOK_IDENT,
    TOK_INT,
    TOK_FLOAT,
    TOK_STRING,
    TOK_CHAR,

    TOK_LBRACE,
    TOK_RBRACE,
    TOK_LPAREN,
    TOK_RPAREN,
    TOK_LBRACKET,
    TOK_RBRACKET,
    TOK_SEMI,
    TOK_COMMA,
    TOK_COLON,
    TOK_COLON_COLON,
    TOK_DOT,
    TOK_DOT_DOT,
    TOK_ELLIPSIS,
    TOK_QUESTION,

    TOK_ASSIGN,
    TOK_PLUS,
    TOK_MINUS,
    TOK_STAR,
    TOK_STAR_STAR,
    TOK_SLASH,
    TOK_PERCENT,
    TOK_CARET,
    TOK_TILDE,
    TOK_BANG,
    TOK_AMP,
    TOK_PIPE,
    TOK_SHL,
    TOK_SHR,

    TOK_EQ,
    TOK_NEQ,
    TOK_LT,
    TOK_LTE,
    TOK_GT,
    TOK_GTE,
    TOK_AND,
    TOK_OR,
    TOK_PLUS_ASSIGN,
    TOK_MINUS_ASSIGN,
    TOK_STAR_ASSIGN,
    TOK_SLASH_ASSIGN,
    TOK_PERCENT_ASSIGN,
    TOK_AMP_ASSIGN,
    TOK_PIPE_ASSIGN,
    TOK_CARET_ASSIGN,
    TOK_SHL_ASSIGN,
    TOK_SHR_ASSIGN,
    TOK_PLUS_PLUS,
    TOK_MINUS_MINUS
} TokenKind;

/**
 * Classification bitflags for vexlang grammar keywords and directives.
 */
typedef enum KeywordFlags {
    KW_FLAG_NONE      = 0u,
    KW_FLAG_DECL      = 1u << 0,
    KW_FLAG_STMT      = 1u << 1,
    KW_FLAG_MODIFIER  = 1u << 2,
    KW_FLAG_LITERAL   = 1u << 3,
    KW_FLAG_DIRECTIVE = 1u << 4
} KeywordFlags;

/**
 * Declarative row for a single vexlang keyword or directive.
 *
 * string    word  - exact source spelling (without leading '#' for directives)
 * TokenKind token - produced TokenKind
 * u32       flags - KeywordFlags bitmask
 */
typedef struct KeywordRule {
    string    word;
    TokenKind token;
    u32       flags;
} KeywordRule;

/**
 * Display name row for non-keyword, non-operator token kinds.
 *
 * TokenKind token - token kind
 * string    label - human-readable spelling
 */
typedef struct TokenLabelRule {
    TokenKind token;
    string    label;
} TokenLabelRule;

extern readonly KeywordRule    GRAMMAR_KEYWORDS[];
extern readonly bytes          GRAMMAR_KEYWORD_COUNT;

extern readonly KeywordRule    GRAMMAR_DIRECTIVES[];
extern readonly bytes          GRAMMAR_DIRECTIVE_COUNT;

extern readonly TokenLabelRule GRAMMAR_TOKEN_LABELS[];
extern readonly bytes          GRAMMAR_TOKEN_LABEL_COUNT;

/**
 * Looks up a language keyword rule by source slice.
 * @param s   identifier start
 * @param len identifier byte length
 * @return pointer to KeywordRule, or nullptr if not a keyword
 */
readonly KeywordRule *Grammar_findKeyword(string s, bytes len);

/**
 * Looks up a '#' directive rule (package, import, override) by bare name slice.
 * @param s   directive name start (after '#')
 * @param len directive name byte length
 * @return pointer to KeywordRule, or nullptr if regular annotation
 */
readonly KeywordRule *Grammar_findDirective(string s, bytes len);

/**
 * Classifies an identifier slice into its TokenKind (keyword or TOK_IDENT).
 * @param s   identifier start
 * @param len identifier byte length
 * @return keyword TokenKind or TOK_IDENT
 */
TokenKind Grammar_classifyIdent(string s, bytes len);

/**
 * Returns the keyword or special label spelling for a TokenKind, or nullptr if operator.
 * @param kind token kind
 * @return static string spelling or nullptr
 */
string Grammar_keywordOrLabelName(TokenKind kind);

#endif
