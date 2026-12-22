#pragma once
#include "ast.h"
#include "lexer.h"

Unit parse(const std::vector<Token>& toks, bool prelude = false);
