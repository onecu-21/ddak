#include "parser.h"
#include <algorithm>
#include <cstdint>
#include <utility>
#include <map>
#include <set>

namespace {

struct Parser {
    std::vector<Token> t;
    size_t p = 0;
    bool prelude = false;  // built-in module declarations: bodyless functions are natives

    std::vector<std::pair<size_t, Token>> split;  // '>>' tokens turned into '>', to undo a failed lookahead
    void rewind(size_t to, size_t mark) {
        p = to;
        for (; split.size() > mark; split.pop_back()) t[split.back().first] = split.back().second;
    }

    const Token& cur() const { return t[p]; }
    const Token& peek(int n = 1) const { return t[std::min(p + n, t.size() - 1)]; }
    Token next() { Token x = t[p]; if (p + 1 < t.size()) p++; return x; }
    bool accept(const char* s) { if (cur().is(s)) { next(); return true; } return false; }
    Token expect(const char* s) {
        if (!cur().is(s)) {
            std::string got = cur().kind == Tk::End ? "파일 끝" : "'" + cur().text + "'";
            Pos at = cur().pos;
            // 세미콜론 누락은 앞 토큰 뒤를 가리킨다
            if (std::string(s) == ";" && p > 0 && t[p - 1].pos.line != at.line) {
                at = t[p - 1].pos;
                at.col += (int)t[p - 1].text.size();
                fail(at, "';'가 빠졌습니다");
            }
            fail(at, std::string("'") + s + "'가 필요한데 " + got + "이(가) 있습니다");
        }
        return next();
    }
    std::string ident(const char* what) {
        static const std::set<std::string> kw = {"if", "else", "while", "for", "return", "break", "continue", "struct",
            "new", "true", "false", "nullptr", "import", "go", "select", "case", "default", "do", "switch", "enum", "operator", "using", "typedef"};
        if (cur().kind != Tk::Ident || kw.count(cur().text)) fail(cur().pos, std::string(what) + " 이름이 필요합니다");
        return next().text;
    }
    void expectClose() {  // generic '>' which may be part of '>>'
        if (cur().is(">")) { next(); return; }
        if (cur().is(">>")) { split.push_back({p, t[p]}); t[p].text = ">"; t[p].pos.col++; return; }
        fail(cur().pos, "'>'가 필요합니다");
    }

    // ---- types ----
    static bool isNumWord(const Token& t) {
        static const std::set<std::string> w = {"unsigned", "signed", "long", "short", "int", "char", "double"};
        return t.kind == Tk::Ident && w.count(t.text);
    }
    std::string numType(bool& isConst) {  // unsigned long long int, long, short ...
        bool uns = false, sgn = false;
        int longs = 0;
        std::string base;
        Pos pos = cur().pos;
        while (true) {
            if (isNumWord(cur())) {
                std::string w = next().text;
                if (w == "unsigned") uns = true;
                else if (w == "signed") sgn = true;
                else if (w == "long") longs++;
                else if (w == "short") base = "short";
                else if (w != "int" || base.empty()) base = w;
            } else if (cur().is("const")) { next(); isConst = true; }
            else break;
        }
        if (base == "double") { if (uns || sgn) fail(pos, "unsigned double은 없습니다"); return "double"; }
        if (base == "char") return uns ? "unsigned char" : "char";
        std::string n = longs > 1 ? "long long" : longs ? "long" : base == "short" ? "short" : "int";
        return uns ? "unsigned " + n : n;
    }
    std::set<std::string> typeNames;  // enums and aliases of this file, so (Name)x reads as a cast
    void scanTypes() {
        for (size_t i = 0; i + 2 < t.size(); i++) {
            if (t[i].is("using") && t[i + 2].is("=")) typeNames.insert(t[i + 1].text);
            else if (t[i].is("enum")) typeNames.insert(t[i + 1].is("class") || t[i + 1].is("struct") ? t[i + 2].text : t[i + 1].text);
            else if (t[i].is("typedef")) { size_t j = i; while (j + 1 < t.size() && !t[j + 1].is(";")) j++; if (t[j].kind == Tk::Ident) typeNames.insert(t[j].text); }
        }
    }
    bool atCast() {  // after '(': a type that can only be a type, then ')'
        static const std::set<std::string> known = {"bool", "float", "bigint", "string", "size_t", "ptrdiff_t", "int8_t", "int16_t", "int32_t", "int64_t", "uint8_t", "uint16_t", "uint32_t", "uint64_t"};
        size_t k = p;
        while (isNumWord(t[k])) k++;
        if (k > p) return t[k].is(")");
        std::string n = cur().text;
        if (cur().is("std") && peek().is("::")) { k += 2; n = t[k].text; }
        // number is also a likely variable name, so (number) - 1 stays a subtraction
        if (n == "number" && !typeNames.count(n) && k + 2 < t.size()) { auto& x = t[k + 2]; return t[k + 1].is(")") && (x.kind == Tk::Ident || x.kind == Tk::Int || x.kind == Tk::Float || x.kind == Tk::Str || x.is("(")); }
        return cur().kind == Tk::Ident && (known.count(n) || typeNames.count(n)) && t[std::min(k + 1, t.size() - 1)].is(")");
    }
    ExprP castTo(TypeP ty, ExprP x, Pos pos) {
        auto e = mk(Ex::Init, pos);
        e->type = ty;
        e->a = {x};
        return e;
    }
    // ---- modules: os.read(...) is os::read(...) unless a variable of that name was declared before ----
    std::set<std::string> mods, locals, fields, globals;
    std::string guiName;
    bool inFunc = false;
    bool picks(size_t i) const {  // import a, b@module;
        while (i < t.size() && !t[i].is(";") && !t[i].is("@")) i++;
        return i < t.size() && t[i].is("@");
    }
    void scanImports() {
        for (size_t i = 0; i + 2 < t.size(); i++) {
            if (!t[i].is("import")) continue;
            bool as = t[i + 2].is("as") && i + 3 < t.size();
            if (picks(i)) {
                for (size_t k = i; k + 1 < t.size() && !t[k].is(";"); k++) if (t[k].is("@") && t[k + 1].is("python")) mods.insert("python");
                continue;
            }
            if (t[i + 1].kind == Tk::Ident) {
                std::string n = as ? t[i + 3].text : t[i + 1].text;
                mods.insert(n);
                if (t[i + 1].text == "gui") guiName = n;
            } else if (t[i + 1].kind == Tk::Str && as) mods.insert(t[i + 3].text);
        }
    }
    std::string declare(const std::string& n) { (inFunc ? locals : globals).insert(n); return n; }
    bool isModule(const std::string& n) const { return mods.count(n) && !locals.count(n) && !fields.count(n) && !globals.count(n); }
    // After the first part of a name: is there another one?
    bool scope(const std::string& n) { if (!cur().is("::") && !(cur().is(".") && isModule(n))) return false; next(); return true; }
    TypeP type() {
        auto ty = std::make_shared<TypeNode>();
        ty->pos = cur().pos;
        while (cur().is("const") || cur().is("constexpr")) { next(); ty->isConst = true; }
        if (cur().kind != Tk::Ident) fail(cur().pos, "타입이 필요합니다");
        if (cur().is("decltype")) fail(cur().pos, "decltype은 없습니다. 비교 함수라면 bool operator()(...)가 있는 struct를 쓰세요");
        std::string n = isNumWord(cur()) ? numType(ty->isConst) : next().text;
        while (scope(n)) n += "::" + ident("타입");
        ty->name = n;
        if (cur().is("<")) {
            next();
            if (!cur().is(">") && !cur().is(">>")) do {
                ty->args.push_back(type());
            } while (accept(","));
            expectClose();
            while (cur().is("::")) { next(); ty->name += "::" + ident("타입"); }
        }
        if (accept("const")) ty->isConst = true;
        while (true) {
            if (accept("*")) ty->pointer++;
            else if (accept("&")) ty->ref = true;
            else break;
        }
        return ty;
    }

