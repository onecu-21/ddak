# Ddak (딸깍)

C++처럼 쓰는데 헤더도 `delete`도 빌드 설정도 없는 언어. 설계는 [SPEC.md](SPEC.md).

```cpp
import http;

int main() {
    channel<int> ch;
    vector<string> urls = {"https://example.com", "https://example.org"};
    for (auto u : urls) go [=] { ch <- http::get(u).status; }();
    for (auto u : urls) cout << <-ch << endl;
}
```

에러는 값으로 받는다. 받지 않으면 줄 번호와 함께 멈춘다.

```cpp
auto [text, err] = os::read("a.txt");
if (err) cout << err << endl;
```

자료구조, 생성자, 연산자 오버로딩, `switch`, 숫자 타입은 C++과 같다. 크기 제한이 없는 정수 `bigint`와, 정수와 실수를 오가는 `number`도 있다. 수학 함수는 `import math;`. 예제는 [examples/dijkstra.ddak](examples/dijkstra.ddak).

## 빌드

Debian 13 기준:

```bash
sudo apt install cmake ninja-build clang-19 llvm-19-dev libclang-19-dev libgc-dev libgmp-dev \
    libcurl4-openssl-dev libssl-dev libsqlite3-dev qt6-base-dev libwebkit2gtk-4.1-dev
cmake -S . -B build -G Ninja && ninja -C build
```

## 사용

```bash
build/ddak main.ddak            # 실행 (VM + JIT)
build/ddak build main.ddak      # 네이티브 실행 파일
build/ddak --rewind main.ddak   # 에러가 나면 시간 되감기
tests/run.sh vm                 # 테스트: vm, jit, aot
```

## 구조

| 파일 | 역할 |
|---|---|
| `src/lexer.cpp`, `parser.cpp` | 소스 → AST |
| `src/compiler.cpp` | 타입 검사, 바이트코드 생성 |
| `src/vm.cpp`, `sched.cpp`, `runtime.cpp` | VM, goroutine, 객체 |
| `src/llvm.cpp` | 바이트코드 → LLVM (JIT, AOT) |
| `src/builtins.cpp`, `modules.cpp`, `net.cpp` | 내장 함수와 모듈 |
| `src/ffi.cpp`, `gui.cpp`, `webview.cpp` | 필요할 때만 불러오는 플러그인 |

라이선스: GPLv3
