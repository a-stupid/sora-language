/*
** Sora AST Lexer - Standalone tokenizer for Sora
*/

#include "ast/lexer.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int peek(const SoraLexer *lex) {
  if (lex->pos >= lex->len) return -1;
  return (unsigned char)lex->src[lex->pos];
}

static int peek_at(const SoraLexer *lex, size_t offset) {
  if (lex->pos + offset >= lex->len) return -1;
  return (unsigned char)lex->src[lex->pos + offset];
}

static int advance(SoraLexer *lex) {
  int c;
  if (lex->pos >= lex->len) return -1;
  c = (unsigned char)lex->src[lex->pos++];
  if (c == '\n') {
    lex->line++;
    lex->column = 1;
  } else {
    lex->column++;
  }
  return c;
}

static SoraLoc current_loc(const SoraLexer *lex) {
  SoraLoc loc;
  loc.line = lex->line;
  loc.column = lex->column;
  return loc;
}

static SoraToken make_error(SoraLexer *lex, SoraLoc start, const char *msg) {
  SoraToken tok;
  memset(&tok, 0, sizeof(tok));
  tok.kind = SORA_TOK_ERROR;
  tok.span.start = start;
  tok.span.end = current_loc(lex);
  snprintf(lex->error_msg, sizeof(lex->error_msg), "%s", msg);
  tok.lexeme.data = lex->error_msg;
  tok.lexeme.len = strlen(lex->error_msg);
  return tok;
}

/* Check for [=*[ opening delimiter; returns level (>=0) or -1 */
static int check_long_bracket(const SoraLexer *lex) {
  size_t off = 0;
  int eqs = 0;
  if (peek_at(lex, off) != '[') return -1;
  off++;
  while (peek_at(lex, off) == '=') {
    eqs++;
    off++;
  }
  if (peek_at(lex, off) == '[') return eqs;
  return -1;
}

static bool skip_long_bracket(SoraLexer *lex, int level, bool capture, SoraStr *out) {
  size_t start_pos;
  int i;
  /* skip opening [=*[ */
  advance(lex);
  for (i = 0; i < level; i++) advance(lex);
  advance(lex);
  /* skip immediate newline after opening bracket */
  if (peek(lex) == '\r') {
    advance(lex);
    if (peek(lex) == '\n') advance(lex);
  } else if (peek(lex) == '\n') {
    advance(lex);
  }
  start_pos = lex->pos;
  while (peek(lex) != -1) {
    if (peek(lex) == ']') {
      size_t end_pos = lex->pos;
      int eqs = 0;
      size_t off = 1;
      while (peek_at(lex, off) == '=') {
        eqs++;
        off++;
      }
      if (eqs == level && peek_at(lex, off) == ']') {
        if (capture && out != NULL) {
          *out = sora_arena_copy_str(lex->arena, lex->src + start_pos, end_pos - start_pos);
        }
        advance(lex);
        for (i = 0; i < level; i++) advance(lex);
        advance(lex);
        return true;
      }
    }
    advance(lex);
  }
  return false;
}

