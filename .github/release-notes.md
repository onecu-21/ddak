## 0.3.1

- **배열 모듈 이름이 `np`에서 `numddak`로 바뀌었습니다.** `import numddak as np;`로 쓰면 나머지 코드는 그대로입니다. `import np;`는 더 이상 되지 않습니다. 설명은 [docs/numddak.md](https://github.com/onecu-21/ddak/blob/main/docs/numddak.md)
- **시작할 때 멈추지 않습니다.** 전에는 프로그램 전체를 컴파일한 다음에야 실행을 이어 갔습니다. 이제 자주 도는 함수만 뒤에서 컴파일하고, 그동안 프로그램은 계속 돕니다. 돌고 있는 루프도 중간에 빠른 코드로 갈아탑니다.
- **함수 호출, 람다, 작은 구조체가 빨라졌습니다.** 함수 밖으로 나가지 않는 구조체는 힙에 만들지 않습니다. `ddak build`로 만든 프로그램에도 대부분 적용됩니다.
- 메모리를 처음부터 16MB 잡고 시작합니다. 청소(GC)를 덜 하는 대신 작은 프로그램도 메모리를 조금 더 쓸 수 있습니다.

## 0.3.0

- **NumPy 같은 배열:** `import np;`. `a + b`, `a[1:3, 0]`, `a[a > 5]`, `np.matmul`, `a.sum(0)`, 난수 등. 설명은 [docs/np.md](https://github.com/onecu-21/ddak/blob/v0.3.0/docs/np.md)
- **같은 배열을 GPU에서:** `import sycl as np;`. Intel GPU에서 확인했습니다. **아래 설치 파일에는 들어 있지 않고**, Linux에서 소스로 빌드해야 합니다. NVIDIA용은 컴파일만 확인했습니다.

## 0.2.1

- **한 줄 설치:** Windows는 cmd, PowerShell 5.1, PowerShell 7 어디서든 됩니다. PATH도 등록합니다.
- **미리 만든 것이 없는 컴퓨터**에서는 설치 스크립트가 소스에서 빌드합니다. Alpine, Arch, Debian 12, Windows ARM에서 확인했습니다.
- 언어와 모듈은 0.2.0과 같습니다.

## 0.2에서 새로운 것

- **`gui`가 우리 문법이 됐습니다.** `gui.window("제목") { gui.button("확인") { ... } }`. 변수를 바꾸면 화면이 저절로 바뀝니다. 예전 Qt 방식은 `import qt;`
- **Windows에서도 `gui`와 `qt`가 됩니다.** Qt는 설치 파일에 들어 있습니다.
- **모듈을 점으로 씁니다:** `os.read(...)`, `http.get(...)`. `::`도 그대로 됩니다.
- **일부만 가져오기:** `import read@os;` 뒤에 `read(...)`. Python의 `from os import read`와 같습니다.
- **내 모듈:** `ddak add 파일`, `ddak add 주인/저장소` 뒤에 `import 이름;`
- **`number` 계산:** `number(0.1) + 0.2 == 0.3`이 참이 됩니다.
- **Zed 확장:** 저장소의 `editors/zed`

**0.1에서 올릴 때:** `import gui;`와 `gui::Window`를 쓰던 코드는 `import qt as gui;`로 바꾸면 그대로 됩니다.

macOS 버전은 아직 없습니다.

## 설치

**Windows** (10 1903 이상, x64): cmd나 PowerShell에서 아래 명령을 실행하거나, `ddak-windows-x64-setup.exe`를 받아 실행합니다. 서명이 없어서 SmartScreen 경고가 뜨면 "추가 정보 → 실행"을 누르세요. 설치 뒤 새 터미널에서 `ddak`을 씁니다.

```bat
powershell -c "irm https://raw.githubusercontent.com/onecu-21/ddak/main/install.ps1 | iex"
```

**Linux** (x64, arm64, glibc 2.39 이상: Debian 13, Ubuntu 24.04, Fedora 등). 다른 CPU나 배포판에서는 소스에서 빌드합니다:

```bash
curl -fsSL https://raw.githubusercontent.com/onecu-21/ddak/main/install.sh | sh
```

## 플랫폼별 차이

| | Linux | Windows |
|---|---|---|
| 언어, 표준 모듈, JIT | O | O |
| `ddak build` | g++ 필요 | MSYS2의 g++ 필요 |
| `numddak` | O | O |
| `sycl` | 소스에서 빌드 | 아직 안 됨 |
| `gui`, `qt` | Qt 6 설치 필요 | O |
| C/C++ `import` | g++ 필요 | 아직 안 됨 |
| `webview` | WebKitGTK 4.1 설치 필요 | 아직 안 됨 |