    // ---- expressions ----
    ExprP mk(Ex k, Pos pos) { auto e = std::make_shared<Expr>(); e->kind = k; e->pos = pos; return e; }
    ExprP bin(const std::string& op, ExprP l, ExprP r, Pos pos) {
        auto e = mk(Ex::Binary, pos); e->text = op; e->a = {l, r}; return e;
    }
    static int prec(const std::string& o) {
        if (o == "||") return 1;
        if (o == "&&") return 2;
        if (o == "|") return 3;
        if (o == "^") return 4;
        if (o == "&") return 5;
        if (o == "==" || o == "!=") return 6;
        if (o == "<" || o == "<=" || o == ">" || o == ">=" || o == "<-") return 7;
        if (o == "<<" || o == ">>") return 8;
        if (o == "+" || o == "-") return 9;
        if (o == "*" || o == "/" || o == "%") return 10;
        return 0;
    }
    ExprP expr() {
        ExprP e = assign();
        while (cur().is(",")) {
            Pos pos = next().pos;
            e = bin(",", e, assign(), pos);
        }
        return e;
    }
    ExprP assign() {
        ExprP l = ternary();
        static const std::set<std::string> ops = {"=", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "<<=", ">>="};
        if (cur().kind == Tk::Punct && ops.count(cur().text)) {
            Token o = next();
            auto e = mk(Ex::Assign, o.pos);
            e->text = o.text;
            e->a = {l, cur().is("{") ? initList() : assign()};
            return e;
        }
        return l;
    }
    ExprP ternary() {
        ExprP c = binary(1);
        if (cur().is("?")) {
            Pos pos = next().pos;
            auto e = mk(Ex::Ternary, pos);
            ExprP a = expr();
            expect(":");
            e->a = {c, a, assign()};
            return e;
        }
        return c;
    }
    ExprP binary(int minPrec) {
        ExprP l = unary();
        while (cur().kind == Tk::Punct) {
            int pr = prec(cur().text);
            if (pr == 0 || pr < minPrec) break;
            Token o = next();
            ExprP root = l;
            while (root->kind == Ex::Binary && (root->text == "<<")) root = root->a[0];
            bool stream = o.text == "<<" && root->kind == Ex::Name && (root->text == "cout" || root->text == "cerr");
            ExprP r = binary(pr + 1);
            if (stream && cur().is(":") && (peek().is(".") || peek().kind == Tk::Int || peek().kind == Tk::Float)) {
                auto f = mk(Ex::Fmt, next().pos);
                while (cur().kind == Tk::Int || cur().kind == Tk::Float || cur().is(".")) f->text += next().text;
                f->a = {r};
                r = f;
            }
            l = bin(o.text, l, r, o.pos);
        }
        return l;
    }
    ExprP unary() {
        const Token& c = cur();
        if (c.kind == Tk::Punct && (c.text == "!" || c.text == "-" || c.text == "+" || c.text == "~" || c.text == "*" ||
                                    c.text == "&" || c.text == "++" || c.text == "--" || c.text == "<-")) {
            Token o = next();
            auto e = mk(Ex::Unary, o.pos);
            e->text = o.text;
            e->a = {unary()};
            return e;
        }
        return postfix();
    }
    std::vector<ExprP> argList(const char* close) {
        std::vector<ExprP> v;
        while (!cur().is(close)) {
            v.push_back(cur().is("{") ? initList() : assign());
            if (!accept(",")) break;
        }
        expect(close);
        return v;
    }
    ExprP initList() {
        auto e = mk(Ex::Init, cur().pos);
        expect("{");
        e->a = argList("}");
        return e;
    }
    // What is in [ ]: an expression, or for arrays of numddak and sycl also slices and several of them
    ExprP index() {
        ExprP all;
        while (true) {
            Pos pos = cur().pos;
            auto s = mk(Ex::Slice, pos);
            ExprP x;
            if (!cur().is(":") && !cur().is("::")) x = assign();
            if (cur().is(":") || cur().is("::")) {
                if (x) { s->a.push_back(x); s->text += "f"; }
                bool two = next().text == "::";
                auto part = [&](const char* t) { if (!cur().is(":") && !cur().is(",") && !cur().is("]")) { s->a.push_back(assign()); s->text += t; } };
                if (!two) { part("t"); two = accept(":"); }
                if (two) part("s");
                x = s;
            }
            all = all ? bin(",", all, x, pos) : x;
            if (!cur().is(",")) return all;
            next();
        }
    }
    ExprP postfix() {
        ExprP e = primary();
        while (true) {
            if (cur().is("(")) {
                auto c = mk(Ex::Call, next().pos);
                c->a = {e};
                for (auto& x : argList(")")) c->a.push_back(x);
                e = c;
            } else if (cur().is("[")) {
                auto c = mk(Ex::Index, next().pos);
                c->a = {e, index()};
                expect("]");
                e = c;
            } else if (cur().is(".") || (cur().is("->") && p != rangeArrow)) {
                Token o = next();
                auto c = mk(Ex::Member, cur().pos);
                c->arrow = o.text == "->";
                c->text = cur().kind == Tk::Ident ? next().text : ident("멤버");  // no keyword can follow here
                c->a = {e};
                e = c;
            } else if (cur().is("++") || cur().is("--")) {
                Token o = next();
                auto c = mk(Ex::Postfix, o.pos);
                c->text = o.text;
                c->a = {e};
                e = c;
            } else break;
        }
        return e;
    }
    ExprP lambda() {
        auto e = mk(Ex::Lambda, cur().pos);
        expect("[");
        if (accept("=")) e->capture = '=';
        else if (accept("&")) e->capture = '&';
        expect("]");
        if (accept("(")) {
            while (!cur().is(")")) {
                Param pa;
                pa.type = type();
                pa.pos = cur().pos;
                pa.name = declare(ident("매개변수"));
                e->params.push_back(pa);
                if (!accept(",")) break;
            }
            expect(")");
        }
        if (accept("->")) e->retType = type();
        e->body = block();
        return e;
    }
    ExprP primary() {
        Token c = cur();
        if (c.kind == Tk::Int || c.kind == Tk::Float || c.kind == Tk::Str || c.kind == Tk::Char) {
            next();
            auto e = mk(c.kind == Tk::Int ? Ex::Int : c.kind == Tk::Float ? Ex::Float : c.kind == Tk::Str ? Ex::Str : Ex::Char, c.pos);
            e->text = c.text;
            if (c.kind == Tk::Str) while (cur().kind == Tk::Str) e->text += next().text;
            return e;
        }
        if (c.is("(")) {
            next();
            if (atCast()) {  // (int)x
                TypeP ty = type();
                expect(")");
                return castTo(ty, unary(), c.pos);
            }
            ExprP e = expr();
            expect(")");
            return e;
        }
        if (c.is("[")) return lambda();
        if (c.is("{")) return initList();
        if (c.is("true") || c.is("false")) { next(); auto e = mk(Ex::Bool, c.pos); e->text = c.text; return e; }
        if (c.is("nullptr")) { next(); return mk(Ex::Null, c.pos); }
        if (c.is("new")) {
            next();
            auto e = mk(Ex::New, c.pos);
            auto ty = std::make_shared<TypeNode>();
            ty->pos = cur().pos;
            ty->name = ident("타입");
            if (ty->name == guiName && !guiName.empty()) fail(ty->pos, "gui는 new 없이 씁니다. 예: " + guiName + ".button(\"확인\") { ... }  예전 방식은 import qt;");
            while (scope(ty->name)) ty->name += "::" + ident("타입");
            e->type = ty;
            if (accept("{")) { e->braces = true; e->a = argList("}"); }
            else if (accept("(")) e->a = argList(")");
            return e;
        }
        if (c.kind == Tk::Ident) {
            if ((c.is("static_cast") || (c.is("std") && peek().is("::") && peek(2).is("static_cast"))) && peek().is("<")) {
                next(); next();
                TypeP ty = type();
                expectClose();
                expect("(");
                ExprP x = expr();
                expect(")");
                return castTo(ty, x, c.pos);
            }
            static const std::set<std::string> generic = {"set", "unordered_set", "unordered_map", "deque", "stack", "queue", "priority_queue", "pair", "greater", "less"};
            size_t at = c.is("std") && peek().is("::") ? 2 : 0;
            if (generic.count(peek((int)at).text) && peek((int)at + 1).is("<")) {
                size_t save = p, mark = split.size();
                try {
                    TypeP ty = type();
                    if (cur().is("(") || cur().is("{")) {
                        auto e = mk(Ex::Init, c.pos);
                        e->type = ty;
                        e->braces = cur().is("{");
                        next();
                        e->a = argList(e->braces ? "}" : ")");
                        return e;
                    }
                } catch (CompileError&) {}
                rewind(save, mark);  // a variable called `set` compared with something
            }
            // vector<int>{...} / vector<int>(n)
            if ((c.text == "vector" || c.text == "map" || c.text == "channel") && peek().is("<")) {
                auto ty = type();
                auto e = mk(Ex::Init, c.pos);
                e->type = ty;
                if (accept("{")) { e->braces = true; e->a = argList("}"); }
                else { expect("("); e->a = argList(")"); }
                return e;
            }
            auto e = mk(Ex::Name, c.pos);
            e->text = ident("변수");
            if (atWidget(-1)) fail(c.pos, e->text + "." + peek().text + "은(는) 값이 아니라 한 문장으로 씁니다. 예: " + e->text + ".button(\"확인\") { ... }");
            while (scope(e->text)) e->text += "::" + ident("이름");
            if (cur().is("{") && noBrace == 0) {
                auto init = initList();
                init->type = std::make_shared<TypeNode>();
                init->type->name = e->text;
                init->type->pos = e->pos;
                init->braces = true;
                return init;
            }
            return e;
        }
        fail(c.pos, c.kind == Tk::End ? "코드가 중간에 끝났습니다" : "여기에 '" + c.text + "'는 올 수 없습니다");
    }
    int noBrace = 0;
    size_t rangeArrow = SIZE_MAX;  // the token -> of for (a -> b), which is not a member access

