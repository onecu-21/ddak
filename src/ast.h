#pragma once
#include "common.h"
#include <memory>

struct TypeNode;
struct Expr;
struct Stmt;
using TypeP = std::shared_ptr<TypeNode>;
using ExprP = std::shared_ptr<Expr>;
using StmtP = std::shared_ptr<Stmt>;

struct TypeNode {
    Pos pos;
    std::string name;          // "int", "vector", "geo::Point", "std::regex"
    std::vector<TypeP> args;   // <...>
    int pointer = 0;
    bool ref = false;
    bool isConst = false;
};

struct Param { TypeP type; std::string name; Pos pos; };

enum class Ex {
    Int, Float, Str, Char, Bool, Null, Name,
    Unary,      // op, a[0]
    Postfix,    // ++ --
    Binary,     // op, a[0], a[1]
    Assign,     // op, a[0], a[1]
    Ternary,    // a[0] ? a[1] : a[2]
    Call,       // a[0] callee, a[1..] args
    Index,      // a[0][a[1]]
    Member,     // a[0].name   (arrow: ->)
    New,        // type, a = args, braces
    Init,       // {a...}  optional type for Name{...}
    Lambda,     // params, body, capture
    Fmt         // a[0] : format (cout only)
};

struct Expr {
    Ex kind;
    Pos pos;
    std::string text;
    std::vector<ExprP> a;
    TypeP type;
    bool arrow = false;
    bool braces = false;
    // lambda
    std::vector<Param> params;
    StmtP body;
    char capture = 0;  // '=', '&', 0
    TypeP retType;
};

enum class St {
    Block, Decls, Var, Expr, If, While, DoWhile, For, RangeFor, Return, Break, Continue,
    Go, Send, Select, Input, Binding
};

struct SelectCase {
    Pos pos;
    bool isDefault = false;
    bool isSend = false;
    ExprP chan, value;
    TypeP declType;     // case auto x = <-ch
    std::string name;   // case x = <-ch
    StmtP body;
};

struct Stmt {
    St kind;
    Pos pos;
    std::vector<StmtP> body;          // Block, Decls
    ExprP expr, expr2, step;          // condition, init values
    StmtP init, then, other;
    StmtP cond;                       // variable declared in the condition: while (int k = next())
    TypeP type;
    std::string name;
    std::vector<std::string> names;   // structured binding
    std::vector<ExprP> args;          // ctor args / input size
    bool hasCtor = false;
    bool watch = false;
    std::vector<SelectCase> cases;
};

struct Example { Pos pos; std::vector<ExprP> args; ExprP expect; };

struct FuncDecl {
    Pos pos;
    std::string name;
    TypeP ret;
    std::vector<Param> params;
    StmtP body;
    bool memo = false;
    bool isPrivate = false;
    std::vector<Example> examples;
};

struct StructDecl {
    Pos pos;
    std::string name;
    bool isPrivate = false;
    bool isNative = false;       // only in built-in module preludes
    std::string base;
    std::vector<Param> fields;
    std::vector<std::shared_ptr<FuncDecl>> methods;
};

struct Import {
    Pos pos;
    std::string path;     // module name or file path
    std::string alias;
    std::string link;
    bool quoted = false;
    bool angled = false;
};

struct Unit {
    std::vector<Import> imports;
    std::vector<std::shared_ptr<StructDecl>> structs;
    std::vector<std::shared_ptr<FuncDecl>> funcs;
    std::vector<std::pair<StmtP, bool>> globals;  // Var stmt, isPrivate
};
