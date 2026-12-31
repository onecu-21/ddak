# Ddak (딸깍) 언어 설계

확장자 `.ddak`, 실행 `ddak main.ddak` [확정]

C++ 스타일 문법의 인터프리터 언어. 헤더 없음.

`[확정]`은 정한 것, `[제안]`은 아직 확인이 필요한 것. 구현하면서 정하거나 바꾼 것은 맨 아래 "구현 상태"에 있음.

## 입출력 [확정]

- C++ 방식: `cin >> a >> b;`, `cout << x << endl;`
- [제안] 스트림 연산자는 내장. `while (cin >> x)` 지원
- [제안] 짧은 서식: `cout << pi:.2;`
- C++ 서식: `fixed` `scientific` `setprecision` `setw` `setfill` `left` `right` `hex` `oct` `boolalpha`

## 문자열 [확정]

- 내장 `string`, **바이트 우선**
- `size()`, `s[i]`, `substr`, `find`는 바이트 기준 (`"가".size() == 3`)
- [제안] `split`, `join`, `trim`, `chars()` 내장
- [제안] `"a" + "b"` 허용, `"score: " + 10`은 에러 (`to_string` 사용)

## 컨테이너 [확정]

- `vector`는 C++ 방식: 대입은 값 복사, 공유는 참조 `&`
- [제안] 범위를 벗어나면 줄 번호와 함께 에러
- [확정] 이름과 동작은 C++을 따름: `set` `map` `unordered_set` `unordered_map` `stack` `queue` `deque` `priority_queue` `pair`
- `set<T, greater<T>>`, `priority_queue<T, vector<T>, greater<T>>`, 비교 함수는 `bool operator()(a, b)`가 있는 `struct`도 됨
- `struct`는 `operator<`가 있으면 `set`/`map`의 키, `priority_queue`, `sort`에 사용. `unordered_` 쪽은 그냥 됨
- 반복자는 없음. `find` 대신 `s.contains(x)`. 값을 바로 꺼내는 `*s.begin()`, `*s.rbegin()`, `m.begin()->first`, `s.erase(s.begin())`는 됨
- `auto [값, err] = s.lower_bound(x)`. `map`이면 값은 `pair<키, 값>`
- 다른 컨테이너에서 만들기: `set<int> s(v.begin(), v.end())`

## 숫자 타입 [확정: C/C++과 같음]

- `short` 16, `int` 32, `long` `long long` 64비트와 각각의 `unsigned`, `char`, `float`, `double`, `size_t`, `int8_t` ~ `uint64_t`
- 섞어 쓸 때의 변환, 리터럴(`1LL`, `1u`, `1.5f`, `0b101`, 8진수 `017`)도 C++과 같음. `long`과 `long long`은 같은 타입
- 넘치면 잘림 (`int`는 2의 보수로 돌아감). C++에서는 부호 있는 타입이 넘치면 정의되지 않은 동작
- C++과 다른 점: `size()`는 부호 있는 `long long`. `v.size() - 1`이 빈 벡터에서도 `-1`이고, 못 찾은 위치 `-1`과 바로 비교됨
- [확정] `bigint`: 크기 제한이 없는 정수. GMP로 계산
  - `bigint x = 5;`, `bigint("123...")`, `bigint("0xff")`. `long long`에 안 들어가는 정수 리터럴은 그대로 `bigint`
  - `+ - * / % & | ^ ~ << >>`, 비교, `++`, `+=`, `cin`, `cout`, `to_string`, 조건문. `/`와 `%`는 `int`처럼 0 쪽으로 버림
  - `abs` `min` `max` `gcd` `lcm` `sqrt`(정수 제곱근) `pow(b, e)` `pow(b, e, m)`(나머지 거듭제곱)
  - 정수는 자동으로 `bigint`가 됨. 반대는 `(long long)x`로 직접 바꾸고, 범위를 벗어나면 에러. `double`과는 섞어 계산할 수 없음
  - `vector` `map` `set`의 원소, `sort` `sum`, `json`(자릿수 그대로), `memo`에도 씀. C/C++로는 못 넘김
