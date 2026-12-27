/*
** Sora AST Parser - Parses Sora source code into a SoraAstProgram
*/

#ifndef SORA_AST_PARSER_H
#define SORA_AST_PARSER_H

#include "ast/ast.h"

typedef struct SoraAstError {
  bool has_error;
  SoraLoc loc;
  char message[256];
} SoraAstError;

/*
** Parses source text into `out_program`.
** Returns true on success; on failure returns false and populates `out_error`.
** Caller must call sora_ast_program_free(out_program) when done.
*/
bool sora_ast_parse(const char *source, size_t len, const char *source_name,
                    SoraAstProgram *out_program, SoraAstError *out_error);

#endif /* SORA_AST_PARSER_H */
