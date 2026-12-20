#include "instance.h"

readonly KeywordRule GRAMMAR_KEYWORDS[] = {
    { "class",       TOK_KW_CLASS,       KW_FLAG_DECL     },
    { "abstract",    TOK_KW_ABSTRACT,    KW_FLAG_MODIFIER },
    { "struct",      TOK_KW_STRUCT,      KW_FLAG_DECL     },
    { "internal",    TOK_KW_INTERNAL,    KW_FLAG_MODIFIER },
    { "private",     TOK_KW_PRIVATE,     KW_FLAG_MODIFIER },
    { "construct",   TOK_KW_CONSTRUCT,   KW_FLAG_DECL     },
    { "fn",          TOK_KW_FN,          KW_FLAG_DECL     },
    { "self",        TOK_KW_SELF,        KW_FLAG_LITERAL  },
    { "return",      TOK_KW_RETURN,      KW_FLAG_STMT     },
    { "if",          TOK_KW_IF,          KW_FLAG_STMT     },
    { "else",        TOK_KW_ELSE,        KW_FLAG_STMT     },
    { "while",       TOK_KW_WHILE,       KW_FLAG_STMT     },
    { "for",         TOK_KW_FOR,         KW_FLAG_STMT     },
    { "switch",      TOK_KW_SWITCH,      KW_FLAG_STMT     },
    { "case",        TOK_KW_CASE,        KW_FLAG_STMT     },
    { "break",       TOK_KW_BREAK,       KW_FLAG_STMT     },
    { "continue",    TOK_KW_CONTINUE,    KW_FLAG_STMT     }
};

readonly bytes GRAMMAR_KEYWORD_COUNT = sizeof(GRAMMAR_KEYWORDS) / sizeof(GRAMMAR_KEYWORDS[0]);

readonly KeywordRule GRAMMAR_DIRECTIVES[] = {
    { "package",  TOK_DIR_PACKAGE,  KW_FLAG_DIRECTIVE },
    { "import",   TOK_DIR_IMPORT,   KW_FLAG_DIRECTIVE },
    { "override", TOK_DIR_OVERRIDE, KW_FLAG_DIRECTIVE }
};

readonly bytes GRAMMAR_DIRECTIVE_COUNT = sizeof(GRAMMAR_DIRECTIVES) / sizeof(GRAMMAR_DIRECTIVES[0]);

readonly TokenLabelRule GRAMMAR_TOKEN_LABELS[] = {
    { TOK_EOF,            "EOF"         },
    { TOK_ERROR,          "ERROR"       },
    { TOK_DOC_COMMENT,    "DOC_COMMENT" },
    { TOK_DIR_PACKAGE,    "#package"    },
    { TOK_DIR_IMPORT,     "#import"     },
    { TOK_DIR_OVERRIDE,   "#override"   },
    { TOK_DIR_ANNOTATION, "#annotation" },
    { TOK_IDENT,          "IDENT"       },
    { TOK_INT,            "INT"         },
    { TOK_FLOAT,          "FLOAT"       },
    { TOK_STRING,         "STRING"      },
    { TOK_CHAR,           "CHAR"        }
};

readonly bytes GRAMMAR_TOKEN_LABEL_COUNT = sizeof(GRAMMAR_TOKEN_LABELS) / sizeof(GRAMMAR_TOKEN_LABELS[0]);