    // ---- statements ----
    StmtP mks(St k, Pos pos) { auto s = std::make_shared<Stmt>(); s->kind = k; s->pos = pos; return s; }
    StmtP block() {
        auto s = mks(St::Block, cur().pos);
        expect("{");
        while (!cur().is("}")) {
            if (cur().kind == Tk::End) fail(s->pos, "'{'가 닫히지 않았습니다");
            s->body.push_back(statement());
        }
        next();
        return s;
    }
    bool looksLikeDecl() {
        if (cur().kind != Tk::Ident) return false;
        static const std::set<std::string> builtin = {"int", "double", "float", "bool", "char", "string", "auto", "void",
            "vector", "map", "channel", "long", "short", "signed", "const", "constexpr", "wait_group", "mutex", "unsigned"};
        if (builtin.count(cur().text)) return !(peek().is("::") || peek().is("("));
        static const std::set<std::string> kw = {"if", "else", "while", "for", "return", "break", "continue", "new",
            "true", "false", "nullptr", "go", "select", "do", "delete"};
        if (kw.count(cur().text)) return false;
        size_t save = p, mark = split.size();
        bool ok = false;
        try {
            type();
            if (cur().kind == Tk::Ident) {
                const Token& n = peek();
                ok = n.is("=") || n.is(";") || n.is("(") || n.is(",") || n.is("{") || n.is(":") || n.is("[");
            }
        } catch (CompileError&) {}
        rewind(save, mark);
        return ok;
    }
    // one or more declarators sharing a base type
    StmtP varDecl(bool watch) {
        auto first = type();
        auto group = mks(St::Decls, first->pos);
        if (first->name == "auto" && cur().is("[")) {  // auto [k, v] = ...
            next();
            auto b = mks(St::Binding, first->pos);
            b->type = first;
            do b->names.push_back(declare(ident("변수"))); while (accept(","));
            expect("]");
            expect("=");
            b->expr = assign();
            return b;
        }
        TypeP ty = first;
        while (true) {
            auto s = mks(St::Var, cur().pos);
            s->type = ty;
            s->watch = watch;
            s->name = declare(ident("변수"));
            if (accept("=")) s->expr = cur().is("{") ? initList() : assign();
            else if (cur().is("(")) { next(); s->args = argList(")"); s->hasCtor = true; }
            else if (cur().is("{")) s->expr = initList();
            else if (cur().is("[")) fail(cur().pos, "C 배열은 없습니다. vector<T> v(n); 를 쓰세요");
            group->body.push_back(s);
            if (!accept(",")) break;
            ty = std::make_shared<TypeNode>(*first);
            ty->pointer = 0;
            ty->ref = false;
            while (true) {
                if (accept("*")) ty->pointer++;
                else if (accept("&")) ty->ref = true;
                else break;
            }
        }
        if (group->body.size() == 1) return group->body[0];
        return group;
    }
    StmtP simple() {  // expression / send / decl without ';'
        if (looksLikeDecl()) return varDecl(false);
        Pos pos = cur().pos;
        ExprP e = expr();
        auto s = mks(St::Expr, pos);
        s->expr = e;
        return s;
    }
    // A condition is an expression or a declaration with an initial value. `if` may start with `init;`.
    void condition(Stmt& s, bool initOk, const char* close = ")") {
        StmtP c = cur().is(";") ? mks(St::Block, cur().pos) : simple();
        if (initOk && accept(";")) { s.init = c; c = simple(); }
        expect(close);
        if (c->kind == St::Expr) { s.expr = c->expr; return; }
        if (c->kind == St::Binding) fail(c->pos, "뒤에 조건이 필요합니다. 예: if (auto [값, err] = f(); err)");
        if (c->kind != St::Var) fail(c->pos, "조건에는 변수를 하나만 선언할 수 있습니다");
        if (!c->expr) fail(c->pos, "조건에 선언한 변수에는 초기값이 필요합니다");
        s.cond = c;
        s.expr = mk(Ex::Name, c->pos);
        s.expr->text = c->name;
    }
    StmtP statement() {
        Token c = cur();
        if (c.is("{")) return block();
        if (c.is(";")) { next(); return mks(St::Block, c.pos); }
        if (c.is("[") && peek().is("[")) {  // [[fallthrough]];
            while (cur().kind != Tk::End && !cur().is("]")) next();
            expect("]");
            expect("]");
            accept(";");
            return mks(St::Block, c.pos);
        }
        if (c.is("using") || c.is("typedef")) { alias(true); return mks(St::Block, c.pos); }
        if (c.is("enum") || c.is("struct") || c.is("class")) fail(c.pos, c.text + "은(는) 함수 밖에 선언하세요");
        if (c.is("switch")) {
            next();
            auto s = mks(St::Switch, c.pos);
            expect("(");
            condition(*s, true);
            s->then = mks(St::Block, cur().pos);
            expect("{");
            while (!accept("}")) {
                if (cur().kind == Tk::End) fail(s->then->pos, "'{'가 닫히지 않았습니다");
                if (cur().is("case") || cur().is("default")) {
                    auto l = mks(St::Case, cur().pos);
                    if (!next().is("default")) l->expr = ternary();
                    expect(":");
                    s->then->body.push_back(l);
                } else {
                    if (s->then->body.empty()) fail(cur().pos, "switch는 case로 시작해야 합니다");
                    s->then->body.push_back(statement());
                }
            }
            return s;
        }
        if (c.is("if")) {
            next();
            auto s = mks(St::If, c.pos);
            expect("(");
            condition(*s, true);
            s->then = statement();
            if (accept("else")) s->other = statement();
            return s;
        }
        if (c.is("while")) {
            next();
            auto s = mks(St::While, c.pos);
            expect("(");
            condition(*s, false);
            s->then = statement();
            return s;
        }
        if (c.is("do")) {
            next();
            auto s = mks(St::DoWhile, c.pos);
            s->then = statement();
            expect("while");
            expect("(");
            s->expr = expr();
            expect(")");
            expect(";");
            return s;
        }
        if (c.is("for")) return forStmt();
        if (atWidget(0)) return widget();
        if (c.is("return")) {
            next();
            auto s = mks(St::Return, c.pos);
            if (!cur().is(";")) s->expr = cur().is("{") ? initList() : expr();
            expect(";");
            return s;
        }
        if (c.is("break") || c.is("continue")) {
            next();
            expect(";");
            return mks(c.text == "break" ? St::Break : St::Continue, c.pos);
        }
        if (c.is("go") && !peek().is("=") && !peek().is("(")) {
            next();
            auto s = mks(St::Go, c.pos);
            s->expr = expr();
            expect(";");
            return s;
        }
        if (c.is("select") && peek().is("{")) return selectStmt();
        if (c.is("delete")) fail(c.pos, "delete는 필요 없습니다. GC가 알아서 정리합니다");
        if (c.is("watch") && peek().kind == Tk::Ident) {
            next();
            auto s = varDecl(true);
            expect(";");
            return s;
        }
        if (c.is("input") && peek().kind == Tk::Ident) {
            next();
            auto s = mks(St::Input, c.pos);
            do {
                auto v = mks(St::Var, cur().pos);
                v->type = type();
                v->name = declare(ident("변수"));
                if (accept("[")) { v->args.push_back(expr()); expect("]"); }
                s->body.push_back(v);
            } while (accept(","));
            expect(";");
            return s;
        }
        StmtP s = simple();
        expect(";");
        return s;
    }
    // ---- gui.button("OK").width(80) { ... } ----
    // The code of a window runs again after everything that happens, and the widgets are brought in line with it (src/gui.cpp).
    static int widgetKind(const std::string& n) {  // 1 a window, 2 holds others, 3 the block is what to do, 4 no block, 0 not a widget
        static const std::map<std::string, int> k = {{"window", 1}, {"row", 2}, {"column", 2}, {"grid", 2}, {"scroll", 2}, {"group", 2},
            {"button", 3}, {"input", 3}, {"textarea", 3}, {"checkbox", 3}, {"select", 3}, {"slider", 3}, {"timer", 3}, {"key", 3},
            {"label", 4}, {"progress", 4}, {"image", 4}, {"space", 4}, {"line", 4}};
        auto it = k.find(n);
        return it == k.end() ? 0 : it->second;
    }
    bool atWidget(int at) {  // at: where the name of the module is, seen from here
        if (guiName.empty() || !isModule(guiName)) return false;
        const Token& g = at < 0 ? t[p - 1] : cur();
        return g.is(guiName.c_str()) && g.kind == Tk::Ident && peek(at + 1).is(".") && widgetKind(peek(at + 2).text);
    }
    ExprP guiCall(const std::string& f, std::vector<ExprP> args, Pos pos) {
        auto n = mk(Ex::Name, pos), e = mk(Ex::Call, pos);
        n->text = guiName + "::" + f;
        e->a = {n};
        e->a.insert(e->a.end(), args.begin(), args.end());
        return e;
    }
    StmtP guiStmt(const std::string& f, std::vector<ExprP> args, Pos pos) { auto s = mks(St::Expr, pos); s->expr = guiCall(f, args, pos); return s; }
    StmtP widget() {
        static const std::set<std::string> looks = {"color", "background", "size", "bold", "width", "height", "tooltip", "enabled", "align", "gap", "padding", "password"};
        Pos pos = next().pos;
        next();
        Pos at = cur().pos;
        std::string n = next().text;
        int kind = widgetKind(n);
        std::vector<ExprP> args;
        if (!cur().is("{") && !cur().is(".")) { expect("("); args = argList(")"); }  // gui.row { ... }
        std::vector<StmtP> mods;
        while (accept(".")) {
            Pos mp = cur().pos;
            std::string m = ident("모양");
            if (!looks.count(m)) {
                std::string all;
                for (auto& l : looks) all += (all.empty() ? "" : ", ") + l;
                fail(mp, "'" + m + "'은(는) 없습니다. 쓸 수 있는 것: " + all);
            }
            expect("(");
            mods.push_back(guiStmt("__" + m, argList(")"), mp));
        }
        ExprP run;
        if (cur().is("{")) {
            if (kind == 4) fail(cur().pos, guiName + "." + n + "에는 { }를 붙일 수 없습니다");
            // Called on the spot, so that `return` only leaves this block.
            auto l = mk(Ex::Lambda, cur().pos);
            l->capture = '&';
            l->body = block();
            run = mk(Ex::Call, l->pos);
            run->a = {l};
        } else if (kind <= 2) fail(cur().pos, guiName + "." + n + "(...) 뒤에는 { }가 필요합니다");
        else expect(";");
        auto body = mks(St::Block, pos), out = mks(St::Block, pos);
        auto add = [](StmtP& b, StmtP s) { b->body.push_back(s); };
        auto runs = [&](StmtP& b) { auto s = mks(St::Expr, pos); s->expr = run; add(b, s); };
        ExprP make = guiCall(n == "select" ? "__select" : n, args, at);
        if (kind == 1) {
            for (auto& m : mods) add(body, m);
            runs(body);
            auto w = mks(St::While, pos);
            w->expr = make;
            w->then = body;
            add(out, guiStmt("__begin", {}, pos));
            add(out, w);
            add(out, guiStmt("__end", {}, pos));
            return out;
        }
        auto site = mk(Ex::Int, pos);
        site->text = std::to_string(((long long)pos.file * 1000000 + pos.line) * 10000 + pos.col) + "ll";
        add(out, guiStmt("__at", {site}, pos));
        if (kind == 3) {
            auto v = mks(St::Var, pos);
            v->type = std::make_shared<TypeNode>();
            v->type->pos = pos;
            v->type->name = "bool";
            v->name = "gui hit";
            v->expr = make;
            add(out, v);
        } else { auto s = mks(St::Expr, pos); s->expr = make; add(out, s); }
        for (auto& m : mods) add(out, m);
        if (kind == 2) { add(out, guiStmt("__open", {}, pos)); runs(out); add(out, guiStmt("__close", {}, pos)); }
        if (kind == 3 && run) {
            add(body, guiStmt("__handler", {}, pos));
            runs(body);
            add(body, guiStmt("__handled", {}, pos));
            auto i = mks(St::If, pos);
            i->expr = mk(Ex::Name, pos);
            i->expr->text = "gui hit";
            i->then = body;
            add(out, i);
        }
        return out;
    }
    StmtP forStmt() {
        Pos pos = next().pos;
        expect("(");
        if (auto r = rangeFor(pos)) return r;
        if (auto r = countFor(pos)) return r;
        auto s = mks(St::For, pos);
        if (!cur().is(";")) s->init = simple();
        expect(";");
        if (s->init) if (auto r = rangeFor(pos)) {  // for (init; auto x : v)
            auto b = mks(St::Block, pos);
            b->body = {s->init, r};
            return b;
        }
        if (cur().is(";")) next();
        else condition(*s, false, ";");
        if (!cur().is(")")) s->step = expr();
        expect(")");
        s->then = statement();
        return s;
    }
    // for (10), for (1 -> 10), for (i: 1 -> 10). Null when it is another kind of for: those have a ';' or a declaration
    StmtP countFor(Pos pos) {
        if (cur().is(")") || looksLikeDecl()) return nullptr;
        std::vector<size_t> arrows;
        int depth = 0;
        for (size_t i = p;; i++) {
            if (t[i].kind == Tk::End || (depth == 0 && t[i].is(";"))) return nullptr;
            if (t[i].is("(") || t[i].is("[") || t[i].is("{")) depth++;
            else if (t[i].is(")") || t[i].is("]") || t[i].is("}")) { if (depth-- == 0) break; }
            else if (depth == 0 && t[i].is("->")) arrows.push_back(i);
        }
        if (arrows.size() > 1) fail(t[arrows[1]].pos, "for의 '->'가 여러 개입니다. 멤버는 괄호로 묶으세요. 예: for (i: 1 -> (p->n))");
        auto s = mks(St::CountFor, pos);
        Pos namePos = cur().pos;
        if (cur().kind == Tk::Ident && peek().is(":")) {
            s->name = ident("변수");
            next();
            if (arrows.empty()) fail(namePos, "for (" + s->name + ": 1 -> 10)처럼 범위를 쓰거나, 목록이면 for (auto " + s->name + " : 목록)으로 쓰세요");
        }
        size_t outer = rangeArrow;  // a lambda in the header may hold another for
        rangeArrow = arrows.empty() ? SIZE_MAX : arrows[0];
        s->expr = ternary();
        if (!arrows.empty()) { expect("->"); s->expr2 = ternary(); }
        rangeArrow = outer;
        expect(")");
        if (!s->name.empty()) declare(s->name);
        s->then = statement();
        return s;
    }
    StmtP rangeFor(Pos pos) {  // null when it is not a range for
        size_t save = p, mark = split.size();
        if (looksLikeDecl() || (cur().is("auto"))) {
            auto ty = type();
            std::vector<std::string> names;
            bool binding = false;
            if (cur().is("[")) {
                next();
                binding = true;
                do names.push_back(ident("변수")); while (accept(","));
                expect("]");
            } else if (cur().kind == Tk::Ident) names.push_back(next().text);
            if (!names.empty() && accept(":")) {
                for (auto& n : names) declare(n);
                auto s = mks(St::RangeFor, pos);
                s->type = ty;
                if (binding) s->names = names;
                else s->name = names[0];
                s->expr = cur().is("{") ? initList() : expr();
                expect(")");
                s->then = statement();
                return s;
            }
            rewind(save, mark);
        }
        return nullptr;
    }
    StmtP selectStmt() {
        auto s = mks(St::Select, next().pos);
        expect("{");
        while (!accept("}")) {
            SelectCase sc;
            sc.pos = cur().pos;
            if (accept("default")) sc.isDefault = true;
            else {
                expect("case");
                if (looksLikeCaseDecl()) {
                    sc.declType = type();
                    sc.name = declare(ident("변수"));
                    expect("=");
                    expect("<-");
                    sc.chan = expr();
                } else if (accept("<-")) sc.chan = expr();
                else {
                    ExprP l = expr();
                    if (l->kind == Ex::Assign && l->text == "=" && l->a[0]->kind == Ex::Name &&
                        l->a[1]->kind == Ex::Unary && l->a[1]->text == "<-") {
                        sc.name = l->a[0]->text;
                        sc.chan = l->a[1]->a[0];
                    } else if (l->kind == Ex::Binary && l->text == "<-") {
                        sc.isSend = true;
                        sc.chan = l->a[0];
                        sc.value = l->a[1];
                    } else fail(sc.pos, "case에는 '<-ch' 또는 'ch <- 값'이 와야 합니다");
                }
            }
            expect(":");
            auto body = mks(St::Block, cur().pos);
            while (!cur().is("case") && !cur().is("default") && !cur().is("}")) {
                if (cur().is("break") && peek().is(";")) { next(); next(); continue; }
                body->body.push_back(statement());
            }
            sc.body = body;
            s->cases.push_back(sc);
        }
        return s;
    }
    bool looksLikeCaseDecl() {
        size_t save = p, mark = split.size();
        bool ok = false;
        try {
            if (cur().kind == Tk::Ident) {
                type();
                ok = cur().kind == Tk::Ident && peek().is("=");
            }
        } catch (CompileError&) {}
        rewind(save, mark);
        return ok;
    }

