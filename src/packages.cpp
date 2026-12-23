// Modules that users add. A module is name.ddak, or a folder with name.ddak or main.ddak in it, in
//   modules/ next to the file that imports it or in a folder above, or
//   ~/.ddak/modules/, where `ddak add` puts them.
#include "packages.h"
#include "common.h"
#include "port.h"
#include "runtime.h"
#include <cstdlib>
#include <algorithm>
#include <filesystem>
#include <iostream>
#include <set>
namespace fs = std::filesystem;

static fs::path shared() {
#ifdef _WIN32
    const char* h = getenv("USERPROFILE");
#else
    const char* h = getenv("HOME");
#endif
    return h ? fs::path(h) / ".ddak" / "modules" : fs::path();
}
static fs::path entryOf(const fs::path& dir, const std::string& name) {
    std::error_code e;
    for (fs::path p : {dir / (name + ".ddak"), dir / name / (name + ".ddak"), dir / name / "main.ddak"})
        if (fs::is_regular_file(p, e)) return p;
    return {};
}
std::string findModule(const std::string& name, const std::string& importer) {
    std::error_code e;
    for (fs::path d = fs::absolute(importer.empty() ? "." : importer, e);; d = d.parent_path()) {
        if (auto p = entryOf(d / "modules", name); !p.empty()) return p.string();
        if (d == d.parent_path()) break;
    }
    return shared().empty() ? "" : entryOf(shared(), name).string();
}

static int bad(const std::string& s) { std::cerr << s << "\n"; return 1; }
static bool validName(const std::string& s) {
    if (s.empty() || isdigit((unsigned char)s[0])) return false;
    for (unsigned char c : s) if (!isalnum(c) && c != '_' && c < 0x80) return false;
    return true;
}
int moduleCommand(const std::vector<std::string>& args) {
    std::error_code e;
    std::string cmd = args[0], what, as;
    bool here = false;
    for (size_t i = 1; i < args.size(); i++) {
        if (args[i] == "--here") here = true;
        else if (args[i] == "as" && i + 1 < args.size()) as = args[++i];
        else if (what.empty() && args[i][0] != '-') what = args[i];
        else return bad("알 수 없는 인자: " + args[i]);
    }
    fs::path dir = here ? fs::path("modules") : shared();
    if (dir.empty()) return bad("홈 폴더를 찾을 수 없습니다. --here를 쓰세요");
    if (cmd == "list") {
        for (fs::path d : {fs::path("modules"), shared()}) {
            std::set<std::string> names;
            for (auto& x : fs::directory_iterator(d, e)) names.insert(x.path().stem().string());
            for (auto& n : names) if (auto p = entryOf(d, n); !p.empty()) std::cout << n << "  " << p.string() << "\n";
        }
        return 0;
    }
    if (what.empty()) return bad(cmd == "add" ? "예: ddak add 파일.ddak, ddak add 주인/저장소, ddak add 폴더 as 이름" : "예: ddak remove 이름");
    if (cmd == "remove") {
        if (!validName(what)) return bad("모듈 이름이 아닙니다: " + what);
        fs::path p = entryOf(dir, what);
        if (p.empty()) return bad("'" + what + "'라는 모듈이 없습니다 (" + dir.string() + ")");
        fs::remove_all(p.parent_path() == dir ? p : dir / what, e);
        if (e) return bad("지울 수 없습니다: " + e.message());
        std::cout << "지웠습니다: " << what << "\n";
        return 0;
    }
    // Where it comes from: here on the disk, or a git repository
    fs::path from = what, temp;
    struct Clean { fs::path& d; ~Clean() { std::error_code e; if (!d.empty()) fs::remove_all(d, e); } } clean{temp};
    std::string name = as;
    if (!fs::exists(from, e)) {
        std::string url = what;
        if (url.find("://") == std::string::npos && url.rfind("git@", 0) != 0) {
            if (std::count(url.begin(), url.end(), '/') != 1 || url[0] == '.' || fs::path(url).extension() == ".ddak") return bad("파일이나 폴더가 없습니다: " + what);
            url = "https://github.com/" + url;
        }
        temp = makeTempDir();
        if (temp.empty()) return bad("임시 폴더를 만들 수 없습니다");
        if (runCommand({"git", "clone", "--quiet", "--depth", "1", "--", url, (temp / "m").string()})) return bad("받을 수 없습니다: " + url);
        from = temp / "m";
        if (name.empty()) {
            name = fs::path(url).filename().string();
            if (name.size() > 4 && name.ends_with(".git")) name.resize(name.size() - 4);
            if (name.rfind("ddak-", 0) == 0) name = name.substr(5);
        }
    } else if (name.empty()) name = fs::weakly_canonical(from, e).stem().string();
    if (!validName(name)) return bad("'" + name + "'은(는) import에 쓸 수 없는 이름입니다. 이름을 정해 주세요: ddak add " + what + " as 이름");
    if (modulePrelude(name)) return bad("'" + name + "'은(는) 내장 모듈의 이름입니다. 다른 이름을 정해 주세요: ddak add " + what + " as 이름");
    bool folder = fs::is_directory(from, e);
    fs::path entry;
    if (folder) {
        for (std::string f : {name + ".ddak", fs::weakly_canonical(from, e).stem().string() + ".ddak", std::string("main.ddak")})
            if (entry.empty() && fs::is_regular_file(from / f, e)) entry = f;
        if (entry.empty()) return bad(name + ".ddak이나 main.ddak이 없습니다: " + what);
    } else if (from.extension() != ".ddak") return bad(".ddak 파일이 아닙니다: " + what);
    if (runCommand({exePath().string(), "--check", (folder ? from / entry : from).string()})) return bad("에러가 있어 추가하지 않았습니다");
    // Only a module that is known to be one gives way
    fs::path old = entryOf(dir, name), to = folder ? dir / name : dir / (name + ".ddak");
    if (old.empty() && fs::exists(dir / name, e)) return bad((dir / name).string() + "에 다른 것이 있어 멈춥니다");
    fs::path src = fs::weakly_canonical(folder ? from : from.parent_path().empty() ? fs::path(".") : from.parent_path(), e), dst = fs::weakly_canonical(dir, e);
    if (folder && std::mismatch(src.begin(), src.end(), dst.begin(), dst.end()).first == src.end()) return bad("모듈 폴더를 품은 폴더는 추가할 수 없습니다: " + what);
    if (!old.empty() && fs::equivalent(folder ? from / entry : from, old, e)) return bad("이미 추가된 모듈입니다: " + name);
    fs::create_directories(dir, e);
    if (!old.empty()) fs::remove_all(old.parent_path() == dir ? old : dir / name, e);
    e.clear();
    if (folder) {
        fs::create_directories(to, e);
        for (auto& x : fs::directory_iterator(from, e)) {
            if (x.path().filename() == ".git") continue;
            fs::copy(x.path(), to / x.path().filename(), fs::copy_options::recursive, e);
            if (e) break;
        }
        if (!e && entry != name + ".ddak" && entry != "main.ddak") fs::rename(to / entry, to / (name + ".ddak"), e);
    } else fs::copy_file(from, to, e);
    if (e) return bad("복사할 수 없습니다: " + e.message());
    std::cout << (old.empty() ? "추가했습니다: " : "바꿨습니다: ") << name << " (" << to.string() << ")\n이제 import " << name << "; 로 씁니다\n";
    return 0;
}
