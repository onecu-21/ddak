#pragma once
#include "common.h"

enum class Tk { End, Ident, Int, Float, Str, Char, Punct };

struct Token {
    Tk kind = Tk::End;
    std::string text;
    Pos pos;
    bool is(const char* s) const { return (kind == Tk::Punct || kind == Tk::Ident) && text == s; }
};

std::vector<Token> lex(const std::string& src, int fileId);
