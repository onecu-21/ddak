# TODO

2026-12-24, 0.3.0 기준. 끝나면 `[x]`로 바꾸거나 지운다. 언어 설계는 [SPEC.md](SPEC.md)에 있다.

## 버그

- [ ] **macOS: C++ 예외를 못 잡고 죽음.** VM과 JIT에서 C++ 라이브러리가 던진 예외가 `err`로 오지 않고 프로그램이 끝난다. AOT는 된다.
  실패하는 테스트는 `errors/cppthrow`, `lang/error`. `src/ffi.cpp`의 `DwarfInterpreter`로는 고쳐지지 않았다.

## 플랫폼

- [ ] macOS 릴리스. 위의 예외 버그를 고친 다음, `release` 작업이 macOS도 기다리게 바꾼다
- [ ] Windows: C/C++ `import`
- [ ] Windows: `webview` (WebView2)
- [ ] Windows ARM: `ddak build` 확인. 지금 설치 검사는 실행만 본다
- [ ] Windows ARM: 미리 만든 설치 파일. 지금은 소스에서 빌드해서 오래 걸린다
- [ ] LLVM 19가 없는 배포판(Alpine, Arch)에서 C/C++ `import`
- [ ] Windows 설치 파일 서명 (SmartScreen 경고)

## 언어와 모듈

- [ ] `thread`: 여러 CPU 코어를 쓰는 병렬 실행. 지금은 goroutine이 모두 OS 스레드 하나에서 돈다
- [ ] `http` 서버: HTTPS, chunked 업로드
- [ ] `sycl`: 큰 행렬 곱셈 빠르게. 지금은 이 PC에서 CPU(`numddak`)보다 느리다
- [ ] `sycl`: 실제 NVIDIA GPU에서 확인
- [ ] `sycl`: 릴리스에 넣기. Intel 런타임을 GPL 프로그램과 함께 배포해도 되는지 먼저 확인
- [ ] `sycl`: Windows
- [ ] `numddak`: 파일로 저장하고 읽기(`.npy`)

## 도구

- [ ] `ddak add 주인/저장소`를 실제 GitHub 저장소로 확인. 지금까지는 로컬 git 저장소로만 시험했다
- [ ] Zed 확장: 실행 버튼과 색을 화면에서 확인
- [ ] Zed 확장: 공식 확장 목록에 등록
- [ ] VS Code 확장: 문법 색, 실행 버튼
- [ ] 언어 서버(LSP): 자동 완성, 에러 표시, 정의로 이동

## 정해야 할 것

- [ ] 상속을 넣을지. README에는 객체지향이 아니라고 적혀 있다
- [ ] `template`을 넣을지, 넣는다면 문법
- [ ] Ddak으로 만든 프로그램에 GPL 링크 예외를 줄지. 주지 않으면 `ddak build`로 만든 프로그램을 배포할 때도 GPL을 따라야 할 수 있다
- [ ] macOS 사용자에게 Docker 이미지를 줄지
- [ ] SPEC.md의 `[제안]`들을 `[확정]`으로 바꿀지