static SoraTokenKind lookup_keyword(const char *s, size_t len) {
  switch (len) {
    case 2:
      if (memcmp(s, "if", 2) == 0) return SORA_TOK_IF;
      if (memcmp(s, "in", 2) == 0) return SORA_TOK_IN;
      if (memcmp(s, "or", 2) == 0) return SORA_TOK_OR;
      break;
    case 3:
      if (memcmp(s, "and", 3) == 0) return SORA_TOK_AND;
      if (memcmp(s, "for", 3) == 0) return SORA_TOK_FOR;
      if (memcmp(s, "nil", 3) == 0) return SORA_TOK_NIL;
      if (memcmp(s, "not", 3) == 0) return SORA_TOK_NOT;
      break;
    case 4:
      if (memcmp(s, "else", 4) == 0) return SORA_TOK_ELSE;
      if (memcmp(s, "enum", 4) == 0) return SORA_TOK_ENUM;
      if (memcmp(s, "true", 4) == 0) return SORA_TOK_TRUE;
      break;
    case 5:
      if (memcmp(s, "break", 5) == 0) return SORA_TOK_BREAK;
      if (memcmp(s, "const", 5) == 0) return SORA_TOK_CONST;
      if (memcmp(s, "false", 5) == 0) return SORA_TOK_FALSE;
      if (memcmp(s, "local", 5) == 0) return SORA_TOK_LOCAL;
      if (memcmp(s, "match", 5) == 0) return SORA_TOK_MATCH;
      if (memcmp(s, "while", 5) == 0) return SORA_TOK_WHILE;
      break;
    case 6:
      if (memcmp(s, "public", 6) == 0) return SORA_TOK_PUBLIC;
      if (memcmp(s, "return", 6) == 0) return SORA_TOK_RETURN;
      break;
    case 8:
      if (memcmp(s, "continue", 8) == 0) return SORA_TOK_CONTINUE;
      if (memcmp(s, "function", 8) == 0) return SORA_TOK_FUNCTION;
      break;
  }
  return SORA_TOK_IDENT;
}

void sora_lexer_init(SoraLexer *lex, const char *src, size_t len, SoraArena *arena) {
  lex->src = src;
  lex->len = len;
  lex->pos = 0;
  lex->line = 1;
  lex->column = 1;
  lex->arena = arena;
  lex->error_msg[0] = '\0';
  /* Skip optional UNIX shebang line */
  if (len >= 2 && src[0] == '#' && src[1] == '!') {
    while (peek(lex) != -1 && peek(lex) != '\n') advance(lex);
  }
}

static SoraToken read_string(SoraLexer *lex, SoraLoc start, int quote) {
  size_t cap = 64;
  size_t n = 0;
  char *buf = (char *)malloc(cap);
  SoraToken tok;
  memset(&tok, 0, sizeof(tok));
  advance(lex); /* skip opening quote */
  while (peek(lex) != quote) {
    int c = peek(lex);
    if (c == -1 || c == '\n' || c == '\r') {
      free(buf);
      return make_error(lex, start, "unfinished string");
    }
    advance(lex);
    if (c == '\\') {
      int esc = advance(lex);
      if (esc == -1) {
        free(buf);
        return make_error(lex, start, "unfinished string");
      }
      switch (esc) {
        case 'a': c = '\a'; break;
        case 'b': c = '\b'; break;
        case 'f': c = '\f'; break;
        case 'n': c = '\n'; break;
        case 'r': c = '\r'; break;
        case 't': c = '\t'; break;
        case 'v': c = '\v'; break;
        case '\\': c = '\\'; break;
        case '"': c = '"'; break;
        case '\'': c = '\''; break;
        case '\n': c = '\n'; break;
        case '\r':
          if (peek(lex) == '\n') advance(lex);
          c = '\n';
          break;
        default:
          if (isdigit(esc)) {
            int val = esc - '0';
            int digits = 1;
            while (digits < 3 && isdigit(peek(lex))) {
              val = val * 10 + (advance(lex) - '0');
              digits++;
            }
            c = val & 0xFF;
          } else {
            c = esc;
          }
          break;
      }
    }
    if (n + 1 >= cap) {
      cap *= 2;
      buf = (char *)realloc(buf, cap);
    }
    buf[n++] = (char)c;
  }
  advance(lex); /* skip closing quote */
  tok.kind = SORA_TOK_STRING;
  tok.span.start = start;
  tok.span.end = current_loc(lex);
  tok.lexeme = sora_arena_copy_str(lex->arena, buf, n);
  free(buf);
  return tok;
}