readonly AnnotationRule ANNOTATION_TABLE[] = {
    {
        "absolute",
        "#absolute",
        ANNOT_ABSOLUTE,
        ANNOT_TARGET_FIELD | ANNOT_TARGET_PARAM | ANNOT_TARGET_VAR | ANNOT_TARGET_METHOD,
        0u,
        0u,
        ANNOT_ROLE_PARSE | ANNOT_ROLE_CHECK | ANNOT_ROLE_DOCTOR | ANNOT_ROLE_EMIT
    },
    {
        "bounded",
        "#bounded",
        ANNOT_BOUNDED,
        ANNOT_TARGET_PARAM,
        0u,
        0u,
        ANNOT_ROLE_PARSE | ANNOT_ROLE_CHECK | ANNOT_ROLE_DOCTOR
    },
    {
        "closeable",
        "#closeable",
        ANNOT_CLOSEABLE,
        ANNOT_TARGET_CLASS,
        0u,
        0u,
        ANNOT_ROLE_PARSE | ANNOT_ROLE_CHECK | ANNOT_ROLE_DOCTOR
    },
    {
        "coldcode",
        "#coldcode",
        ANNOT_COLDCODE,
        ANNOT_TARGET_CLASS | ANNOT_TARGET_METHOD | ANNOT_TARGET_CTOR,
        0u,
        0u,
        ANNOT_ROLE_PARSE | ANNOT_ROLE_CHECK | ANNOT_ROLE_DOCTOR | ANNOT_ROLE_EMIT
    },
    {
        "discrete",
        "#discrete",
        ANNOT_DISCRETE,
        ANNOT_TARGET_CLASS | ANNOT_TARGET_METHOD | ANNOT_TARGET_CTOR | ANNOT_TARGET_FN_FIELD,
        0u,
        3u,
        ANNOT_ROLE_PARSE | ANNOT_ROLE_CHECK | ANNOT_ROLE_EMIT | ANNOT_ROLE_GPU
    },
    {
        "document",
        "#document",
        ANNOT_DOCUMENT,
        ANNOT_TARGET_CLASS | ANNOT_TARGET_FILE,
        0u,
        0u,
        ANNOT_ROLE_META | ANNOT_ROLE_PARSE
    },
    {
        "export",
        "#export",
        ANNOT_EXPORT,
        ANNOT_TARGET_METHOD,
        0u,
        0u,
        ANNOT_ROLE_PARSE | ANNOT_ROLE_CHECK | ANNOT_ROLE_EMIT
    },
    {
        "final",
        "#final",
        ANNOT_FINAL,
        ANNOT_TARGET_CLASS | ANNOT_TARGET_FIELD | ANNOT_TARGET_FN_FIELD | ANNOT_TARGET_METHOD | ANNOT_TARGET_PARAM | ANNOT_TARGET_VAR,
        0u,
        0u,
        ANNOT_ROLE_PARSE | ANNOT_ROLE_CHECK | ANNOT_ROLE_DOCTOR | ANNOT_ROLE_EMIT
    },
    {
        "getter",
        "#getter",
        ANNOT_GETTER,
        ANNOT_TARGET_METHOD,
        0u,
        0u,
        ANNOT_ROLE_PARSE | ANNOT_ROLE_CHECK
    },
    {
        "handle",
        "#handle",
        ANNOT_HANDLE,
        ANNOT_TARGET_TYPE | ANNOT_TARGET_PARAM | ANNOT_TARGET_VAR,
        0u,
        0u,
        ANNOT_ROLE_PARSE | ANNOT_ROLE_CHECK | ANNOT_ROLE_DOCTOR | ANNOT_ROLE_EMIT
    },
    {
        "hotcode",
        "#hotcode",
        ANNOT_HOTCODE,
        ANNOT_TARGET_CLASS | ANNOT_TARGET_METHOD | ANNOT_TARGET_CTOR,
        0u,
        0u,
        ANNOT_ROLE_PARSE | ANNOT_ROLE_CHECK | ANNOT_ROLE_DOCTOR | ANNOT_ROLE_EMIT
    },
    {
        "implements",
        "#implements",
        ANNOT_IMPLEMENTS,
        ANNOT_TARGET_CLASS,
        0u,
        0u,
        ANNOT_ROLE_PARSE | ANNOT_ROLE_CHECK | ANNOT_ROLE_EMIT
    },
    {
        "intention",
        "#intention",
        ANNOT_INTENTION,
        ANNOT_TARGET_ANY,
        0u,
        255u,
        ANNOT_ROLE_META | ANNOT_ROLE_PARSE
    },
    {
        "interface",
        "#interface",
        ANNOT_INTERFACE,
        ANNOT_TARGET_METHOD,
        0u,
        0u,
        ANNOT_ROLE_PARSE | ANNOT_ROLE_CHECK | ANNOT_ROLE_EMIT
    },
    {
        "intrinsic",
        "#intrinsic",
        ANNOT_INTRINSIC,
        ANNOT_TARGET_METHOD | ANNOT_TARGET_CTOR,
        0u,
        1u,
        ANNOT_ROLE_PARSE | ANNOT_ROLE_CHECK | ANNOT_ROLE_EMIT
    },
    {
        "manifest",
        "#manifest",
        ANNOT_MANIFEST,
        ANNOT_TARGET_FILE,
        0u,
        0u,
        ANNOT_ROLE_META | ANNOT_ROLE_PARSE
    },
    {
        "nonzero",
        "#nonzero",
        ANNOT_NONZERO,
        ANNOT_TARGET_FIELD | ANNOT_TARGET_PARAM | ANNOT_TARGET_VAR | ANNOT_TARGET_METHOD,
        0u,
        0u,
        ANNOT_ROLE_PARSE | ANNOT_ROLE_CHECK | ANNOT_ROLE_DOCTOR | ANNOT_ROLE_EMIT
    },
    {
        "notnull",
        "#notnull",
        ANNOT_NOTNULL,
        ANNOT_TARGET_FIELD | ANNOT_TARGET_FN_FIELD | ANNOT_TARGET_PARAM | ANNOT_TARGET_VAR | ANNOT_TARGET_TYPE | ANNOT_TARGET_METHOD,
        0u,
        0u,
        ANNOT_ROLE_PARSE | ANNOT_ROLE_CHECK | ANNOT_ROLE_DOCTOR | ANNOT_ROLE_EMIT
    },
    {
        "overload",
        "#overload",
        ANNOT_OVERLOAD,
        ANNOT_TARGET_METHOD,
        0u,
        0u,
        ANNOT_ROLE_PARSE | ANNOT_ROLE_CHECK
    },
    {
        "override",
        "#override",
        ANNOT_OVERRIDE,
        ANNOT_TARGET_METHOD,
        0u,
        0u,
        ANNOT_ROLE_PARSE | ANNOT_ROLE_CHECK
    },
    {
        "packed",
        "#packed",
        ANNOT_PACKED,
        ANNOT_TARGET_CLASS | ANNOT_TARGET_STRUCT,
        0u,
        0u,
        ANNOT_ROLE_PARSE | ANNOT_ROLE_CHECK | ANNOT_ROLE_EMIT
    },
    {
        "platform_apple_silicon",
        "#platform_apple_silicon",
        ANNOT_PLATFORM_APPLE_SILICON,
        ANNOT_TARGET_CLASS | ANNOT_TARGET_FIELD | ANNOT_TARGET_METHOD | ANNOT_TARGET_CTOR | ANNOT_TARGET_STMT,
        0u,
        0u,
        ANNOT_ROLE_PARSE
    },
    {
        "platform_apple_x86",
        "#platform_apple_x86",
        ANNOT_PLATFORM_APPLE_X86,
        ANNOT_TARGET_CLASS | ANNOT_TARGET_FIELD | ANNOT_TARGET_METHOD | ANNOT_TARGET_CTOR | ANNOT_TARGET_STMT,
        0u,
        0u,
        ANNOT_ROLE_PARSE
    },
    {
        "platform_linux",
        "#platform_linux",
        ANNOT_PLATFORM_LINUX,
        ANNOT_TARGET_CLASS | ANNOT_TARGET_FIELD | ANNOT_TARGET_METHOD | ANNOT_TARGET_CTOR | ANNOT_TARGET_STMT,
        0u,
        0u,
        ANNOT_ROLE_PARSE
    },
    {
        "platform_linux_arm",
        "#platform_linux_arm",
        ANNOT_PLATFORM_LINUX_ARM,
        ANNOT_TARGET_CLASS | ANNOT_TARGET_FIELD | ANNOT_TARGET_METHOD | ANNOT_TARGET_CTOR | ANNOT_TARGET_STMT,
        0u,
        0u,
        ANNOT_ROLE_PARSE
    },
    {
        "platform_linux_x86",
        "#platform_linux_x86",
        ANNOT_PLATFORM_LINUX_X86,
        ANNOT_TARGET_CLASS | ANNOT_TARGET_FIELD | ANNOT_TARGET_METHOD | ANNOT_TARGET_CTOR | ANNOT_TARGET_STMT,
        0u,
        0u,
        ANNOT_ROLE_PARSE
    },
    {
        "platform_macos",
        "#platform_macos",
        ANNOT_PLATFORM_MACOS,
        ANNOT_TARGET_CLASS | ANNOT_TARGET_FIELD | ANNOT_TARGET_METHOD | ANNOT_TARGET_CTOR | ANNOT_TARGET_STMT,
        0u,
        0u,
        ANNOT_ROLE_PARSE
    },
    {
        "platform_win_arm",
        "#platform_win_arm",
        ANNOT_PLATFORM_WIN_ARM,
        ANNOT_TARGET_CLASS | ANNOT_TARGET_FIELD | ANNOT_TARGET_METHOD | ANNOT_TARGET_CTOR | ANNOT_TARGET_STMT,
        0u,
        0u,
        ANNOT_ROLE_PARSE
    },
    {
        "platform_win_x86",
        "#platform_win_x86",
        ANNOT_PLATFORM_WIN_X86,
        ANNOT_TARGET_CLASS | ANNOT_TARGET_FIELD | ANNOT_TARGET_METHOD | ANNOT_TARGET_CTOR | ANNOT_TARGET_STMT,
        0u,
        0u,
        ANNOT_ROLE_PARSE
    },
    {
        "platform_windows",
        "#platform_windows",
        ANNOT_PLATFORM_WINDOWS,
        ANNOT_TARGET_CLASS | ANNOT_TARGET_FIELD | ANNOT_TARGET_METHOD | ANNOT_TARGET_CTOR | ANNOT_TARGET_STMT,
        0u,
        0u,
        ANNOT_ROLE_PARSE
    },
    {
        "pragma",
        "#pragma",
        ANNOT_PRAGMA,
        ANNOT_TARGET_ANY,
        0u,
        255u,
        ANNOT_ROLE_META | ANNOT_ROLE_PARSE
    },
    {
        "primitive",
        "#primitive",
        ANNOT_PRIMITIVE,
        ANNOT_TARGET_CLASS | ANNOT_TARGET_METHOD | ANNOT_TARGET_TYPE | ANNOT_TARGET_FIELD | ANNOT_TARGET_VAR,
        0u,
        0u,
        ANNOT_ROLE_PARSE | ANNOT_ROLE_CHECK
    },
    {
        "scalar",
        "#scalar",
        ANNOT_SCALAR,
        ANNOT_TARGET_CLASS | ANNOT_TARGET_TYPE,
        0u,
        0u,
        ANNOT_ROLE_PARSE | ANNOT_ROLE_CHECK | ANNOT_ROLE_EMIT | ANNOT_ROLE_GPU
    },
    {
        "sealed",
        "#sealed",
        ANNOT_SEALED,
        ANNOT_TARGET_CLASS | ANNOT_TARGET_METHOD,
        0u,
        0u,
        ANNOT_ROLE_PARSE | ANNOT_ROLE_CHECK
    },
    {
        "setter",
        "#setter",
        ANNOT_SETTER,
        ANNOT_TARGET_METHOD,
        0u,
        0u,
        ANNOT_ROLE_PARSE | ANNOT_ROLE_CHECK
    }
};

readonly bytes ANNOTATION_TABLE_COUNT = sizeof(ANNOTATION_TABLE) / sizeof(ANNOTATION_TABLE[0]);

