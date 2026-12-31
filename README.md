# Ddak (딸깍)

C++처럼 쓰는데 헤더도 `delete`도 빌드 설정도 없는 언어. 설계는 [SPEC.md](SPEC.md).

```cpp
import http;

int main() {
    channel<int> ch;
    vector<string> urls = {"https://example.com", "https://example.org"};
    for (auto u : urls) go [=] { ch <- http.get(u).status; }();
    for (auto u : urls) cout << <-ch << endl;
}
```

에러는 값으로 받는다. 받지 않으면 줄 번호와 함께 멈춘다.

```cpp
auto [text, err] = os.read("a.txt");
if (err) cout << err << endl;
```

자료구조, 생성자, 연산자 오버로딩, `switch`, 숫자 타입은 C++과 같다. 크기 제한이 없는 정수 `bigint`와, 정수와 실수를 오가는 `number`도 있다. 수학 함수는 `import math;`. NumPy 같은 배열은 `import numddak as np;`, 그것을 GPU에서 돌리려면 `import sycl as np;` ([docs/numddak.md](docs/numddak.md)). 예제는 [examples/dijkstra.ddak](examples/dijkstra.ddak).

모듈에서 필요한 것만 가져올 수도 있다. `import read@os;`를 하면 `os.read(...)` 대신 `read(...)`로 쓴다.

내 파일도 모듈이 된다. `ddak add calc.ddak`(또는 폴더, GitHub의 `주인/저장소`)을 하고 나면 어디서든 `import calc;`로 쓴다.

## Python

```cpp
import numpy as np, torch@python;
import DataFrame@pandas@python;

int main() {
    auto x = torch.rand(3, 3);
    cout << x.sum() << endl;

    auto [df, err] = DataFrame({{"이름", {"김", "이"}}, {"점수", {90, 85}}});
    cout << df["점수"].mean() << endl;
}
```

설치된 Python 패키지를 그대로 쓴다. 바꿔 주는 코드는 필요 없다. 자세한 설명은 [docs/python.md](docs/python.md).

## GUI

```cpp
import gui;

int main() {
    int count = 0;

    gui.window("카운터", 320, 160) {
        gui.label(count).size(32).align("center");
        gui.button("+1") { count++; }
    }
}
```

변수를 바꾸면 화면이 바뀐다. 자세한 설명은 [docs/new-syntax.md](docs/new-syntax.md), 다른 예제는 [examples/updown.ddak](examples/updown.ddak). Qt 방식 그대로 쓰려면 `import qt;`.

## 객체지향인가요?

아뇨, 객체지향을 제일 싫어하는 게 접니다.

구조: `import example` 안의 함수 안의 함수

## 설치

**Windows** (10 1903 이상): cmd, PowerShell 5.1, PowerShell 7 어디서든

```bat
powershell -c "irm https://raw.githubusercontent.com/onecu-21/ddak/main/install.ps1 | iex"
```

**Linux**:

```bash
curl -fsSL https://raw.githubusercontent.com/onecu-21/ddak/main/install.sh | sh
```

PATH까지 등록하므로 새 터미널을 열면 `ddak`을 쓸 수 있다. 다시 실행하면 최신 버전이 된다. macOS용은 아직 릴리스에 없다.

미리 만든 것이 있으면(Windows x64, glibc 2.39 이상인 Linux x64와 arm64) 그것을 받고, 없으면(Windows ARM, Alpine, Debian 12 등) 소스에서 빌드한다. 빌드에는 시간이 걸리고, Linux에서는 필요한 패키지를 `sudo`로 설치한다. Windows는 [릴리스](https://github.com/onecu-21/ddak/releases/latest)의 `ddak-windows-x64-setup.exe`를 직접 실행해도 된다.

실행에는 다른 것이 필요 없다. `ddak build`와 C/C++ `import`에는 C++ 컴파일러가, `@python`에는 Python 3이 있어야 한다. Windows에는 아직 C/C++ `import`, `webview`가 없다.

## 빌드

Debian 13 기준:

```bash
sudo apt install cmake ninja-build pkgconf clang-19 llvm-19-dev libclang-19-dev libgc-dev libgmp-dev \
    libcurl4-openssl-dev libssl-dev libsqlite3-dev qt6-base-dev libwebkit2gtk-4.1-dev
cmake -S . -B build -G Ninja && ninja -C build
```

## 사용

```bash
build/ddak main.ddak            # 실행 (VM + JIT)
build/ddak build main.ddak      # 네이티브 실행 파일
build/ddak --rewind main.ddak   # 에러가 나면 시간 되감기
tests/run.sh vm                 # 테스트: vm, jit, now(되도록 빨리 JIT), aot
```

## 에디터

Zed: 명령 팔레트에서 `zed: install dev extension`을 고르고 이 저장소의 `editors/zed` 폴더를 연다. 색, 개요, 자동 들여쓰기, snippet이 되고, `main` 옆의 실행 버튼은 PATH의 `ddak`을 쓴다. 문법은 `editors/tree-sitter-ddak`에 있다.

## 구조

| 파일 | 역할 |
|---|---|
| `src/lexer.cpp`, `parser.cpp` | 소스 → AST |
| `src/compiler.cpp` | 타입 검사, 바이트코드 생성 |
| `src/vm.cpp`, `sched.cpp`, `runtime.cpp` | VM, goroutine, 객체 |
| `src/llvm.cpp` | 바이트코드 → LLVM (JIT, AOT) |
| `src/nd.h`, `numddak.cpp`, `sycl.cpp` | 배열. CPU와 GPU가 같은 코드를 쓴다 |
| `src/builtins.cpp`, `modules.cpp`, `net.cpp`, `bigint.cpp`, `number.cpp` | 내장 함수, 모듈, 숫자 타입 |
| `src/python.cpp` | Python 연동 (CPython을 실행할 때 연다) |
| `src/port.cpp` | Linux, macOS, Windows의 차이 |
| `src/ffi.cpp`, `qt.cpp`, `gui.cpp`, `webview.cpp` | 필요할 때만 불러오는 플러그인 |

macOS와 Windows에서 빌드하는 방법은 [.github/workflows/build.yml](.github/workflows/build.yml)에 있다.

라이선스: GPLv3