static SoraToken read_number(SoraLexer *lex, SoraLoc start) {
  size_t begin = lex->pos;
  SoraToken tok;
  char tmp[128];
  size_t n;
  char *endptr = NULL;
  bool is_int = true;
  memset(&tok, 0, sizeof(tok));

  if (peek(lex) == '0' && (peek_at(lex, 1) == 'x' || peek_at(lex, 1) == 'X')) {
    advance(lex);
    advance(lex);
    while (isxdigit(peek(lex))) advance(lex);
  } else {
    while (isdigit(peek(lex))) advance(lex);
    if (peek(lex) == '.' && peek_at(lex, 1) != '.') {
      is_int = false;
      advance(lex);
      while (isdigit(peek(lex))) advance(lex);
    }
    if (peek(lex) == 'e' || peek(lex) == 'E') {
      is_int = false;
      advance(lex);
      if (peek(lex) == '+' || peek(lex) == '-') advance(lex);
      while (isdigit(peek(lex))) advance(lex);
    }
  }
  n = lex->pos - begin;
  if (n >= sizeof(tmp)) {
    return make_error(lex, start, "malformed number");
  }
  memcpy(tmp, lex->src + begin, n);
  tmp[n] = '\0';
  tok.number_val = strtod(tmp, &endptr);
  if (endptr == NULL || *endptr != '\0') {
    return make_error(lex, start, "malformed number");
  }
  tok.kind = SORA_TOK_NUMBER;
  tok.number_is_int = is_int;
  tok.span.start = start;
  tok.span.end = current_loc(lex);
  tok.lexeme.data = lex->src + begin;
  tok.lexeme.len = n;
  return tok;
}