readonly OperatorRule OPERATOR_TABLE[] = {
    { "...", TOK_ELLIPSIS,       TOK_EOF,     3u, 0u,  OP_FLAG_PUNCT },
    { "<<=", TOK_SHL_ASSIGN,     TOK_SHL,     3u, 1u,  OP_FLAG_ASSIGN | OP_FLAG_COMPOUND | OP_FLAG_BITWISE | OP_FLAG_EMIT_C },
    { ">>=", TOK_SHR_ASSIGN,     TOK_SHR,     3u, 1u,  OP_FLAG_ASSIGN | OP_FLAG_COMPOUND | OP_FLAG_BITWISE | OP_FLAG_EMIT_C },

    { "..",  TOK_DOT_DOT,        TOK_EOF,     2u, 0u,  OP_FLAG_PUNCT },
    { "**",  TOK_STAR_STAR,      TOK_EOF,     2u, 13u, OP_FLAG_BINARY | OP_FLAG_ARITH },
    { "::",  TOK_COLON_COLON,    TOK_EOF,     2u, 0u,  OP_FLAG_PUNCT },
    { "++",  TOK_PLUS_PLUS,      TOK_EOF,     2u, 0u,  OP_FLAG_UNARY | OP_FLAG_EMIT_C },
    { "--",  TOK_MINUS_MINUS,    TOK_EOF,     2u, 0u,  OP_FLAG_UNARY | OP_FLAG_EMIT_C },
    { "==",  TOK_EQ,             TOK_EOF,     2u, 8u,  OP_FLAG_BINARY | OP_FLAG_COMPARE | OP_FLAG_EMIT_C },
    { "!=",  TOK_NEQ,            TOK_EOF,     2u, 8u,  OP_FLAG_BINARY | OP_FLAG_COMPARE | OP_FLAG_EMIT_C },
    { "<=",  TOK_LTE,            TOK_EOF,     2u, 9u,  OP_FLAG_BINARY | OP_FLAG_COMPARE | OP_FLAG_EMIT_C },
    { ">=",  TOK_GTE,            TOK_EOF,     2u, 9u,  OP_FLAG_BINARY | OP_FLAG_COMPARE | OP_FLAG_EMIT_C },
    { "<<",  TOK_SHL,            TOK_EOF,     2u, 10u, OP_FLAG_BINARY | OP_FLAG_BITWISE | OP_FLAG_EMIT_C },
    { ">>",  TOK_SHR,            TOK_EOF,     2u, 10u, OP_FLAG_BINARY | OP_FLAG_BITWISE | OP_FLAG_EMIT_C },
    { "&&",  TOK_AND,            TOK_EOF,     2u, 4u,  OP_FLAG_BINARY | OP_FLAG_LOGICAL | OP_FLAG_EMIT_C },
    { "||",  TOK_OR,             TOK_EOF,     2u, 3u,  OP_FLAG_BINARY | OP_FLAG_LOGICAL | OP_FLAG_EMIT_C },
    { "+=",  TOK_PLUS_ASSIGN,    TOK_PLUS,    2u, 1u,  OP_FLAG_ASSIGN | OP_FLAG_COMPOUND | OP_FLAG_ARITH | OP_FLAG_EMIT_C },
    { "-=",  TOK_MINUS_ASSIGN,   TOK_MINUS,   2u, 1u,  OP_FLAG_ASSIGN | OP_FLAG_COMPOUND | OP_FLAG_ARITH | OP_FLAG_EMIT_C },
    { "*=",  TOK_STAR_ASSIGN,    TOK_STAR,    2u, 1u,  OP_FLAG_ASSIGN | OP_FLAG_COMPOUND | OP_FLAG_ARITH | OP_FLAG_EMIT_C },
    { "/=",  TOK_SLASH_ASSIGN,   TOK_SLASH,   2u, 1u,  OP_FLAG_ASSIGN | OP_FLAG_COMPOUND | OP_FLAG_ARITH | OP_FLAG_EMIT_C },
    { "%=",  TOK_PERCENT_ASSIGN, TOK_PERCENT, 2u, 1u,  OP_FLAG_ASSIGN | OP_FLAG_COMPOUND | OP_FLAG_ARITH | OP_FLAG_EMIT_C },
    { "&=",  TOK_AMP_ASSIGN,     TOK_AMP,     2u, 1u,  OP_FLAG_ASSIGN | OP_FLAG_COMPOUND | OP_FLAG_BITWISE | OP_FLAG_EMIT_C },
    { "|=",  TOK_PIPE_ASSIGN,    TOK_PIPE,    2u, 1u,  OP_FLAG_ASSIGN | OP_FLAG_COMPOUND | OP_FLAG_BITWISE | OP_FLAG_EMIT_C },
    { "^=",  TOK_CARET_ASSIGN,   TOK_CARET,   2u, 1u,  OP_FLAG_ASSIGN | OP_FLAG_COMPOUND | OP_FLAG_BITWISE | OP_FLAG_EMIT_C },

    { "{",   TOK_LBRACE,         TOK_EOF,     1u, 0u,  OP_FLAG_PUNCT },
    { "}",   TOK_RBRACE,         TOK_EOF,     1u, 0u,  OP_FLAG_PUNCT },
    { "(",   TOK_LPAREN,         TOK_EOF,     1u, 0u,  OP_FLAG_PUNCT },
    { ")",   TOK_RPAREN,         TOK_EOF,     1u, 0u,  OP_FLAG_PUNCT },
    { "[",   TOK_LBRACKET,       TOK_EOF,     1u, 0u,  OP_FLAG_PUNCT },
    { "]",   TOK_RBRACKET,       TOK_EOF,     1u, 0u,  OP_FLAG_PUNCT },
    { ";",   TOK_SEMI,           TOK_EOF,     1u, 0u,  OP_FLAG_PUNCT },
    { ",",   TOK_COMMA,          TOK_EOF,     1u, 0u,  OP_FLAG_PUNCT },
    { ":",   TOK_COLON,          TOK_EOF,     1u, 0u,  OP_FLAG_PUNCT },
    { ".",   TOK_DOT,            TOK_EOF,     1u, 0u,  OP_FLAG_PUNCT },
    { "?",   TOK_QUESTION,       TOK_EOF,     1u, 2u,  OP_FLAG_PUNCT },
    { "=",   TOK_ASSIGN,         TOK_EOF,     1u, 1u,  OP_FLAG_ASSIGN | OP_FLAG_EMIT_C },
    { "+",   TOK_PLUS,           TOK_EOF,     1u, 11u, OP_FLAG_UNARY | OP_FLAG_BINARY | OP_FLAG_ARITH | OP_FLAG_EMIT_C },
    { "-",   TOK_MINUS,          TOK_EOF,     1u, 11u, OP_FLAG_UNARY | OP_FLAG_BINARY | OP_FLAG_ARITH | OP_FLAG_EMIT_C },
    { "*",   TOK_STAR,           TOK_EOF,     1u, 12u, OP_FLAG_BINARY | OP_FLAG_ARITH | OP_FLAG_EMIT_C },
    { "/",   TOK_SLASH,          TOK_EOF,     1u, 12u, OP_FLAG_BINARY | OP_FLAG_ARITH | OP_FLAG_EMIT_C },
    { "%",   TOK_PERCENT,        TOK_EOF,     1u, 12u, OP_FLAG_BINARY | OP_FLAG_ARITH | OP_FLAG_EMIT_C },
    { "^",   TOK_CARET,          TOK_EOF,     1u, 6u,  OP_FLAG_BINARY | OP_FLAG_BITWISE | OP_FLAG_EMIT_C },
    { "~",   TOK_TILDE,          TOK_EOF,     1u, 0u,  OP_FLAG_UNARY | OP_FLAG_BITWISE | OP_FLAG_EMIT_C },
    { "!",   TOK_BANG,           TOK_EOF,     1u, 0u,  OP_FLAG_UNARY | OP_FLAG_LOGICAL | OP_FLAG_EMIT_C },
    { "&",   TOK_AMP,            TOK_EOF,     1u, 7u,  OP_FLAG_BINARY | OP_FLAG_BITWISE | OP_FLAG_EMIT_C },
    { "|",   TOK_PIPE,           TOK_EOF,     1u, 5u,  OP_FLAG_BINARY | OP_FLAG_BITWISE | OP_FLAG_EMIT_C },
    { "<",   TOK_LT,             TOK_EOF,     1u, 9u,  OP_FLAG_BINARY | OP_FLAG_COMPARE | OP_FLAG_EMIT_C },
    { ">",   TOK_GT,             TOK_EOF,     1u, 9u,  OP_FLAG_BINARY | OP_FLAG_COMPARE | OP_FLAG_EMIT_C }
};

