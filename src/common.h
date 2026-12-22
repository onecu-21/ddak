#pragma once
#include <string>
#include <vector>
#include <stdexcept>

struct Pos { int file = 0; int line = 0; int col = 0; };

struct CompileError : std::runtime_error {
    Pos pos;
    CompileError(Pos p, const std::string& m) : std::runtime_error(m), pos(p) {}
};

[[noreturn]] inline void fail(Pos p, const std::string& m) { throw CompileError(p, m); }
