/*
** Sora AST Lexer - Standalone tokenizer for Sora source code
*/

#ifndef SORA_AST_LEXER_H
#define SORA_AST_LEXER_H

#include "ast/ast.h"

typedef enum SoraTokenKind {
  SORA_TOK_EOF = 0,
  SORA_TOK_ERROR,

  /* Literals & identifiers */
  SORA_TOK_IDENT,
  SORA_TOK_NUMBER,
  SORA_TOK_STRING,

  /* Keywords */
  SORA_TOK_AND,
  SORA_TOK_BREAK,
  SORA_TOK_CONST,
  SORA_TOK_CONTINUE,
  SORA_TOK_ELSE,
  SORA_TOK_ENUM,
  SORA_TOK_FALSE,
  SORA_TOK_FOR,
  SORA_TOK_FUNCTION,
  SORA_TOK_IF,
  SORA_TOK_IN,
  SORA_TOK_LOCAL,
  SORA_TOK_MATCH,
  SORA_TOK_NIL,
  SORA_TOK_NOT,
  SORA_TOK_OR,
  SORA_TOK_PUBLIC,
  SORA_TOK_RETURN,
  SORA_TOK_TRUE,
  SORA_TOK_WHILE,

  /* Multi-char operators */
  SORA_TOK_CONCAT,    /* .. */
  SORA_TOK_DOTS,      /* ... */
  SORA_TOK_EQ,        /* == */
  SORA_TOK_NE,        /* != */
  SORA_TOK_LE,        /* <= */
  SORA_TOK_GE,        /* >= */
  SORA_TOK_POW,       /* ** */
  SORA_TOK_SHL,       /* << */
  SORA_TOK_SHR,       /* >> */
  SORA_TOK_FAT_ARROW, /* => */
  SORA_TOK_PLUS_EQ,   /* += */
  SORA_TOK_MINUS_EQ,  /* -= */
  SORA_TOK_STAR_EQ,   /* *= */
  SORA_TOK_SLASH_EQ,  /* /= */
  SORA_TOK_PERCENT_EQ,/* %= */
  SORA_TOK_POW_EQ,    /* **= */
  SORA_TOK_AMP_EQ,    /* &= */
  SORA_TOK_PIPE_EQ,   /* |= */
  SORA_TOK_CARET_EQ,  /* ^= */
  SORA_TOK_SHL_EQ,    /* <<= */
  SORA_TOK_SHR_EQ,    /* >>= */
  SORA_TOK_CONCAT_EQ, /* ..= */

  /* Single-char punctuation & operators */
  SORA_TOK_LPAREN,    /* ( */
  SORA_TOK_RPAREN,    /* ) */
  SORA_TOK_LBRACE,    /* { */
  SORA_TOK_RBRACE,    /* } */
  SORA_TOK_LBRACKET,  /* [ */
  SORA_TOK_RBRACKET,  /* ] */
  SORA_TOK_DOT,       /* . */
  SORA_TOK_COLON,     /* : */
  SORA_TOK_COMMA,     /* , */
  SORA_TOK_SEMI,      /* ; */
  SORA_TOK_ASSIGN,    /* = */
  SORA_TOK_PLUS,      /* + */
  SORA_TOK_MINUS,     /* - */
  SORA_TOK_STAR,      /* * */
  SORA_TOK_SLASH,     /* / */
  SORA_TOK_PERCENT,   /* % */
  SORA_TOK_CARET,     /* ^ (bitwise XOR) */
  SORA_TOK_AMP,       /* & (bitwise AND) */
  SORA_TOK_PIPE,      /* | (bitwise OR) */
  SORA_TOK_TILDE,     /* ~ (bitwise NOT) */
  SORA_TOK_HASH,      /* # */
  SORA_TOK_LT,        /* < */
  SORA_TOK_GT,        /* > */
  SORA_TOK_QUESTION   /* ? */
} SoraTokenKind;

typedef struct SoraToken {
  SoraTokenKind kind;
  SoraSpan span;
  SoraStr lexeme;     /* raw or decoded string/identifier text */
  double number_val;  /* for SORA_TOK_NUMBER */
  bool number_is_int; /* true if number literal has no '.' or exponent */
} SoraToken;

typedef struct SoraLexer {
  const char *src;
  size_t len;
  size_t pos;
  int line;
  int column;
  SoraArena *arena;
  char error_msg[256];
} SoraLexer;

void sora_lexer_init(SoraLexer *lex, const char *src, size_t len, SoraArena *arena);
SoraToken sora_lexer_next(SoraLexer *lex);
const char *sora_token_kind_name(SoraTokenKind kind);

#endif /* SORA_AST_LEXER_H */