    // ---- top level ----
    Unit* out = nullptr;
    std::string declName(const char* what) {  // a name or operator+
        if (!cur().is("operator")) return ident(what);
        Pos pos = next().pos;
        std::string o = cur().text;
        if (accept("(")) { expect(")"); return "operator()"; }
        if (accept("[")) { expect("]"); return "operator[]"; }
        static const std::set<std::string> ok = {"+", "-", "*", "/", "%", "==", "!=", "<", ">", "<=", ">=", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=",
            "<<=", ">>=", "<<", ">>", "&", "|", "^", "~", "!", "++", "--"};
        if (cur().kind != Tk::Punct || !ok.count(o)) fail(pos, "operator " + o + "은(는) 만들 수 없습니다");
        next();
        return "operator" + o;
    }
    void alias(bool local) {
        AliasDecl a;
        a.pos = cur().pos;
        a.isPrivate = local;
        if (next().is("typedef")) { a.type = type(); a.name = ident("타입"); }
        else {
            if (accept("namespace") || !peek().is("=")) {  // using namespace std;  using std::cout;
                while (cur().kind != Tk::End && !cur().is(";")) next();
                expect(";");
                return;
            }
            a.name = ident("타입");
            expect("=");
            a.type = type();
        }
        expect(";");
        out->aliases.push_back(a);
    }
    void enumDecl(bool priv) {
        EnumDecl e;
        next();
        e.scoped = accept("class") || accept("struct");
        e.isPrivate = priv;
        e.pos = cur().pos;
        e.name = ident("enum");
        if (accept(":")) type();
        expect("{");
        while (!cur().is("}")) {
            Param it;
            it.pos = cur().pos;
            it.name = ident("enum 값");
            if (accept("=")) it.def = ternary();
            e.items.push_back(it);
            if (!accept(",")) break;
        }
        expect("}");
        expect(";");
        out->enums.push_back(e);
    }
    void member(StructDecl& sd) {
        if (accept("public") || accept("private") || accept("protected")) { expect(":"); return; }
        if (accept(";")) return;
        if (accept("friend")) {  // an ordinary function written inside the struct
            TypeP ty = type();
            Pos np = cur().pos;
            std::string n = declName("함수");
            if (auto f = funcRest(ty, n, np)) out->funcs.push_back(f);
            return;
        }
        if (cur().is("virtual")) fail(cur().pos, "virtual은 아직 없습니다");
        if (cur().is("static")) fail(cur().pos, "static 멤버는 없습니다. 전역 변수나 함수를 쓰세요");
        if (cur().is("~")) fail(cur().pos, "소멸자는 없습니다. 메모리는 GC가 정리합니다");
        if (cur().is("using") || cur().is("typedef")) { alias(true); return; }
        if (cur().is("enum") || cur().is("struct")) fail(cur().pos, cur().text + "은(는) struct 밖에 선언하세요");
        bool memo = accept("memo"), expl = accept("explicit");
        while (accept("inline")) {}
        if (!sd.isNative && cur().text == sd.name && peek().is("(")) {
            auto ret = std::make_shared<TypeNode>();
            ret->pos = cur().pos;
            ret->name = "void";
            Pos np = next().pos;
            if (auto m = funcRest(ret, sd.name, np, true)) { m->isExplicit = expl; sd.methods.push_back(m); }
            return;
        }
        if (cur().is("operator")) fail(cur().pos, "변환 연산자는 없습니다. 메서드를 만들어 쓰세요");
        TypeP first = type(), ty = first;
        Pos np = cur().pos;
        std::string n = declName("멤버");
        if (cur().is("(")) {
            auto m = funcRest(ty, n, np);
            if (m) { m->memo = memo; sd.methods.push_back(m); }
            return;
        }
        while (true) {
            Param f{ty, n, np, nullptr};
            fields.insert(n);
            if (accept("=")) f.def = cur().is("{") ? initList() : assign();
            else if (cur().is("{")) f.def = initList();
            else if (cur().is("[")) fail(cur().pos, "C 배열은 없습니다. vector<T>를 쓰세요");
            sd.fields.push_back(f);
            if (!accept(",")) break;
            ty = std::make_shared<TypeNode>(*first);
            ty->pointer = 0;
            while (accept("*")) ty->pointer++;
            np = cur().pos;
            n = ident("멤버");
        }
        expect(";");
    }
    std::shared_ptr<FuncDecl> funcRest(TypeP ret, const std::string& name, Pos pos, bool ctor = false) {
        auto f = std::make_shared<FuncDecl>();
        locals.clear();
        inFunc = true;
        struct Leave { bool& b; ~Leave() { b = false; } } leave{inFunc};
        f->pos = pos;
        f->name = name;
        f->ret = ret;
        expect("(");
        while (!cur().is(")")) {
            Param pa;
            pa.type = type();
            pa.pos = cur().pos;
            if (cur().kind == Tk::Ident) pa.name = declare(ident("매개변수"));
            if (accept("=")) pa.def = cur().is("{") ? initList() : assign();
            else if (!f->params.empty() && f->params.back().def) fail(pa.pos, "기본값이 있는 인자 뒤의 인자에도 기본값이 필요합니다");
            f->params.push_back(pa);
            if (!accept(",")) break;
        }
        expect(")");
        while (cur().is("const") || cur().is("noexcept") || cur().is("override")) if (next().is("const")) f->isConst = true;
        f->isCtor = ctor;
        if (ctor && accept(":")) do {
            Pos at = cur().pos;
            std::string n = ident("멤버");
            auto e = mk(Ex::Init, at);
            e->braces = cur().is("{");
            if (!e->braces) expect("("); else next();
            e->a = argList(e->braces ? "}" : ")");
            f->inits.push_back({n, e});
        } while (accept(","));
        if (cur().is("=") && (peek().is("default") || peek().is("delete"))) {
            next();
            bool keep = next().is("default") && ctor;
            expect(";");
            if (!keep) return nullptr;  // built-in behaviour already does this
            f->body = mks(St::Block, pos);
            return f;
        }
        while (cur().is("example")) {
            Example ex;
            ex.pos = next().pos;
            expect("(");
            ex.args = argList(")");
            expect("->");
            noBrace++;
            ex.expect = cur().is("{") ? initList() : expr();
            noBrace--;
            f->examples.push_back(ex);
        }
        if (accept(";")) return prelude ? f : nullptr;  // prototype: not needed
        f->body = block();
        return f;
    }
    std::string dotted(const char* what) {
        std::string n = ident(what);
        while (accept(".")) n += "." + ident(what);
        return n;
    }
    // import torch, numpy as np@python;   import DataFrame@pandas@python;
    // Each name becomes a private global variable holding what Python imported.
    std::set<std::string> pyNames;
    void python(Unit& u, Import& im) {
        std::string from;
        if (im.path != "python") {
            from = im.path;
            next();
            if (!accept("python")) fail(cur().pos, "마지막 '@' 뒤에는 python이 와야 합니다. 예: import DataFrame@pandas@python;");
        }
        if (cur().is("as")) {  // the name may also come last when there is only one
            if (im.names.size() != 1) fail(cur().pos, "이름이 여러 개면 별칭은 @ 앞에 씁니다. 예: import numpy as np, torch@python;");
            next();
            im.names[0].second = ident("별칭");
        }
        expect(";");
        auto str = [&](const std::string& s) { auto e = mk(Ex::Str, im.pos); e->text = s; return e; };
        for (auto& [n, as] : im.names) {
            if (n == "*") fail(im.pos, "파이썬에서는 *로 가져올 수 없습니다. 쓸 이름을 적으세요");
            if (!from.empty() && n.find('.') != std::string::npos) fail(im.pos, "'@' 앞에는 점 없이 이름만 씁니다. 예: import Linear@torch.nn@python;");
            const bool top = from.empty() && as == n && n.find('.') != std::string::npos;  // import a.b; makes a known
            std::string name = top ? n.substr(0, n.find('.')) : as;
            auto call = mk(Ex::Call, im.pos), f = mk(Ex::Name, im.pos), flag = mk(Ex::Bool, im.pos);
            f->text = from.empty() ? "python::__import" : "python::__from";
            flag->text = top ? "true" : "false";
            if (from.empty()) call->a = {f, str(n), flag};
            else call->a = {f, str(from), str(n)};
            auto s = mks(St::Var, im.pos);
            s->type = std::make_shared<TypeNode>();
            s->type->pos = im.pos;
            s->type->name = "auto";
            const bool again = pyNames.count(name) && (top || (from.empty() && n == name));  // import a.b, a.c
            s->name = again ? "import " + n : declare(name);
            if (again && !pyNames.insert(s->name).second) continue;
            pyNames.insert(name);
            s->expr = call;
            u.globals.push_back({s, true});
        }
        Import mod;
        mod.pos = im.pos;
        mod.path = "python";
        u.imports.push_back(mod);
    }
    void import(Unit& u) {
        Import im;
        bool pick = picks(p);
        im.pos = next().pos;
        if (pick) {
            do {
                if (accept("*")) { im.names.push_back({"*", ""}); continue; }
                std::string n = dotted("가져올");
                im.names.push_back({n, accept("as") ? ident("별칭") : n});
            } while (accept(","));
            expect("@");
            if (cur().is("gui")) fail(cur().pos, "gui는 import gui; 로 쓰세요. 예: gui.button(\"확인\") { ... }");
        }
        if (cur().kind == Tk::Str) { im.quoted = true; im.path = next().text; }
        else if (accept("<")) {
            im.angled = true;
            while (!cur().is(">")) {
                if (cur().kind == Tk::End) fail(im.pos, "'>'가 필요합니다");
                im.path += next().text;
            }
            next();
        } else im.path = dotted("모듈");
        if (pick && !im.quoted && !im.angled && (im.path == "python" || cur().is("@"))) { python(u, im); return; }
        for (auto& [n, as] : im.names) if (n.find('.') != std::string::npos) fail(im.pos, "'" + n + "'처럼 점이 있는 이름은 @python에서만 가져올 수 있습니다");
        if (!im.quoted && !im.angled && im.path.find('.') != std::string::npos) fail(im.pos, "'" + im.path + "' 모듈이 없습니다. 파이썬 모듈이라면 import " + im.path + "@python; 으로 쓰세요");
        if (pick) {
            if (im.angled) fail(im.pos, "C/C++ 헤더는 import <...>; 로 전체를 가져옵니다");
            if (cur().is("as")) fail(cur().pos, "별칭은 @ 앞에 씁니다. 예: import read as r@os;");
        }
        if (accept("as")) im.alias = ident("별칭");
        if (accept("link")) {
            if (cur().kind != Tk::Str) fail(cur().pos, "link 뒤에는 \"라이브러리 이름\"이 와야 합니다");
            im.link = next().text;
        }
        expect(";");
        u.imports.push_back(im);
    }
    Unit unit() {
        Unit u;
        out = &u;
        scanTypes();
        if (!prelude) scanImports();
        while (cur().kind != Tk::End) {
            if (cur().is("import")) { import(u); continue; }
            if (cur().is("using") || cur().is("typedef")) { alias(false); continue; }
            if (accept(";")) continue;
            bool priv = accept("private");
            if (cur().is("enum")) { enumDecl(priv); continue; }
            if (cur().is("template")) fail(cur().pos, "template은 아직 없습니다");
            if (cur().is("namespace")) fail(cur().pos, "namespace는 없습니다. 파일을 나누고 import \"파일\" as 이름; 을 쓰세요");
            if (cur().is("struct") || cur().is("class") || (prelude && cur().is("native"))) {
                bool native = next().text == "native";
                auto sd = std::make_shared<StructDecl>();
                sd->isPrivate = priv;
                sd->pos = cur().pos;
                sd->name = ident("struct");
                sd->isNative = native;
                if (native && accept(":")) sd->base = ident("struct");
                if (accept(";")) continue;  // struct Node;
                if (cur().is(":")) fail(cur().pos, "상속은 아직 없습니다");
                expect("{");
                while (!accept("}")) {
                    if (cur().kind == Tk::End) fail(sd->pos, "'{'가 닫히지 않았습니다");
                    member(*sd);
                }
                accept(";");
                fields.clear();
                u.structs.push_back(sd);
                continue;
            }
            bool memo = accept("memo");
            bool watch = accept("watch");
            while (accept("static") || accept("inline")) {}
            if (cur().kind != Tk::Ident) fail(cur().pos, "함수, struct, 전역 변수, import만 올 수 있습니다");
            if (peek().kind == Tk::Ident || peek().is("<") || peek().is("::") || (peek().is(".") && isModule(cur().text)) || peek().is("*") || peek().is("&") || cur().is("const") || cur().is("constexpr") || isNumWord(cur())) {
                size_t save = p;
                TypeP ty = type();
                Pos np = cur().pos;
                std::string n = declName("함수 또는 변수");
                bool isFunc = cur().is("(") && !watch;
                if (isFunc) {
                    // `T x(args);` global vs function: a function has typed params
                    const Token& a = peek();
                    if (a.kind == Tk::Int || a.kind == Tk::Str || a.kind == Tk::Float) isFunc = false;
                }
                if (isFunc) {
                    auto f = funcRest(ty, n, np);
                    if (f) { f->memo = memo; f->isPrivate = priv; u.funcs.push_back(f); }
                } else {
                    if (memo) fail(np, "memo는 함수에만 붙일 수 있습니다");
                    p = save;
                    auto s = varDecl(watch);
                    expect(";");
                    if (s->kind == St::Decls) for (auto& d : s->body) u.globals.push_back({d, priv});
                    else u.globals.push_back({s, priv});
                }
            } else fail(cur().pos, "함수, struct, 전역 변수, import만 올 수 있습니다");
        }
        return u;
    }
};

}  // namespace

Unit parse(const std::vector<Token>& toks, bool prelude) {
    Parser p;
    p.prelude = prelude;
    p.t = toks;
    return p.unit();
}
