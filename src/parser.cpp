#include "parser.h"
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
            "new", "true", "false", "nullptr", "import", "go", "select", "case", "default", "do"};
        if (cur().kind != Tk::Ident || kw.count(cur().text)) fail(cur().pos, std::string(what) + " 이름이 필요합니다");
        return next().text;
    }
    void expectClose() {  // generic '>' which may be part of '>>'
        if (cur().is(">")) { next(); return; }
        if (cur().is(">>")) { split.push_back({p, t[p]}); t[p].text = ">"; t[p].pos.col++; return; }
        fail(cur().pos, "'>'가 필요합니다");
    }

    // ---- types ----
    TypeP type() {
        auto ty = std::make_shared<TypeNode>();
        ty->pos = cur().pos;
        while (accept("const")) ty->isConst = true;
        if (cur().kind != Tk::Ident) fail(cur().pos, "타입이 필요합니다");
        std::string n = next().text;
        if (n == "unsigned") fail(ty->pos, "unsigned 타입은 없습니다. int(64비트)를 쓰세요");
        if (n == "long") { accept("long"); accept("int"); n = "int"; }
        if (n == "float") n = "double";
        while (cur().is("::")) { next(); n += "::" + ident("타입"); }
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
                c->a = {e, expr()};
                expect("]");
                e = c;
            } else if (cur().is(".") || cur().is("->")) {
                Token o = next();
                auto c = mk(Ex::Member, cur().pos);
                c->arrow = o.text == "->";
                c->text = ident("멤버");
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
                pa.name = ident("매개변수");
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
            static const std::set<std::string> casts = {"int", "double", "char", "bool", "float", "long"};
            if (casts.count(cur().text) && cur().kind == Tk::Ident && (peek().is(")") || peek().is("long"))) {  // (int)x
                auto to = mk(Ex::Name, cur().pos);
                to->text = type()->name;
                expect(")");
                auto e = mk(Ex::Call, c.pos);
                e->a = {to, unary()};
                return e;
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
            while (accept("::")) ty->name += "::" + ident("타입");
            e->type = ty;
            if (accept("{")) { e->braces = true; e->a = argList("}"); }
            else if (accept("(")) e->a = argList(")");
            return e;
        }
        if (c.kind == Tk::Ident) {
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
            while (cur().is("::")) { next(); e->text += "::" + ident("이름"); }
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
            "vector", "map", "channel", "long", "const", "wait_group", "mutex", "unsigned"};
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
            do b->names.push_back(ident("변수")); while (accept(","));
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
            s->name = ident("변수");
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
                v->name = ident("변수");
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
    StmtP forStmt() {
        Pos pos = next().pos;
        expect("(");
        if (auto r = rangeFor(pos)) return r;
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
                    sc.name = ident("변수");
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
    std::shared_ptr<FuncDecl> funcRest(TypeP ret, const std::string& name, Pos pos) {
        auto f = std::make_shared<FuncDecl>();
        f->pos = pos;
        f->name = name;
        f->ret = ret;
        expect("(");
        while (!cur().is(")")) {
            Param pa;
            pa.type = type();
            pa.pos = cur().pos;
            if (cur().kind == Tk::Ident) pa.name = ident("매개변수");
            f->params.push_back(pa);
            if (!accept(",")) break;
        }
        expect(")");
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
    void import(Unit& u) {
        Import im;
        im.pos = next().pos;
        if (cur().kind == Tk::Str) { im.quoted = true; im.path = next().text; }
        else if (accept("<")) {
            im.angled = true;
            while (!cur().is(">")) {
                if (cur().kind == Tk::End) fail(im.pos, "'>'가 필요합니다");
                im.path += next().text;
            }
            next();
        } else im.path = ident("모듈");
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
        while (cur().kind != Tk::End) {
            if (cur().is("import")) { import(u); continue; }
            if (cur().is("using")) fail(cur().pos, "using은 필요 없습니다. 표준 기능은 전부 내장입니다");
            if (accept(";")) continue;
            bool priv = accept("private");
            if (cur().is("struct") || cur().is("class") || (prelude && cur().is("native"))) {
                bool native = next().text == "native";
                auto sd = std::make_shared<StructDecl>();
                sd->isPrivate = priv;
                sd->pos = cur().pos;
                sd->name = ident("struct");
                sd->isNative = native;
                if (native && accept(":")) sd->base = ident("struct");
                expect("{");
                while (!accept("}")) {
                    if (accept("public") || accept("private")) { expect(":"); continue; }
                    bool memo = accept("memo");
                    TypeP ty = type();
                    Pos np = cur().pos;
                    std::string n = ident("멤버");
                    if (cur().is("(")) {
                        auto m = funcRest(ty, n, np);
                        if (m) { m->memo = memo; sd->methods.push_back(m); }
                    } else {
                        while (true) {
                            sd->fields.push_back({ty, n, np});
                            if (!accept(",")) break;
                            np = cur().pos;
                            n = ident("멤버");
                        }
                        expect(";");
                    }
                }
                accept(";");
                u.structs.push_back(sd);
                continue;
            }
            bool memo = accept("memo");
            bool watch = accept("watch");
            if (cur().kind != Tk::Ident) fail(cur().pos, "함수, struct, 전역 변수, import만 올 수 있습니다");
            if (peek().kind == Tk::Ident || peek().is("<") || peek().is("::") || peek().is("*") || peek().is("&") || cur().is("const") || cur().is("long")) {
                size_t save = p;
                TypeP ty = type();
                Pos np = cur().pos;
                std::string n = ident("함수 또는 변수");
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
