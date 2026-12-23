#pragma once
#include "runtime.h"
// C/C++ interop, implemented by the clang plugin and loaded only when a program imports C or C++ headers.
struct FType { K k = K::Void; std::string name; K elem = K::Void; int bits = 0; bool uns = false; };  // bits, uns: of the integer or the vector's elements
struct FFI {
    virtual ~FFI() = default;
    virtual bool include(const std::string& line, std::string& err) = 0;
    virtual bool probe(const std::string& expr, FType& out, std::string& err) = 0;
    virtual bool probeType(const std::string& type, FType& out, std::string& err) = 0;
    virtual bool compile(const std::string& src, int count, std::string& err) = 0;  // registers "ffi:N"
};
FFI* loadFFI(const std::vector<std::string>& links, const std::string& dir);
extern const char* ffiPreamble;
