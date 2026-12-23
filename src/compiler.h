#pragma once
#include "common.h"
#include "ffi.h"
struct Compiled { Program* prog; FFI* ffi = nullptr; int ffiCount = 0; };
struct SourceFiles { std::vector<std::string> names, texts; };
extern SourceFiles gSources;  // for diagnostics, filled while compiling
Compiled compileFile(const std::string& path, bool rewind, bool checkOnly = false);  // checkOnly: a module without main is fine