readonly bytes OPERATOR_TABLE_COUNT = sizeof(OPERATOR_TABLE) / sizeof(OPERATOR_TABLE[0]);

readonly PrimitiveRule PRIMITIVE_TABLE[] = {
    { "i8",     "i8",     "i8",          "char",               "int",    VEX_PRIM_RESERVED | VEX_PRIM_INT | VEX_PRIM_NON_NULLABLE,                       8u,   1u,  1u,  -128LL,                 127LL },
    { "i16",    "i16",    "i16",         "short",              "int",    VEX_PRIM_RESERVED | VEX_PRIM_INT | VEX_PRIM_NON_NULLABLE,                       16u,  2u,  2u,  -32768LL,               32767LL },
    { "i32",    "i32",    "i32",         "int",                "int",    VEX_PRIM_RESERVED | VEX_PRIM_INT | VEX_PRIM_NON_NULLABLE,                       32u,  4u,  4u,  -2147483648LL,          2147483647LL },
    { "i64",    "i64",    "i64",         "long",               "int",    VEX_PRIM_RESERVED | VEX_PRIM_INT | VEX_PRIM_NON_NULLABLE,                       64u,  8u,  8u,  INT64_MIN,              INT64_MAX },
    { "i128",   "i128",   "i128",        "long",               "int",    VEX_PRIM_RESERVED | VEX_PRIM_INT | VEX_PRIM_NON_NULLABLE,                       128u, 16u, 16u, INT64_MIN,              INT64_MAX },
    { "u8",     "u8",     "u8",          "uchar",              "uint",   VEX_PRIM_RESERVED | VEX_PRIM_INT | VEX_PRIM_UNSIGNED | VEX_PRIM_NON_NULLABLE,   8u,   1u,  1u,  0LL,                    255LL },
    { "u16",    "u16",    "u16",         "ushort",             "uint",   VEX_PRIM_RESERVED | VEX_PRIM_INT | VEX_PRIM_UNSIGNED | VEX_PRIM_NON_NULLABLE,   16u,  2u,  2u,  0LL,                    65535LL },
    { "u32",    "u32",    "u32",         "uint",               "uint",   VEX_PRIM_RESERVED | VEX_PRIM_INT | VEX_PRIM_UNSIGNED | VEX_PRIM_NON_NULLABLE,   32u,  4u,  4u,  0LL,                    4294967295LL },
    { "u64",    "u64",    "u64",         "ulong",              "uint",   VEX_PRIM_RESERVED | VEX_PRIM_INT | VEX_PRIM_UNSIGNED | VEX_PRIM_NON_NULLABLE,   64u,  8u,  8u,  0LL,                    INT64_MAX },
    { "u128",   "u128",   "u128",        "ulong",              "uint",   VEX_PRIM_RESERVED | VEX_PRIM_INT | VEX_PRIM_UNSIGNED | VEX_PRIM_NON_NULLABLE,   128u, 16u, 16u, 0LL,                    INT64_MAX },
    { "bytes",  "u64",    "bytes",       "ulong",              "uint",   VEX_PRIM_RESERVED | VEX_PRIM_INT | VEX_PRIM_UNSIGNED | VEX_PRIM_NON_NULLABLE,   64u,  8u,  8u,  0LL,                    INT64_MAX },
    { "rgba8",  "rgba8",  "u32",         "uint",               "uint",   VEX_PRIM_RESERVED | VEX_PRIM_COLOR | VEX_PRIM_NON_NULLABLE,                     32u,  4u,  4u,  0LL,                    4294967295LL },
    { "color",  "color",  "VexColor",    "float4",             "vec4",   VEX_PRIM_RESERVED | VEX_PRIM_COLOR | VEX_PRIM_NON_NULLABLE,                     0u,   16u, 16u, 0LL,                    0LL },
    { "bit1",   "bit1",   "bit1",        "uchar",              "uint",   VEX_PRIM_RESERVED | VEX_PRIM_BITS | VEX_PRIM_NON_NULLABLE,                      1u,   1u,  1u,  0LL,                    1LL },
    { "bit2",   "bit2",   "bit2",        "uchar",              "uint",   VEX_PRIM_RESERVED | VEX_PRIM_BITS | VEX_PRIM_NON_NULLABLE,                      2u,   1u,  1u,  0LL,                    3LL },
    { "bit4",   "bit4",   "bit4",        "uchar",              "uint",   VEX_PRIM_RESERVED | VEX_PRIM_BITS | VEX_PRIM_NON_NULLABLE,                      4u,   1u,  1u,  0LL,                    15LL },
    { "bit8",   "bit8",   "bit8",        "uchar",              "uint",   VEX_PRIM_RESERVED | VEX_PRIM_BITS | VEX_PRIM_NON_NULLABLE,                      8u,   1u,  1u,  0LL,                    255LL },
    { "bit16",  "bit16",  "bit16",       "ushort",             "uint",   VEX_PRIM_RESERVED | VEX_PRIM_BITS | VEX_PRIM_NON_NULLABLE,                      16u,  2u,  2u,  0LL,                    65535LL },
    { "bit32",  "bit32",  "bit32",       "uint",               "uint",   VEX_PRIM_RESERVED | VEX_PRIM_BITS | VEX_PRIM_NON_NULLABLE,                      32u,  4u,  4u,  0LL,                    4294967295LL },
    { "bit64",  "bit64",  "bit64",       "ulong",              "uint64_t", VEX_PRIM_RESERVED | VEX_PRIM_BITS | VEX_PRIM_NON_NULLABLE,                    64u,  8u,  8u,  0LL,                    INT64_MAX },
    { "b16",    "b16",    "b16",         "bfloat",             "float",  VEX_PRIM_RESERVED | VEX_PRIM_FLOAT | VEX_PRIM_NON_NULLABLE,                     0u,   2u,  2u,  0LL,                    0LL },
    { "f16",    "f16",    "f16",         "half",               "float",  VEX_PRIM_RESERVED | VEX_PRIM_FLOAT | VEX_PRIM_NON_NULLABLE,                     0u,   2u,  2u,  0LL,                    0LL },
    { "f32",    "f32",    "f32",         "float",              "float",  VEX_PRIM_RESERVED | VEX_PRIM_FLOAT | VEX_PRIM_NON_NULLABLE,                     0u,   4u,  4u,  0LL,                    0LL },
    { "f64",    "f64",    "f64",         "float",              "double", VEX_PRIM_RESERVED | VEX_PRIM_FLOAT | VEX_PRIM_NON_NULLABLE,                     0u,   8u,  8u,  0LL,                    0LL },
    { "fix64",  "fix64",  "fix64",       "long",               "int64_t", VEX_PRIM_RESERVED | VEX_PRIM_FIXED | VEX_PRIM_NON_NULLABLE,                    64u,  8u,  8u,  INT64_MIN,              INT64_MAX },
    { "fix128", "fix128", "fix128",      "long2",              "i64vec2", VEX_PRIM_RESERVED | VEX_PRIM_FIXED | VEX_PRIM_NON_NULLABLE,                    128u, 16u, 16u, INT64_MIN,              INT64_MAX },
    { "bool",   "bool",   "bool",        "bool",               "bool",   VEX_PRIM_RESERVED | VEX_PRIM_NON_NULLABLE,                                      0u,   1u,  1u,  0LL,                    1LL },
    { "utf8",   "utf8",   "utf8",        "uchar",              "uint",   VEX_PRIM_RESERVED | VEX_PRIM_NON_NULLABLE,                                      8u,   1u,  1u,  0LL,                    255LL },
    { "string", "string", "VexString",   "device const char*", "uint",   VEX_PRIM_RESERVED,                                                              0u,   16u, 8u,  0LL,                    0LL },
    { "any",    "any",    "any",         "device void*",       "uint",   VEX_PRIM_RESERVED,                                                              0u,   8u,  8u,  0LL,                    0LL },
    { "void",   "void",   "void",        "void",               "void",   VEX_PRIM_RESERVED,                                                              0u,   0u,  1u,  0LL,                    0LL },
    { "fn",     "fn",     "fn",          "void",               "void",   VEX_PRIM_RESERVED,                                                              0u,   8u,  8u,  0LL,                    0LL },
    { "range",  "range",  "VexRange",    "long2",              "i64vec2", VEX_PRIM_RESERVED | VEX_PRIM_NON_NULLABLE,                                     128u, 16u,  8u,  0LL,                   0LL }
};