- [확정] `number`: 정수와 실수를 오가는 숫자 하나
  - [제안] 값으로 정해짐: 64비트에 들어가는 정수면 정확한 정수, 아니면 `double`. `0.5 + 0.5`는 다시 정수 `1`
  - [제안] `/`는 진짜 나눗셈: `number(6) / 2`는 `3`, `number(7) / 2`는 `3.5`. `7 / 2`는 두 쪽 다 `int`라서 C++처럼 `3`
  - [제안] 0으로 나누면 에러. 64비트를 넘으면 `double`이 됨 (정확해야 하면 `bigint`)
  - [제안] `int` `double` 등과는 양쪽으로 자동 변환. 정수 타입으로 갈 때 소수점 아래는 버리고, 범위를 벗어나면 에러. `bigint`와는 직접 변환
  - [제안] 계산 결과가 오차 범위 안에서 13자리 이하 십진수와 같으면 그 값이 됨: `number(0.1) + 0.2 == 0.3`, `0.1`을 열 번 더하면 정수 `1`, `number(1) % 0.1`은 `0`. `1/3`처럼 딱 떨어지지 않는 값은 그대로 둠. `double`은 C++ 그대로
  - [제안] 비교는 정확함: `number(9007199254740993) != 9007199254740992.0`
  - [제안] 출력은 정수면 전부, 실수면 유효숫자 15자리. `fixed`, `setprecision`을 쓰면 그대로 따름
  - [제안] `is_int(x)`, `number("3.5")`, `floor` `ceil` `round` `abs` `pow` `min` `max`는 결과도 `number`. 비트 연산은 없음
- `using ll = long long;`, `typedef`, `(int)x`, `int(x)`, `static_cast<int>(x)`

## struct와 함수 [확정: C++과 같음]

- 생성자 `P(int a) : x(a) {}`, 위임, `explicit`, 멤버 초기값 `int n = 3;`. 생성자가 없으면 `P{1, 2}`
- 연산자 오버로딩: 멤버, 바깥 함수, `friend`. `operator<<(ostream&, ...)`, `operator>>(istream&, ...)`, `[]`, `()` 포함
- `operator<` 하나로 `>` `<=` `>=`도 됨. `==`는 안 만들어도 멤버끼리 비교
- 함수 오버로딩과 기본 인자 `int f(int a, int b = 5)`. 고르는 규칙은 C++과 같고, 애매하면 에러
- 문자열 리터럴은 `string`이라서 `f(bool)`과 `f(string)` 중 `f("a")`는 `string` (C++은 `bool`)
- `T&` 반환: `int& at(int i)`. 지역 변수의 참조를 반환하면 에러
- `switch`: C++처럼 `break`가 없으면 다음 `case`로 이어짐. `string`도 됨. 한 `case`에서 선언한 변수는 다음 `case`에서 안 보임
- `enum`, `enum class`. `enum class`는 `cout`으로 이름이 출력됨
- 없음: 소멸자, `static` 멤버, 상속, `virtual`, `template`, `namespace`

## 알고리즘 [확정: 내장, 범위는 인덱스]

- import 없이 사용. 반복자 대신 인덱스 `[l, r)`: `sort(v)`, `sort(v, l, r)`, `sort(v, l, r, 비교 함수)`
- `vector`와 `string`에 사용. 위치를 돌려주는 함수는 인덱스를 돌려줌
- 못 찾으면 `-1` (`find`, `find_if`, 빈 범위의 `max_element`). `lower_bound`, `upper_bound`는 C++처럼 `r`
- 정렬/탐색: `sort` `stable_sort` `nth_element` `is_sorted` `lower_bound` `upper_bound` `binary_search` `max_element` `min_element` `next_permutation` `prev_permutation`
- 세기/찾기: `find` `find_if` `count` `count_if` `any_of` `all_of` `none_of`
- 바꾸기: `reverse` `rotate` `shuffle` `fill` `iota` `transform` `partial_sum` `unique` `remove` `remove_if`
- 계산: `accumulate` `sum` `for_each` `gcd` `lcm` `clamp` `max({a, b, c})`
- `unique`, `remove`, `remove_if`는 C++과 달리 크기까지 줄이고, 지운 개수를 돌려줌
- `transform`, `partial_sum`은 그 자리에서 바꿈
- `rotate(v, l, 가운데, r)`, `nth_element(v, l, 가운데, r)`는 C++과 같은 순서. `v.erase(l, r)`도 됨

## 메모리 [확정: GC]

- `new`만 사용, `delete` 없음
- [제안] 포인터는 `new`로 만든 객체나 `nullptr`만 가리킴
- [제안] 포인터 연산과 지역 변수의 `&x` 금지

## 모듈 [확정: 헤더 없음, import]

