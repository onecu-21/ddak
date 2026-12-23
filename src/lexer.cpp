#include "lexer.h"
#include <cctype>
#include <cstring>
#include <map>

std::vector<Token> lex(const std::string& s, int fileId) {
    std::vector<Token> out;
    size_t i = 0, lineStart = 0;
    int line = 1;
    auto pos = [&](size_t at) { return Pos{fileId, line, int(at - lineStart) + 1}; };
    auto isId = [](char c) { return std::isalnum((unsigned char)c) || c == '_' || (unsigned char)c >= 0x80; };
    auto escape = [&](size_t& j) -> char {
        char c = s[j++];
        switch (c) {
            case 'n': return '\n';
            case 't': return '\t';
            case 'r': return '\r';
            case '0': return '\0';
            case '\\': case '"': case '\'': return c;
            default: fail(pos(j - 1), std::string("알 수 없는 이스케이프 \\") + c);
        }
    };
    if (s.rfind("#!", 0) == 0) while (i < s.size() && s[i] != '\n') i++;
    static const char* puncts[] = {"<<=", ">>=", "...", "::", "->", "<-", "++", "--", "+=", "-=", "*=", "/=", "%=",
        "&=", "|=", "^=", "==", "!=", "<=", ">=", "&&", "||", "<<", ">>",
        "+", "-", "*", "/", "%", "=", "<", ">", "!", "&", "|", "^", "~", "?", ":", ";", ",", ".",
        "(", ")", "{", "}", "[", "]", "@"};
    while (i < s.size()) {
        char c = s[i];
        if (c == '\n') { i++; line++; lineStart = i; continue; }
        if (std::isspace((unsigned char)c)) { i++; continue; }
        if (s.compare(i, 2, "//") == 0) { while (i < s.size() && s[i] != '\n') i++; continue; }
        if (s.compare(i, 2, "/*") == 0) {
            Pos start = pos(i);
            i += 2;
            while (i < s.size() && s.compare(i, 2, "*/") != 0) {
                if (s[i] == '\n') { line++; lineStart = i + 1; }
                i++;
            }
            if (i >= s.size()) fail(start, "주석이 닫히지 않았습니다");
            i += 2;
            continue;
        }
        if (c == '#') fail(pos(i), "Ddak에는 전처리기가 없습니다. #include 대신 import를 쓰세요");
        Token t;
        t.pos = pos(i);
        if (std::isdigit((unsigned char)c) || (c == '.' && i + 1 < s.size() && std::isdigit((unsigned char)s[i + 1]) &&
                                               (out.empty() || !out.back().is(":")))) {
            size_t j = i;
            bool isFloat = false;
            if (c == '0' && j + 1 < s.size() && (s[j + 1] == 'x' || s[j + 1] == 'X')) {
                j += 2;
                while (j < s.size() && (std::isxdigit((unsigned char)s[j]) || s[j] == '\'')) j++;
            } else if (c == '0' && j + 1 < s.size() && (s[j + 1] == 'b' || s[j + 1] == 'B')) {
                j += 2;
                while (j < s.size() && (s[j] == '0' || s[j] == '1' || s[j] == '\'')) j++;
            } else {
                while (j < s.size() && (std::isdigit((unsigned char)s[j]) || s[j] == '\'')) j++;
                if (j < s.size() && s[j] == '.') { isFloat = true; j++; while (j < s.size() && std::isdigit((unsigned char)s[j])) j++; }
                if (j < s.size() && (s[j] == 'e' || s[j] == 'E')) {
                    isFloat = true; j++;
                    if (j < s.size() && (s[j] == '+' || s[j] == '-')) j++;
                    while (j < s.size() && std::isdigit((unsigned char)s[j])) j++;
                }
            }
            t.kind = isFloat ? Tk::Float : Tk::Int;
            for (size_t k = i; k < j; k++) if (s[k] != '\'') t.text += s[k];
            // The suffix decides the type: 1LL, 1u, 1.5f
            while (j < s.size() && std::strchr(isFloat ? "fFlL" : "lLuU", s[j])) t.text += (char)std::tolower((unsigned char)s[j++]);
            if (j < s.size() && isId(s[j])) fail(pos(j), "숫자 뒤에 '" + std::string(1, s[j]) + "'이(가) 붙어 있습니다");
            i = j;
        } else if (isId(c)) {
            size_t j = i;
            while (j < s.size() && isId(s[j])) j++;
            t.kind = Tk::Ident;
            t.text = s.substr(i, j - i);
            i = j;
            static const std::map<std::string, const char*> alt = {{"and", "&&"}, {"or", "||"}, {"not", "!"}, {"not_eq", "!="}, {"xor", "^"},
                {"bitand", "&"}, {"bitor", "|"}, {"compl", "~"}, {"and_eq", "&="}, {"or_eq", "|="}, {"xor_eq", "^="}};
            auto it = alt.find(t.text);
            if (it != alt.end()) { t.kind = Tk::Punct; t.text = it->second; }
        } else if (c == '"' || c == '\'') {
            size_t j = i + 1;
            std::string v;
            while (j < s.size() && s[j] != c && s[j] != '\n') {
                if (s[j] == '\\' && j + 1 < s.size()) { j++; v += escape(j); }
                else v += s[j++];
            }
            if (j >= s.size() || s[j] != c) fail(t.pos, "따옴표가 닫히지 않았습니다");
            if (c == '\'' && v.size() != 1) fail(t.pos, "char는 1바이트여야 합니다. 글자 하나라도 한글은 string을 쓰세요");
            t.kind = c == '"' ? Tk::Str : Tk::Char;
            t.text = v;
            i = j + 1;
        } else {
            const char* found = nullptr;
            for (const char* p : puncts)
                if (s.compare(i, std::strlen(p), p) == 0) { found = p; break; }
            if (!found) fail(t.pos, std::string("알 수 없는 문자 '") + c + "'");
            t.kind = Tk::Punct;
            t.text = found;
            i += t.text.size();
        }
        out.push_back(t);
    }
    Token e;
    e.pos = pos(i);
    out.push_back(e);
    return out;
}
