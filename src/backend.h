#pragma once
#include "compiler.h"
#include <string>
void enableJit();
void compileAll();  // after initProgram; does something only when the tests ask for it
int buildNative(Compiled& c, const std::string& out);
