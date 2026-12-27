/*
** Sora Static Type Checker (analysis/)
** Go-style gradual type checking with `any` fallback.
** Depends ONLY on ast/ (zero VM/GC dependency).
*/

#ifndef SORA_ANALYSIS_TYPECHECK_H
#define SORA_ANALYSIS_TYPECHECK_H

#include "ast/ast.h"

#include <stdbool.h>

typedef struct SoraTypeError {
  bool has_error;
  SoraLoc loc;
  char message[256];
} SoraTypeError;

/*
** Type-check a parsed Sora AST program.
** Returns true if valid; returns false and populates out_error on type error.
*/
bool sora_typecheck(const SoraAstProgram *program, SoraTypeError *out_error);

#endif /* SORA_ANALYSIS_TYPECHECK_H */
