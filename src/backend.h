#pragma once
#include "compiler.h"
#include <string>
void enableJit();
int buildNative(Compiled& c, const std::string& out);