readonly bytes PRIMITIVE_TABLE_COUNT = sizeof(PRIMITIVE_TABLE) / sizeof(PRIMITIVE_TABLE[0]);

readonly BuiltinClassRule BUILTIN_CLASS_TABLE[] = {
    { BUILTIN_CLASS_CONSOLE,    "Console",    true  },
    { BUILTIN_CLASS_OBJECT,     "Object",     true  },
    { BUILTIN_CLASS_FUNCTION,   "Function",   true  },
    { BUILTIN_CLASS_SYSTEM,     "System",     true  },
    { BUILTIN_CLASS_CLASS,      "Class",      true  },
    { BUILTIN_CLASS_ARRAY,      "Array",      true  },
    { BUILTIN_CLASS_STRING,     "String",     false },
    { BUILTIN_CLASS_UTF8,       "UTF8",       true  },
    { BUILTIN_CLASS_RANGE,      "Range",      false },
    { BUILTIN_CLASS_ENUM,       "Enum",       true  },
    { BUILTIN_CLASS_ANNOTATION, "Annotation", true  },
    { BUILTIN_CLASS_MATH,       "Math",       true  },
    { BUILTIN_CLASS_MEMORY,     "Memory",     true  },
    { BUILTIN_CLASS_F16,        "F16",        true  },
    { BUILTIN_CLASS_F32,        "F32",        true  },
    { BUILTIN_CLASS_F64,        "F64",        true  },
    { BUILTIN_CLASS_OBJC,       "ObjC",       true  },
    { BUILTIN_CLASS_BOOL,       "Bool",       true  },
    { BUILTIN_CLASS_NUMBER,     "Number",     true  },
    { BUILTIN_CLASS_STRUCT,     "Struct",     true  },
    { BUILTIN_CLASS_COMPILER,   "Compiler",   true  },
    { BUILTIN_CLASS_TYPE,       "Type",       true  },
    { BUILTIN_CLASS_FIELD,      "Field",      true  },
    { BUILTIN_CLASS_RELATIONAL, "Relational", true  }
};

readonly bytes BUILTIN_CLASS_TABLE_COUNT = sizeof(BUILTIN_CLASS_TABLE) / sizeof(BUILTIN_CLASS_TABLE[0]);

