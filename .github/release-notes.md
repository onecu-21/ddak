C++처럼 쓰는데 헤더도 `delete`도 빌드 설정도 없는 언어, Ddak(딸깍)의 첫 릴리스입니다.

## 설치

**Windows** (10 1903 이상, x64): `ddak-windows-x64-setup.exe`를 받아 실행합니다. 서명이 없어서 SmartScreen 경고가 뜨면 "추가 정보 → 실행"을 누르세요. 설치 뒤 새 터미널에서 `ddak`을 씁니다.

**Linux** (x64, arm64, glibc 2.39 이상: Debian 13, Ubuntu 24.04 …), **macOS** (15 이상, Apple Silicon):

```bash
curl -fsSL https://raw.githubusercontent.com/onecu-21/ddak/main/install.sh | sh
```

## 써 보기

```cpp
int main() { cout << "딸깍" << endl; }
```

```bash
ddak main.ddak           # 실행
ddak build main.ddak     # 네이티브 실행 파일 (g++ 또는 Xcode 명령줄 도구 필요)
```

## 플랫폼별 차이

| | Linux | macOS | Windows |
|---|---|---|---|
| 언어, 표준 모듈, JIT | O | O | O |
| `ddak build` | O | O | MSYS2의 g++ 필요 |
| C/C++ `import` | g++ 필요 | Xcode 명령줄 도구 필요 | 아직 안 됨 |
| `gui` | Qt 6 설치 필요 | `brew install qt` 필요 | 아직 안 됨 |
| `webview` | WebKitGTK 4.1 설치 필요 | 아직 안 됨 | 아직 안 됨 |