- `#include`, 전처리기, 전방 선언 없음
- [제안] `import "utils/math";` (import를 쓴 파일 기준 경로, 확장자 생략)
- [제안] `import "geometry" as geo;` → `geo.Point`
- [확정] 모듈 안의 것은 점으로: `os.read(...)`, `json.Value`. `::`도 됨. 같은 이름의 변수를 선언하면 그 뒤로는 변수
- [확정] 일부만 가져오기: `import read, write as w@os;` 뒤에는 `read(...)`, `w(...)`. Python의 `from os import read`와 같음
  - [제안] `import *@math;`는 전부. 내 파일도 됨: `import area@"geometry";`. `gui`는 안 됨
- [확정] 내가 만든 모듈도 `import 이름;`. `ddak add 파일|폴더|주인/저장소`로 추가하고 `ddak list`, `ddak remove 이름`
  - [제안] 찾는 순서: 내장 모듈, 이 파일의 폴더부터 위로 올라가며 `modules/`, `~/.ddak/modules/`
  - [제안] 모듈은 `이름.ddak`이거나, `이름.ddak`이나 `main.ddak`이 든 폴더. 에러가 있으면 추가하지 않음
- [확정] Python 모듈: `import torch@python;`, `import DataFrame@pandas@python;` (`from pandas import DataFrame`). CPython을 프로그램 안에서 실행함. 설명은 `docs/python.md`
  - [제안] 별칭은 `import numpy as np@python;`, 이름이 하나면 `import numpy@python as np;`도 됨. `*`는 안 됨
  - [제안] Python 값의 타입은 `python.Value` 하나. Ddak 타입과는 양쪽으로 자동 변환. `/`는 Python처럼 실수 나눗셈
  - [제안] Python 예외는 `err`로. `auto [이름, err]`에서 마지막은 언제나 에러
  - [제안] Python은 빌드에 필요 없음. 실행할 때 `DDAK_PYTHON`, `python3`, `python` 순서로 찾아 그 라이브러리를 엶
- [제안] 전이되지 않음, 순환 import 허용, 숨길 것은 `private`

## C/C++ 연동 [확정: 지원]

- [제안] `import <cmath>;`, `import "sqlite3.h" link "sqlite3";`
- [제안] Clang 내장 (`clang::Interpreter`)
- [제안] 라이브러리가 만든 객체는 그 라이브러리의 해제 규칙을 따름
- 주의: C++ 쪽에서 포인터를 잘못 쓰면 인터프리터가 죽을 수 있음

## 기본 제공 라이브러리 [확정: http 내장, libcurl 포함]

- 설치 없이 사용. [제안] `import http;`는 내장 모듈, `import "utils";`는 내 파일
- `http` 클라이언트는 libcurl 기반
- [제안] libcurl을 직접 쓰는 `import curl;`도 제공
- [제안] `http` 서버는 cpp-httplib (libcurl은 클라이언트 전용)
- [제안] 필수: `json`, `os`, `time`
- [확정] 파일 함수는 따로 `fs`를 두지 않고 `os`에: `read` `write` `append` `exists` `is_dir` `size` `remove` `mkdir` `copy` `rename` `list`
- [확정] `math`: C++ `<cmath>`와 같은 이름을 `math.`로. 아래 함수 중 첫 줄은 import 없이도 됨 (`bigint` 포함)
  - `sqrt` `pow` `floor` `ceil` `round` `fabs` `sin` `cos` `tan` `asin` `acos` `atan` `atan2` `exp` `log` `log2` `log10` `hypot` `fmod` `abs` `min` `max` `clamp` `gcd` `lcm`
  - [제안] `math.`만: `cbrt` `trunc` `llround` `sinh` `cosh` `tanh` `asinh` `acosh` `atanh` `exp2` `expm1` `log1p` `erf` `erfc` `tgamma` `lgamma` `remainder` `copysign` `fma` `lerp` `isnan` `isinf` `isfinite` `degrees` `radians`
  - [제안] 정수: `isqrt` `is_prime`, 결과가 `bigint`인 `factorial` `comb` `perm`
  - [제안] 상수: `math.pi` `e` `tau` `phi` `sqrt2` `ln2` `ln10` `inf` `nan`
- [확정] `numddak`: NumPy 같은 배열 (`import numddak as np;`). `sycl`: 같은 배열을 GPU에서 (SYCL. Intel과 NVIDIA, AMD는 지원하지 않음)
  - [제안] 두 모듈의 함수와 문법은 같음: `import sycl as np;`. 설명은 `docs/numddak.md`
  - [제안] `a[1:3, 0]` 같은 슬라이스는 이 배열에만. 잘라낸 것과 `reshape`한 것은 복사본
  - [제안] 값이 하나인 배열은 숫자로, 숫자와 `vector`는 배열로 자동 변환