readonly BuiltinMethodRule BUILTIN_METHOD_TABLE[] = {
    { BUILTIN_CLASS_CONSOLE,  "print",         "fn",     false, METH_FLAG_ALLOCATES | METH_FLAG_NO_HOTCODE },
    { BUILTIN_CLASS_CONSOLE,  "printf",        "fn",     false, METH_FLAG_ALLOCATES | METH_FLAG_NO_HOTCODE },
    { BUILTIN_CLASS_CONSOLE,  "write",         "fn",     false, METH_FLAG_NO_HOTCODE },
    { BUILTIN_CLASS_CONSOLE,  "error",         "fn",     false, METH_FLAG_NO_HOTCODE },
    { BUILTIN_CLASS_CONSOLE,  "warn",          "fn",     false, METH_FLAG_NO_HOTCODE },
    { BUILTIN_CLASS_CONSOLE,  "throw",         "fn",     false, METH_FLAG_ALLOCATES | METH_FLAG_NO_HOTCODE | METH_FLAG_TERMINATES },
    { BUILTIN_CLASS_CONSOLE,  "flush",         "fn",     false, METH_FLAG_NONE },
    { BUILTIN_CLASS_CONSOLE,  "readLine",      "string", false, METH_FLAG_ALLOCATES | METH_FLAG_NO_HOTCODE },

    { BUILTIN_CLASS_OBJECT,   "size",          "bytes",  false, METH_FLAG_PURE | METH_FLAG_NON_NEG },
    { BUILTIN_CLASS_OBJECT,   "align",         "bytes",  false, METH_FLAG_PURE | METH_FLAG_NON_NEG },
    { BUILTIN_CLASS_OBJECT,   "typeName",      "string", false, METH_FLAG_PURE | METH_FLAG_NEVER_NULL },
    { BUILTIN_CLASS_OBJECT,   "address",       "u64",    false, METH_FLAG_PURE },
    { BUILTIN_CLASS_OBJECT,   "anyNull",       "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_OBJECT,   "allNull",       "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_OBJECT,   "allLive",       "bool",   false, METH_FLAG_PURE },

    { BUILTIN_CLASS_FUNCTION, "getName",       "string", false, METH_FLAG_PURE | METH_FLAG_NEVER_NULL },
    { BUILTIN_CLASS_FUNCTION, "getFullName",   "string", false, METH_FLAG_PURE | METH_FLAG_NEVER_NULL },
    { BUILTIN_CLASS_FUNCTION, "isDiscrete",    "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_FUNCTION, "isHotcode",     "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_FUNCTION, "isColdcode",    "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_FUNCTION, "isIntrinsic",   "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_FUNCTION, "address",       "u64",    false, METH_FLAG_PURE },
    { BUILTIN_CLASS_FUNCTION, "get",           "any",    false, METH_FLAG_NO_HOTCODE },

    { BUILTIN_CLASS_COMPILER, "load",          "Class",  false, METH_FLAG_ALLOCATES | METH_FLAG_NO_HOTCODE },
    { BUILTIN_CLASS_COMPILER, "loadSource",    "Class",  false, METH_FLAG_ALLOCATES | METH_FLAG_NO_HOTCODE },
    { BUILTIN_CLASS_COMPILER, "loadFile",      "Class",  false, METH_FLAG_ALLOCATES | METH_FLAG_NO_HOTCODE },
    { BUILTIN_CLASS_COMPILER, "lastError",     "string", false, METH_FLAG_NONE },
    { BUILTIN_CLASS_COMPILER, "unload",        "bool",   false, METH_FLAG_NO_HOTCODE },

    { BUILTIN_CLASS_SYSTEM,   "exit",          "fn",     false, METH_FLAG_TERMINATES },
    { BUILTIN_CLASS_SYSTEM,   "crash",         "fn",     false, METH_FLAG_TERMINATES },
    { BUILTIN_CLASS_SYSTEM,   "args",          "string", true,  METH_FLAG_NONE },
    { BUILTIN_CLASS_SYSTEM,   "env",           "string", false, METH_FLAG_NONE },
    { BUILTIN_CLASS_SYSTEM,   "osName",        "string", false, METH_FLAG_PURE | METH_FLAG_NEVER_NULL },
    { BUILTIN_CLASS_SYSTEM,   "arch",          "string", false, METH_FLAG_PURE | METH_FLAG_NEVER_NULL },
    { BUILTIN_CLASS_SYSTEM,   "timeMillis",    "u64",    false, METH_FLAG_NON_NEG },
    { BUILTIN_CLASS_SYSTEM,   "timeNanos",     "u64",    false, METH_FLAG_NON_NEG },
    { BUILTIN_CLASS_SYSTEM,   "sleepMillis",   "fn",     false, METH_FLAG_NONE },

    { BUILTIN_CLASS_CLASS,    "of",                 "Class",  false, METH_FLAG_PURE | METH_FLAG_NEVER_NULL },
    { BUILTIN_CLASS_CLASS,    "equals",             "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_CLASS,    "name",               "string", false, METH_FLAG_PURE | METH_FLAG_NEVER_NULL },
    { BUILTIN_CLASS_CLASS,    "fullName",           "string", false, METH_FLAG_PURE | METH_FLAG_NEVER_NULL },
    { BUILTIN_CLASS_CLASS,    "size",               "bytes",  false, METH_FLAG_PURE | METH_FLAG_NON_NEG },
    { BUILTIN_CLASS_CLASS,    "isInstance",         "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_CLASS,    "hasAnnotation",      "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_CLASS,    "annotationCount",    "bytes",  false, METH_FLAG_PURE | METH_FLAG_NON_NEG },
    { BUILTIN_CLASS_CLASS,    "annotationName",     "string", false, METH_FLAG_PURE | METH_FLAG_NEVER_NULL },
    { BUILTIN_CLASS_CLASS,    "annotationArg",      "string", false, METH_FLAG_PURE | METH_FLAG_NEVER_NULL },
    { BUILTIN_CLASS_CLASS,    "fieldHasAnnotation", "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_CLASS,    "fieldAnnotationArg", "string", false, METH_FLAG_PURE | METH_FLAG_NEVER_NULL },
    { BUILTIN_CLASS_CLASS,    "methodHasAnnotation","bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_CLASS,    "methodAnnotationArg","string", false, METH_FLAG_PURE | METH_FLAG_NEVER_NULL },
    { BUILTIN_CLASS_CLASS,    "fields",             "Field",  true,  METH_FLAG_PURE },
    { BUILTIN_CLASS_CLASS,    "functions",          "string", true,  METH_FLAG_PURE },
    { BUILTIN_CLASS_CLASS,    "interfaces",         "string", true,  METH_FLAG_PURE },

    { BUILTIN_CLASS_ARRAY,    "length",        "bytes",  false, METH_FLAG_PURE | METH_FLAG_NON_NEG },
    { BUILTIN_CLASS_ARRAY,    "copy",          "",       true,  METH_FLAG_ALLOCATES | METH_FLAG_NO_HOTCODE },
    { BUILTIN_CLASS_ARRAY,    "filter",        "",       true,  METH_FLAG_ALLOCATES | METH_FLAG_NO_HOTCODE },
    { BUILTIN_CLASS_ARRAY,    "forEach",       "fn",     false, METH_FLAG_NONE },
    { BUILTIN_CLASS_ARRAY,    "any",           "bool",   false, METH_FLAG_NONE },
    { BUILTIN_CLASS_ARRAY,    "all",           "bool",   false, METH_FLAG_NONE },
    { BUILTIN_CLASS_ARRAY,    "count",         "bytes",  false, METH_FLAG_NON_NEG },
    { BUILTIN_CLASS_ARRAY,    "isEmpty",       "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_ARRAY,    "hasItems",      "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_ARRAY,    "has",           "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_ARRAY,    "get",           "",       false, METH_FLAG_NONE },
    { BUILTIN_CLASS_ARRAY,    "set",           "fn",     false, METH_FLAG_NONE },

    { BUILTIN_CLASS_STRING,   "length",        "bytes",  false, METH_FLAG_PURE | METH_FLAG_NON_NEG },
    { BUILTIN_CLASS_STRING,   "parse",         "string", false, METH_FLAG_ALLOCATES | METH_FLAG_NO_HOTCODE },
    { BUILTIN_CLASS_STRING,   "equals",        "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_STRING,   "equalsIgnoreCase", "bool", false, METH_FLAG_PURE },
    { BUILTIN_CLASS_STRING,   "are",           "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_STRING,   "none",          "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_STRING,   "areIgnoreCase", "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_STRING,   "concat",        "string", false, METH_FLAG_ALLOCATES | METH_FLAG_NO_HOTCODE },
    { BUILTIN_CLASS_STRING,   "contains",      "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_STRING,   "hasText",       "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_STRING,   "startsWith",    "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_STRING,   "startsWithAny", "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_STRING,   "endsWith",      "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_STRING,   "endsWithAny",   "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_STRING,   "containsAny",   "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_STRING,   "slice",         "string", false, METH_FLAG_ALLOCATES | METH_FLAG_NO_HOTCODE },

    { BUILTIN_CLASS_BOOL,     "or",            "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_BOOL,     "and",           "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_BOOL,     "none",          "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_BOOL,     "xor",           "bool",   false, METH_FLAG_PURE },

    { BUILTIN_CLASS_NUMBER,   "are",           "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_NUMBER,   "none",          "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_NUMBER,   "between",       "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_NUMBER,   "outside",       "bool",   false, METH_FLAG_PURE },

    { BUILTIN_CLASS_STRUCT,   "innerJoin",     "i64",    true,  METH_FLAG_ALLOCATES },
    { BUILTIN_CLASS_STRUCT,   "join",          "i64",    true,  METH_FLAG_ALLOCATES },
    { BUILTIN_CLASS_STRUCT,   "leftJoin",      "i64",    true,  METH_FLAG_ALLOCATES },
    { BUILTIN_CLASS_STRUCT,   "rightJoin",     "i64",    true,  METH_FLAG_ALLOCATES },
    { BUILTIN_CLASS_STRUCT,   "fullJoin",      "i64",    true,  METH_FLAG_ALLOCATES },
    { BUILTIN_CLASS_STRUCT,   "semiJoin",      "i64",    true,  METH_FLAG_ALLOCATES },
    { BUILTIN_CLASS_STRUCT,   "antiJoin",      "i64",    true,  METH_FLAG_ALLOCATES },
    { BUILTIN_CLASS_STRUCT,   "pairCount",     "bytes",  false, METH_FLAG_PURE | METH_FLAG_NON_NEG },
    { BUILTIN_CLASS_STRUCT,   "leftAt",        "i64",    false, METH_FLAG_PURE },
    { BUILTIN_CLASS_STRUCT,   "rightAt",       "i64",    false, METH_FLAG_PURE },
    { BUILTIN_CLASS_STRUCT,   "hasLeft",       "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_STRUCT,   "hasRight",      "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_STRUCT,   "groupCount",    "bytes",  false, METH_FLAG_PURE | METH_FLAG_NON_NEG },
    { BUILTIN_CLASS_STRUCT,   "distinctCount", "bytes",  false, METH_FLAG_PURE | METH_FLAG_NON_NEG },

    { BUILTIN_CLASS_UTF8,     "fromString",    "utf8",   true,  METH_FLAG_ALLOCATES | METH_FLAG_NO_HOTCODE },
    { BUILTIN_CLASS_UTF8,     "toString",      "string", false, METH_FLAG_ALLOCATES | METH_FLAG_NO_HOTCODE },
    { BUILTIN_CLASS_UTF8,     "length",        "bytes",  false, METH_FLAG_PURE | METH_FLAG_NON_NEG },
    { BUILTIN_CLASS_UTF8,     "are",           "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_UTF8,     "none",          "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_UTF8,     "between",       "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_UTF8,     "isAlpha",       "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_UTF8,     "isDigit",       "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_UTF8,     "isHex",         "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_UTF8,     "isSpace",       "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_UTF8,     "isIdentStart",  "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_UTF8,     "isIdentPart",   "bool",   false, METH_FLAG_PURE },

    { BUILTIN_CLASS_RANGE,    "of",            "Range",  false, METH_FLAG_PURE },

    { BUILTIN_CLASS_F16,      "toBits",        "u16",    false, METH_FLAG_PURE },
    { BUILTIN_CLASS_F16,      "fromBits",      "f16",    false, METH_FLAG_PURE },
    { BUILTIN_CLASS_F32,      "toBits",        "u32",    false, METH_FLAG_PURE },
    { BUILTIN_CLASS_F32,      "fromBits",      "f32",    false, METH_FLAG_PURE },
    { BUILTIN_CLASS_F64,      "toBits",        "u64",    false, METH_FLAG_PURE },
    { BUILTIN_CLASS_F64,      "fromBits",      "f64",    false, METH_FLAG_PURE },

    { BUILTIN_CLASS_TYPE,     "of",            "Type",   false, METH_FLAG_PURE | METH_FLAG_NEVER_NULL },
    { BUILTIN_CLASS_TYPE,     "is",            "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_TYPE,     "name",          "string", false, METH_FLAG_PURE | METH_FLAG_NEVER_NULL },
    { BUILTIN_CLASS_TYPE,     "size",          "bytes",  false, METH_FLAG_PURE | METH_FLAG_NON_NEG },
    { BUILTIN_CLASS_TYPE,     "isClass",       "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_TYPE,     "isPrimitive",   "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_TYPE,     "asClass",       "Class",  false, METH_FLAG_PURE },
    { BUILTIN_CLASS_TYPE,     "equals",        "bool",   false, METH_FLAG_PURE },

    { BUILTIN_CLASS_FIELD,    "name",          "string", false, METH_FLAG_PURE | METH_FLAG_NEVER_NULL },
    { BUILTIN_CLASS_FIELD,    "type",          "Type",   false, METH_FLAG_PURE | METH_FLAG_NEVER_NULL },
    { BUILTIN_CLASS_FIELD,    "offset",        "bytes",  false, METH_FLAG_PURE | METH_FLAG_NON_NEG },
    { BUILTIN_CLASS_FIELD,    "isFinal",       "bool",   false, METH_FLAG_PURE },
    { BUILTIN_CLASS_FIELD,    "get",           "Maybe",  false, METH_FLAG_PURE },
    { BUILTIN_CLASS_RELATIONAL, "define",      "bool",   false, METH_FLAG_ALLOCATES | METH_FLAG_NO_HOTCODE },
    { BUILTIN_CLASS_RELATIONAL, "get",         "i64",    false, METH_FLAG_NO_HOTCODE },
    { BUILTIN_CLASS_RELATIONAL, "set",         "bool",   false, METH_FLAG_NO_HOTCODE },
    { BUILTIN_CLASS_RELATIONAL, "has",         "bool",   false, METH_FLAG_NO_HOTCODE },
    { BUILTIN_CLASS_RELATIONAL, "fields",      "string", false, METH_FLAG_NO_HOTCODE }
};

readonly bytes BUILTIN_METHOD_TABLE_COUNT = sizeof(BUILTIN_METHOD_TABLE) / sizeof(BUILTIN_METHOD_TABLE[0]);

static bool grammar_sliceEquals(string s, bytes len, string word)
{
    if (!s || !word) {
        return false;
    }

    if (strlen(word) != len) {
        return false;
    }

    if (len == 0u) {
        return true;
    }

    return memcmp(s, word, len) == 0;
}

readonly KeywordRule *Grammar_findKeyword(string s, bytes len)
{
    for (bytes i = 0u; i < GRAMMAR_KEYWORD_COUNT; i++) {
        if (grammar_sliceEquals(s, len, GRAMMAR_KEYWORDS[i].word)) {
            return &GRAMMAR_KEYWORDS[i];
        }
    }

    return nullptr;
}

readonly KeywordRule *Grammar_findDirective(string s, bytes len)
{
    for (bytes i = 0u; i < GRAMMAR_DIRECTIVE_COUNT; i++) {
        if (grammar_sliceEquals(s, len, GRAMMAR_DIRECTIVES[i].word)) {
            return &GRAMMAR_DIRECTIVES[i];
        }
    }

    return nullptr;
}

TokenKind Grammar_classifyIdent(string s, bytes len)
{
    readonly KeywordRule *rule = Grammar_findKeyword(s, len);
    if (rule) {
        return (*rule).token;
    }

    return TOK_IDENT;
}

string Grammar_keywordOrLabelName(TokenKind kind)
{
    for (bytes i = 0u; i < GRAMMAR_KEYWORD_COUNT; i++) {
        if (GRAMMAR_KEYWORDS[i].token == kind) {
            return GRAMMAR_KEYWORDS[i].word;
        }
    }

    for (bytes i = 0u; i < GRAMMAR_TOKEN_LABEL_COUNT; i++) {
        if (GRAMMAR_TOKEN_LABELS[i].token == kind) {
            return GRAMMAR_TOKEN_LABELS[i].label;
        }
    }

    return nullptr;
}

static VexStr annotation_stripHash(VexStr name)
{
    if (name.len > 0u && name.data && name.data[0] == '#') {
        return VexStr_fromParts(name.data + 1, name.len - 1u);
    }

    return name;
}

readonly AnnotationRule *Annotation_find(VexStr name)
{
    VexStr bare = annotation_stripHash(name);
    for (bytes i = 0u; i < ANNOTATION_TABLE_COUNT; i++) {
        if (VexStr_equalsC(bare, ANNOTATION_TABLE[i].name)) {
            return &ANNOTATION_TABLE[i];
        }
    }

    return nullptr;
}

AnnotationId Annotation_findId(VexStr name)
{
    readonly AnnotationRule *rule = Annotation_find(name);
    if (rule) {
        return (*rule).id;
    }

    return ANNOT_UNKNOWN;
}

readonly AnnotationRule *Annotation_byId(AnnotationId id)
{
    for (bytes i = 0u; i < ANNOTATION_TABLE_COUNT; i++) {
        if (ANNOTATION_TABLE[i].id == id) {
            return &ANNOTATION_TABLE[i];
        }
    }

    return nullptr;
}

bool Annotation_allowsTarget(AnnotationId id, u32 target)
{
    readonly AnnotationRule *rule = Annotation_byId(id);
    if (!rule) {
        return true;
    }

    return ((*rule).allowedTargets & target) != 0u;
}

bool Annotation_is(VexStr name, AnnotationId id)
{
    return Annotation_findId(name) == id;
}

static VexTarget g_vexActiveTarget = VEX_TARGET_HOST;

VexTarget Annotation_hostTarget(void)
{
#if defined(__APPLE__) && defined(__aarch64__)
    return VEX_TARGET_APPLE_SILICON;
#elif defined(__APPLE__) && defined(__x86_64__)
    return VEX_TARGET_APPLE_X86;
#elif defined(_WIN32) && defined(_M_ARM64)
    return VEX_TARGET_WIN_ARM;
#elif defined(_WIN32)
    return VEX_TARGET_WIN_X86;
#elif defined(__linux__) && defined(__aarch64__)
    return VEX_TARGET_LINUX_ARM;
#elif defined(__linux__)
    return VEX_TARGET_LINUX_X86;
#else
    return VEX_TARGET_HOST;
#endif
}

VexTarget Annotation_getTarget(void)
{
    if (g_vexActiveTarget != VEX_TARGET_HOST) {
        return g_vexActiveTarget;
    }

    return Annotation_hostTarget();
}

fn Annotation_setTarget(VexTarget target)
{
    g_vexActiveTarget = target;
}

bool Annotation_parseTarget(string spec, VexTarget *outVal)
{
    if (!spec || !outVal) {
        return false;
    }

    if (strcmp(spec, "macos-arm64") == 0 || strcmp(spec, "macos-aarch64") == 0 ||
        strcmp(spec, "apple-silicon") == 0 || strcmp(spec, "apple_silicon") == 0 ||
        strcmp(spec, "darwin-arm64") == 0) {
        *outVal = VEX_TARGET_APPLE_SILICON;
        return true;
    }

    if (strcmp(spec, "macos-x86_64") == 0 || strcmp(spec, "macos-x64") == 0 ||
        strcmp(spec, "apple-x86") == 0 || strcmp(spec, "apple_x86") == 0 ||
        strcmp(spec, "darwin-x86_64") == 0) {
        *outVal = VEX_TARGET_APPLE_X86;
        return true;
    }

    if (strcmp(spec, "linux-arm64") == 0 || strcmp(spec, "linux-aarch64") == 0 ||
        strcmp(spec, "linux-arm") == 0 || strcmp(spec, "linux_arm") == 0) {
        *outVal = VEX_TARGET_LINUX_ARM;
        return true;
    }

    if (strcmp(spec, "linux-x86_64") == 0 || strcmp(spec, "linux-x64") == 0 ||
        strcmp(spec, "linux-x86") == 0 || strcmp(spec, "linux_x86") == 0) {
        *outVal = VEX_TARGET_LINUX_X86;
        return true;
    }

    if (strcmp(spec, "windows-arm64") == 0 || strcmp(spec, "windows-aarch64") == 0 ||
        strcmp(spec, "win-arm64") == 0 || strcmp(spec, "win-arm") == 0 ||
        strcmp(spec, "win_arm") == 0) {
        *outVal = VEX_TARGET_WIN_ARM;
        return true;
    }

    if (strcmp(spec, "windows-x86_64") == 0 || strcmp(spec, "windows-x64") == 0 ||
        strcmp(spec, "win-x86_64") == 0 || strcmp(spec, "win-x64") == 0 ||
        strcmp(spec, "win-x86") == 0 || strcmp(spec, "win_x86") == 0) {
        *outVal = VEX_TARGET_WIN_X86;
        return true;
    }

    return false;
}

bool Annotation_isPlatformAnnot(AnnotationId id)
{
    return id == ANNOT_PLATFORM_APPLE_SILICON ||
           id == ANNOT_PLATFORM_APPLE_X86 ||
           id == ANNOT_PLATFORM_LINUX ||
           id == ANNOT_PLATFORM_LINUX_ARM ||
           id == ANNOT_PLATFORM_LINUX_X86 ||
           id == ANNOT_PLATFORM_MACOS ||
           id == ANNOT_PLATFORM_WIN_ARM ||
           id == ANNOT_PLATFORM_WIN_X86 ||
           id == ANNOT_PLATFORM_WINDOWS;
}

bool Annotation_matchesActiveTarget(AnnotationId id)
{
    VexTarget cur = Annotation_getTarget();
    switch (id) {
        case ANNOT_PLATFORM_APPLE_SILICON:
            return cur == VEX_TARGET_APPLE_SILICON;
        case ANNOT_PLATFORM_APPLE_X86:
            return cur == VEX_TARGET_APPLE_X86;
        case ANNOT_PLATFORM_MACOS:
            return cur == VEX_TARGET_APPLE_SILICON || cur == VEX_TARGET_APPLE_X86;
        case ANNOT_PLATFORM_LINUX_ARM:
            return cur == VEX_TARGET_LINUX_ARM;
        case ANNOT_PLATFORM_LINUX_X86:
            return cur == VEX_TARGET_LINUX_X86;
        case ANNOT_PLATFORM_LINUX:
            return cur == VEX_TARGET_LINUX_ARM || cur == VEX_TARGET_LINUX_X86;
        case ANNOT_PLATFORM_WIN_ARM:
            return cur == VEX_TARGET_WIN_ARM;
        case ANNOT_PLATFORM_WIN_X86:
            return cur == VEX_TARGET_WIN_X86;
        case ANNOT_PLATFORM_WINDOWS:
            return cur == VEX_TARGET_WIN_ARM || cur == VEX_TARGET_WIN_X86;
        default:
            return false;
    }
}

readonly OperatorRule *Operator_matchLongest(string p, bytes remaining)
{
    if (!p || remaining == 0u) {
        return nullptr;
    }

    for (bytes i = 0u; i < OPERATOR_TABLE_COUNT; i++) {
        u8 len = OPERATOR_TABLE[i].len;
        if (remaining < (bytes) len) {
            continue;
        }

        if (memcmp(p, OPERATOR_TABLE[i].spelling, (bytes) len) == 0) {
            return &OPERATOR_TABLE[i];
        }
    }

    return nullptr;
}

readonly OperatorRule *Operator_byToken(TokenKind tok)
{
    for (bytes i = 0u; i < OPERATOR_TABLE_COUNT; i++) {
        if (OPERATOR_TABLE[i].token == tok) {
            return &OPERATOR_TABLE[i];
        }
    }

    return nullptr;
}

string Operator_emitSpelling(TokenKind tok)
{
    readonly OperatorRule *rule = Operator_byToken(tok);
    if (!rule) {
        return "";
    }

    if (((*rule).flags & OP_FLAG_EMIT_C) == 0u) {
        return "";
    }

    return (*rule).spelling;
}

string Operator_compoundBaseSpelling(TokenKind tok)
{
    readonly OperatorRule *rule = Operator_byToken(tok);
    if (!rule) {
        return nullptr;
    }

    if (((*rule).flags & OP_FLAG_COMPOUND) == 0u) {
        return nullptr;
    }

    readonly OperatorRule *base = Operator_byToken((*rule).baseBinToken);
    if (!base) {
        return nullptr;
    }

    return (*base).spelling;
}

bool Operator_isAssign(TokenKind tok)
{
    readonly OperatorRule *rule = Operator_byToken(tok);
    if (!rule) {
        return false;
    }

    return ((*rule).flags & OP_FLAG_ASSIGN) != 0u;
}

string Operator_tokenDisplayName(TokenKind kind)
{
    string kw = Grammar_keywordOrLabelName(kind);
    if (kw) {
        return kw;
    }

    readonly OperatorRule *op = Operator_byToken(kind);
    if (op) {
        return (*op).spelling;
    }

    return "?";
}

readonly PrimitiveRule *Primitive_find(VexStr name)
{
    if (name.len == 0u) {
        return nullptr;
    }

    for (bytes i = 0u; i < PRIMITIVE_TABLE_COUNT; i++) {
        if (VexStr_equalsC(name, PRIMITIVE_TABLE[i].name)) {
            return &PRIMITIVE_TABLE[i];
        }
    }

    return nullptr;
}

VexStr Primitive_canonicalName(VexStr name)
{
    readonly PrimitiveRule *rule = Primitive_find(name);
    if (!rule) {
        return name;
    }

    return VexStr_fromC((*rule).canonicalName);
}

bool Primitive_areEquivalent(VexStr a, VexStr b)
{
    if (VexStr_equals(a, b)) {
        return true;
    }

    VexStr ca = Primitive_canonicalName(a);
    VexStr cb = Primitive_canonicalName(b);
    return VexStr_equals(ca, cb);
}

bytes Primitive_byteSize(VexStr name)
{
    readonly PrimitiveRule *rule = Primitive_find(name);
    if (!rule) {
        return 0u;
    }

    return (bytes) (*rule).byteSize;
}

bytes Primitive_alignBytes(VexStr name)
{
    readonly PrimitiveRule *rule = Primitive_find(name);
    if (!rule) {
        return 0u;
    }

    return (bytes) (*rule).alignBytes;
}

bool Primitive_intBounds(VexStr name, i64 *outMin, i64 *outMax)
{
    readonly PrimitiveRule *rule = Primitive_find(name);
    if (!rule) {
        return false;
    }

    if (((*rule).flags & VEX_PRIM_INT) == 0u) {
        return false;
    }

    if (outMin) {
        *outMin = (*rule).minVal;
    }

    if (outMax) {
        *outMax = (*rule).maxVal;
    }

    return true;
}

readonly BuiltinClassRule *Method_findBuiltinClass(VexStr name)
{
    if (name.len == 0u) {
        return nullptr;
    }

    for (bytes i = 0u; i < BUILTIN_CLASS_TABLE_COUNT; i++) {
        if (VexStr_equalsC(name, BUILTIN_CLASS_TABLE[i].name)) {
            return &BUILTIN_CLASS_TABLE[i];
        }
    }

    return nullptr;
}

readonly BuiltinMethodRule *Method_find(VexStr className, VexStr methodName)
{
    readonly BuiltinClassRule *cls = Method_findBuiltinClass(className);
    if (!cls) {
        return nullptr;
    }

    for (bytes i = 0u; i < BUILTIN_METHOD_TABLE_COUNT; i++) {
        if (BUILTIN_METHOD_TABLE[i].owner == (*cls).id &&
            VexStr_equalsC(methodName, BUILTIN_METHOD_TABLE[i].name)) {
            return &BUILTIN_METHOD_TABLE[i];
        }
    }

    return nullptr;
}

bool Method_isNonNegLength(VexStr className, VexStr methodName)
{
    readonly BuiltinMethodRule *rule = Method_find(className, methodName);
    if (!rule) {
        return false;
    }

    return ((*rule).flags & METH_FLAG_NON_NEG) != 0u;
}