SoraToken sora_lexer_next(SoraLexer *lex) {
  for (;;) {
    int c = peek(lex);
    /* Skip whitespace */
    while (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v') {
      advance(lex);
      c = peek(lex);
    }
    /* Skip comments (-- or --[=[ ... ]=]) */
    if (c == '-' && peek_at(lex, 1) == '-') {
      SoraLoc cstart = current_loc(lex);
      int level;
      advance(lex);
      advance(lex);
      level = check_long_bracket(lex);
      if (level >= 0) {
        if (!skip_long_bracket(lex, level, false, NULL))
          return make_error(lex, cstart, "unfinished long comment");
      } else {
        while (peek(lex) != -1 && peek(lex) != '\n') advance(lex);
      }
      continue;
    }
    break;
  }

  {
    SoraLoc start = current_loc(lex);
    int c = peek(lex);
    SoraToken tok;
    memset(&tok, 0, sizeof(tok));
    tok.span.start = start;

    if (c == -1) {
      tok.kind = SORA_TOK_EOF;
      tok.span.end = start;
      return tok;
    }

    /* Identifier or keyword */
    if (isalpha(c) || c == '_') {
      size_t begin = lex->pos;
      while (isalnum(peek(lex)) || peek(lex) == '_') advance(lex);
      tok.lexeme.data = lex->src + begin;
      tok.lexeme.len = lex->pos - begin;
      tok.kind = lookup_keyword(tok.lexeme.data, tok.lexeme.len);
      tok.span.end = current_loc(lex);
      return tok;
    }

    /* Number */
    if (isdigit(c) || (c == '.' && isdigit(peek_at(lex, 1)))) {
      return read_number(lex, start);
    }

    /* Short string */
    if (c == '"' || c == '\'') {
      return read_string(lex, start, c);
    }

    /* Long string or '[' */
    if (c == '[') {
      int level = check_long_bracket(lex);
      if (level >= 0) {
        SoraStr s;
        if (!skip_long_bracket(lex, level, true, &s))
          return make_error(lex, start, "unfinished long string");
        tok.kind = SORA_TOK_STRING;
        tok.lexeme = s;
        tok.span.end = current_loc(lex);
        return tok;
      }
      advance(lex);
      tok.kind = SORA_TOK_LBRACKET;
      tok.span.end = current_loc(lex);
      return tok;
    }

    /* Multi-char & single-char operators */
    advance(lex);
    switch (c) {
      case '(': tok.kind = SORA_TOK_LPAREN; break;
      case ')': tok.kind = SORA_TOK_RPAREN; break;
      case '{': tok.kind = SORA_TOK_LBRACE; break;
      case '}': tok.kind = SORA_TOK_RBRACE; break;
      case ']': tok.kind = SORA_TOK_RBRACKET; break;
      case ':': tok.kind = SORA_TOK_COLON; break;
      case ',': tok.kind = SORA_TOK_COMMA; break;
      case ';': tok.kind = SORA_TOK_SEMI; break;
      case '+':
        if (peek(lex) == '=') { advance(lex); tok.kind = SORA_TOK_PLUS_EQ; }
        else tok.kind = SORA_TOK_PLUS;
        break;
      case '-':
        if (peek(lex) == '=') { advance(lex); tok.kind = SORA_TOK_MINUS_EQ; }
        else tok.kind = SORA_TOK_MINUS;
        break;
      case '/':
        if (peek(lex) == '=') { advance(lex); tok.kind = SORA_TOK_SLASH_EQ; }
        else tok.kind = SORA_TOK_SLASH;
        break;
      case '%':
        if (peek(lex) == '=') { advance(lex); tok.kind = SORA_TOK_PERCENT_EQ; }
        else tok.kind = SORA_TOK_PERCENT;
        break;
      case '^':
        if (peek(lex) == '=') { advance(lex); tok.kind = SORA_TOK_CARET_EQ; }
        else tok.kind = SORA_TOK_CARET;
        break;
      case '&':
        if (peek(lex) == '=') { advance(lex); tok.kind = SORA_TOK_AMP_EQ; }
        else tok.kind = SORA_TOK_AMP;
        break;
      case '|':
        if (peek(lex) == '=') { advance(lex); tok.kind = SORA_TOK_PIPE_EQ; }
        else tok.kind = SORA_TOK_PIPE;
        break;
      case '~': tok.kind = SORA_TOK_TILDE; break;
      case '#': tok.kind = SORA_TOK_HASH; break;
      case '?': tok.kind = SORA_TOK_QUESTION; break;
      case '*':
        if (peek(lex) == '*') {
          advance(lex);
          if (peek(lex) == '=') { advance(lex); tok.kind = SORA_TOK_POW_EQ; }
          else tok.kind = SORA_TOK_POW;
        } else if (peek(lex) == '=') {
          advance(lex);
          tok.kind = SORA_TOK_STAR_EQ;
        } else {
          tok.kind = SORA_TOK_STAR;
        }
        break;
      case '=':
        if (peek(lex) == '=') { advance(lex); tok.kind = SORA_TOK_EQ; }
        else if (peek(lex) == '>') { advance(lex); tok.kind = SORA_TOK_FAT_ARROW; }
        else tok.kind = SORA_TOK_ASSIGN;
        break;
      case '!':
        if (peek(lex) == '=') { advance(lex); tok.kind = SORA_TOK_NE; }
        else return make_error(lex, start, "unexpected '!' (use 'not' or '!=')");
        break;
      case '<':
        if (peek(lex) == '=') { advance(lex); tok.kind = SORA_TOK_LE; }
        else if (peek(lex) == '<') {
          advance(lex);
          if (peek(lex) == '=') { advance(lex); tok.kind = SORA_TOK_SHL_EQ; }
          else tok.kind = SORA_TOK_SHL;
        }
        else tok.kind = SORA_TOK_LT;
        break;
      case '>':
        if (peek(lex) == '=') { advance(lex); tok.kind = SORA_TOK_GE; }
        else if (peek(lex) == '>') {
          advance(lex);
          if (peek(lex) == '=') { advance(lex); tok.kind = SORA_TOK_SHR_EQ; }
          else tok.kind = SORA_TOK_SHR;
        }
        else tok.kind = SORA_TOK_GT;
        break;
      case '.':
        if (peek(lex) == '.') {
          advance(lex);
          if (peek(lex) == '.') { advance(lex); tok.kind = SORA_TOK_DOTS; }
          else if (peek(lex) == '=') { advance(lex); tok.kind = SORA_TOK_CONCAT_EQ; }
          else tok.kind = SORA_TOK_CONCAT;
        } else {
          tok.kind = SORA_TOK_DOT;
        }
        break;
      default:
        return make_error(lex, start, "unexpected character");
    }
    tok.span.end = current_loc(lex);
    return tok;
  }
}