- [제안] 다음: `regex`, `random`, `thread` / 나중: `sqlite`, `crypto`

## 동시성 [확정: Go 방식]

- [제안] `go f(x);`, `channel<T>`, `select`, `wait_group`, `mutex`
- [제안] `go`에 넘긴 값은 복사. 참조 `&` 인자는 금지, 공유는 `channel`이나 포인터로
- [제안] 인터프리터가 직접 스케줄링. 처음에는 OS 스레드 1개
- [제안] 블로킹 I/O(`http`, `cin`, `sleep`)는 다른 goroutine에 양보

## GUI [확정]

- `webview`: Tauri 방식. 화면은 HTML/CSS/JS, 로직은 이 언어
  - [제안] OS 내장 웹뷰 사용, `webview/webview` 라이브러리 기반
- `qt`: 이 언어 코드만으로 화면 설계
  - [확정] 위젯을 선언하고, 이벤트에 함수나 코드를 연결 (Qt 방식)
  - [확정] 백엔드는 Qt
  - [확정] 구조는 Qt식, 이름은 우리의 짧은 이름 (`qt.Button`, `on_click`)
- [확정] `gui`: 우리 문법으로 화면 설계
  - `gui.window("제목", 320, 180) { gui.label(msg); gui.button("확인") { ... } }`. `new`, 콜백, `run()`이 없음
  - [확정] `window` `row` `column` `grid` `scroll` `group`의 `{ }`는 안에 들어갈 것, `button` 등의 `{ }`는 눌렀을 때 할 일
  - [확정] 변수가 곧 화면: 변수를 바꾸면 화면이 바뀌고, `input` `checkbox` `slider` `select` `textarea`는 넘긴 변수를 바꿈
  - [확정] 화면 코드에 `if`, `for`, 함수를 그대로 씀
  - [확정] 모양은 뒤에 이어 붙임: `.color("red").width(100)`. `background` `size` `bold` `height` `tooltip` `enabled` `align` `gap` `padding` `password`
  - [제안] 무슨 일이 있을 때마다 `window`의 `{ }`를 처음부터 다시 실행하고 달라진 곳만 고침. 계속 기억할 변수는 밖에 선언
  - [제안] `return`은 그 `{ }`만 끝냄. `input`의 `{ }`는 Enter를 눌렀을 때, `checkbox` `slider` `select` `textarea`는 값이 바뀌었을 때
  - [제안] `label` `progress` `image` `line` `space` `timer(ms) { }` `key("Space") { }` `message` `confirm` `close`. 창 안에서 연 창은 닫을 때까지 기다림

## 라이선스 [확정: GPL]

- [제안] GPLv3 (LLVM과 OpenSSL 3의 Apache 2.0은 GPLv2와 호환되지 않음)
- 미정: 이 언어로 만든 사용자 프로그램에 링크 예외를 줄지

## 실행 방식 [확정: 인터프리터 + JIT + AOT, LLVM]

- [제안] `ddak main.ddak` 실행(VM, 자주 도는 함수는 JIT), `ddak build main.ddak` AOT 컴파일
- [제안] JIT는 LLVM ORC
  - 뜨거운 함수만 다른 스레드에서 컴파일하고, 그동안 VM이 계속 실행한다. 돌고 있는 루프는 중간에 갈아탄다(OSR)
  - 늘 같은 함수로 가던 람다 호출은 인라인한다. 함수 밖으로 나가지 않는 구조체는 힙에 만들지 않는다(탈출 분석)
- [제안] 개발 순서: VM → AOT → JIT
- [제안] goroutine은 각자 스택을 갖는 코루틴으로 구현 (네이티브 코드도 중간에 전환 가능하게). 스택은 Boehm GC에 등록
- [제안] 시간 되감기를 넣는다면 VM 모드에서만

## 조건과 반복 [확정: C++과 같음]

