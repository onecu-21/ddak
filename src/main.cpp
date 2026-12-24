#include "compiler.h"
#include "backend.h"
#include "packages.h"
#include "port.h"
#include <cstdlib>
#include <cstring>
#include <iostream>

static void report(const CompileError& e) {
    const std::string name = e.pos.file < (int)gSources.names.size() ? gSources.names[e.pos.file] : "ddak";
    std::cerr << name;
    if (e.pos.line) std::cerr << ":" << e.pos.line << ":" << e.pos.col;
    std::cerr << ": 에러: " << e.what() << "\n";
    if (!e.pos.line || e.pos.file >= (int)gSources.texts.size()) return;
    const std::string& s = gSources.texts[e.pos.file];
    size_t b = 0;
    for (int i = 1; i < e.pos.line && b != std::string::npos; i++) { b = s.find('\n', b); if (b != std::string::npos) b++; }
    if (b == std::string::npos) return;
    std::string l = s.substr(b, s.find('\n', b) - b), pad;
    for (int i = 0; i + 1 < e.pos.col && i < (int)l.size(); i++) {
        unsigned char c = l[i];
        if (c == '\t') pad += '\t';
        else if ((c & 0xC0) != 0x80) pad += c >= 0xE1 ? "  " : " ";
    }
    std::cerr << "    " << l << "\n    " << pad << "^\n";
}
static void usage() {
    std::cout << "ddak 파일.ddak [인자...]          실행 (자주 도는 함수는 JIT)\n"
                 "ddak build 파일.ddak [-o 출력]    네이티브 실행 파일 만들기\n"
                 "ddak --rewind 파일.ddak           에러가 나면 시간 되감기 디버깅\n"
                 "ddak --no-jit 파일.ddak           VM으로만 실행\n"
                 "ddak --check 파일.ddak            검사만 하기\n"
                 "ddak add 파일|폴더|주인/저장소      import로 쓸 모듈 추가 (--here: 이 폴더에서만)\n"
                 "ddak list, ddak remove 이름      추가한 모듈 보기, 지우기\n"
                 "ddak --version                    버전\n";
}
int main(int argc, char** argv) {
    GC_set_all_interior_pointers(1);
    GC_INIT();
    initConsole();
    if (argc > 1) if (std::string a = argv[1]; a == "add" || a == "remove" || a == "list") return moduleCommand({argv + 1, argv + argc});
    bool jit = true, rewind = false, check = false, build = false, examples = false;
    std::string file, out;
    int i = 1;
    for (; i < argc && file.empty(); i++) {
        std::string a = argv[i];
        if (a == "--no-jit") jit = false;
        else if (a == "--rewind") rewind = true;
        else if (a == "--check") check = true;
        else if (a == "--examples") examples = true;  // used by build
        else if (a == "--version") { std::cout << "ddak " DDAK_VERSION "\n"; return 0; }
        else if (a == "-h" || a == "--help") { usage(); return 0; }
        else if (a == "build" && !build) build = true;
        else if (a == "-o" && i + 1 < argc) out = argv[++i];
        else if (a[0] == '-') { std::cerr << "알 수 없는 옵션: " << a << "\n"; return 2; }
        else file = a;
    }
    if (file.empty()) { usage(); return 2; }
    if (build) {
        for (; i < argc; i++) {
            if (!strcmp(argv[i], "-o") && i + 1 < argc) out = argv[++i];
            else { std::cerr << "알 수 없는 인자: " << argv[i] << "\n"; return 2; }
        }
    }
    gArgs.push_back(file);
    for (; i < argc; i++) gArgs.push_back(argv[i]);
    Compiled c;
    try { c = compileFile(file, rewind, check); }
    catch (CompileError& e) { report(e); return 1; }
    if (check) return 0;
    if (build) {
        if (!c.prog->examples.empty()) {  // examples run at build time
            if (runCommand({exePath().string(), "--examples", file})) return 1;
        }
        return buildNative(c, out);
    }
    if (examples) c.prog->mainFunc = -1;
    else if (jit && !rewind) enableJit();
    initProgram(c.prog);
    compileAll();
    int rc = runProgram(c.prog, true);
    fflush(nullptr);
    _exit(rc);  // skip static destructors of LLVM, clang and Qt
}