const char *sora_token_kind_name(SoraTokenKind kind) {
  switch (kind) {
    case SORA_TOK_EOF:       return "<eof>";
    case SORA_TOK_ERROR:     return "<error>";
    case SORA_TOK_IDENT:     return "<ident>";
    case SORA_TOK_NUMBER:    return "<number>";
    case SORA_TOK_STRING:    return "<string>";
    case SORA_TOK_AND:       return "and";
    case SORA_TOK_BREAK:     return "break";
    case SORA_TOK_CONST:     return "const";
    case SORA_TOK_CONTINUE:  return "continue";
    case SORA_TOK_ELSE:      return "else";
    case SORA_TOK_ENUM:      return "enum";
    case SORA_TOK_FALSE:     return "false";
    case SORA_TOK_FOR:       return "for";
    case SORA_TOK_FUNCTION:  return "function";
    case SORA_TOK_IF:        return "if";
    case SORA_TOK_IN:        return "in";
    case SORA_TOK_LOCAL:     return "local";
    case SORA_TOK_MATCH:     return "match";
    case SORA_TOK_NIL:       return "nil";
    case SORA_TOK_NOT:       return "not";
    case SORA_TOK_OR:        return "or";
    case SORA_TOK_PUBLIC:    return "public";
    case SORA_TOK_RETURN:    return "return";
    case SORA_TOK_TRUE:      return "true";
    case SORA_TOK_WHILE:     return "while";
    case SORA_TOK_CONCAT:    return "..";
    case SORA_TOK_DOTS:      return "...";
    case SORA_TOK_EQ:        return "==";
    case SORA_TOK_NE:        return "!=";
    case SORA_TOK_LE:        return "<=";
    case SORA_TOK_GE:        return ">=";
    case SORA_TOK_POW:       return "**";
    case SORA_TOK_SHL:       return "<<";
    case SORA_TOK_SHR:       return ">>";
    case SORA_TOK_FAT_ARROW: return "=>";
    case SORA_TOK_PLUS_EQ:   return "+=";
    case SORA_TOK_MINUS_EQ:  return "-=";
    case SORA_TOK_STAR_EQ:   return "*=";
    case SORA_TOK_SLASH_EQ:  return "/=";
    case SORA_TOK_PERCENT_EQ:return "%=";
    case SORA_TOK_POW_EQ:    return "**=";
    case SORA_TOK_AMP_EQ:    return "&=";
    case SORA_TOK_PIPE_EQ:   return "|=";
    case SORA_TOK_CARET_EQ:  return "^=";
    case SORA_TOK_SHL_EQ:    return "<<=";
    case SORA_TOK_SHR_EQ:    return ">>=";
    case SORA_TOK_CONCAT_EQ: return "..=";
    case SORA_TOK_LPAREN:    return "(";
    case SORA_TOK_RPAREN:    return ")";
    case SORA_TOK_LBRACE:    return "{";
    case SORA_TOK_RBRACE:    return "}";
    case SORA_TOK_LBRACKET:  return "[";
    case SORA_TOK_RBRACKET:  return "]";
    case SORA_TOK_DOT:       return ".";
    case SORA_TOK_COLON:     return ":";
    case SORA_TOK_COMMA:     return ",";
    case SORA_TOK_SEMI:      return ";";
    case SORA_TOK_ASSIGN:    return "=";
    case SORA_TOK_PLUS:      return "+";
    case SORA_TOK_MINUS:     return "-";
    case SORA_TOK_STAR:      return "*";
    case SORA_TOK_SLASH:     return "/";
    case SORA_TOK_PERCENT:   return "%";
    case SORA_TOK_CARET:     return "^";
    case SORA_TOK_AMP:       return "&";
    case SORA_TOK_PIPE:      return "|";
    case SORA_TOK_TILDE:     return "~";
    case SORA_TOK_HASH:      return "#";
    case SORA_TOK_LT:        return "<";
    case SORA_TOK_GT:        return ">";
    case SORA_TOK_QUESTION:  return "?";
  }
  return "?";
}