- 숫자, 포인터, `cin`, `error`는 조건에 바로 사용. `string`, `vector`는 에러 (`empty()` 사용)
- 조건 안 선언: `if (int x = f())`, `while (auto p = next())`, `if (auto [v, err] = f(); err)`
- `for (int i = 0, j = n; i < j; i++, j--)`, `for (int x : {1, 2, 3})`, `for (int k = 2; auto x : v)`
- C++에 없는 짧은 `for` [확정]. `->`는 양 끝을 모두 포함하고, 왼쪽이 크면 거꾸로 센다
  - `for (10)`: 10번. 0이나 음수면 돌지 않음
  - `for (i: 1 -> 10)`: 1에서 10까지. `for (i: 10 -> 1)`: 10에서 1까지
  - `for (10 -> 1)`: 변수 없이 10번
  - 방향은 실행할 때 값으로 정하므로 `n`이 0이면 `for (i: 1 -> n)`은 1, 0 두 번 돈다
  - 횟수와 범위는 정수나 `char`이고 처음 한 번만 계산한다. `i`는 매번 새 변수라서 본문에서 바꿔도 횟수는 그대로
  - 범위 안의 포인터 멤버는 괄호로 묶는다: `for (i: 1 -> (p->n))`
- 쉼표 연산자 `while (cin >> n, n)`, `and` `or` `not`, `cin.fail()` `eof()` `good()` `clear()` `ignore()`
- C++과 다른 점: 조건에서 선언한 이름을 본문에서 다시 선언해도 에러가 아님

## 에러 처리 [확정: `auto [값, err]`]

- `try`/`catch`/`throw` 없음. 에러는 `error` 타입의 값. 없으면 `nullptr`
- 내장 함수와 C++ 함수: `auto [text, err] = os.read("a.txt");`, 값이 없는 함수는 `auto [err] = os.write(...);`
- `err`로 받지 않으면 줄 번호를 보여주고 종료
- 식 안의 어느 내장 함수가 실패해도 `err`로 옴: `auto [n, err] = stoi(os.read("n.txt"));`
- 실패하면 값은 기본값 (`0`, `""`, `nullptr`)
- 직접 만든 함수는 `pair<T, error>`를 반환. `return 값;`, `return err;`, `return error("메시지");`
- `err`는 조건에 바로 쓸 수 있고, `err.what()`은 메시지
- 같은 곳에서 `err`를 다시 받으면 재사용. 안 쓸 값은 `_`
- 범위를 벗어난 인덱스, 0으로 나누기, `nullptr` 접근은 코드 실수이므로 받을 수 없고 바로 종료. 콜백 안에서 난 에러도 같음

## 구현 [제안]

- C++ + Boehm GC
- `string`, `vector<T>`는 내부에서 `std::string`, `std::vector` 사용
- C/C++ `import`가 있을 때만 Clang 로드
- 코어 인터프리터를 먼저 만들고 연동은 다음 단계

## 간판 기능 후보 [미정]

- 시간 되감기 디버깅 (`back`, `why`)
- `watch` 변수
- 입력 한 줄 선언: `input int n, vector<int> v[n];`
- 함수 옆 예제 테스트: `example (1, 2) -> 3`
- `memo` 함수

## 아직 안 정한 것

상속, `template`

## 구현 상태

위 내용은 아래를 빼고 모두 구현되어 있고, VM · JIT · AOT가 같은 테스트를 통과함.

구현하지 않은 것

- `thread` 모듈: 실행기가 OS 스레드 1개라서 병렬 실행은 안 됨. goroutine으로 동시 실행은 됨
- 상속, `template`: 설계가 정해지지 않음
- `http` 서버의 HTTPS와 chunked 업로드

제안과 다르게 만든 것

- `string`, `vector`는 `std::` 타입이 아니라 GC가 관리하는 자체 구조. C++로 넘길 때 변환(복사)함
- `http` 서버는 cpp-httplib 대신 직접 구현. goroutine과 맞물려 돌게 하려는 것
- `webview`는 `webview/webview` 대신 WebKitGTK를 직접 사용

구현하면서 정한 것

- `bool` 출력은 C++처럼 `1`/`0`. `vector`, `map`, `struct`도 `cout`으로 출력됨
- 함수 타입은 `func<반환, 인자...>`. 예: `func<int, int, int>`
- `[=]`로 캡처한 변수는 바꿀 수 없음. `[&]`로 캡처한 변수는 함수가 끝나도 살아 있음
- C++ 객체는 GC가 나중에 정리함. 파일처럼 닫는 시점이 중요하면 직접 `close()`
- C++ 예외도 `err`로 받을 수 있음. 받지 않으면 실행 에러
- 시간 되감기는 `ddak --rewind`로 켬
- 네이티브 실행 파일은 `libgc`, `libcurl` 등 시스템 라이브러리가 필요하고, `qt`/`webview`는 Ddak 플러그인도 필요함
