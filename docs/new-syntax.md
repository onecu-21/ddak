# Ddak 0.2의 새 문법

1. [모듈은 점으로](#모듈은-점으로)
2. [필요한 것만 가져오기](#필요한-것만-가져오기)
3. [내 모듈 만들기](#내-모듈-만들기)
4. [gui](#gui)
5. [0.1 코드 옮기기](#01-코드-옮기기)

## 모듈은 점으로

```ddak
import os;
import json;

int main() {
    auto [text, err] = os.read("config.json");
    if (err) {
        cout << err << endl;
        return 1;
    }
    json.Value config = json.parse(text);
    cout << config["name"] << endl;
}
```

`os::read(...)`처럼 `::`로 써도 된다. enum 값은 `Color::Red`처럼 `::`로 쓴다.

모듈과 이름이 같은 변수를 선언하면 그 뒤로는 변수를 뜻한다.

## 필요한 것만 가져오기

`import 이름@모듈;`로 가져오면 모듈 이름 없이 쓴다.

```ddak
import read, write as save@os;
import cbrt@math;

int main() {
    auto [err] = save("hello.txt", "딸깍");
    if (!err) cout << read("hello.txt") << endl;
    cout << cbrt(27) << endl;
}
```

| Python | Ddak |
|---|---|
| `import os` | `import os;` |
| `import json as j` | `import json as j;` |
| `from os import read` | `import read@os;` |
| `from os import read as r, write` | `import read as r, write@os;` |
| `from math import *` | `import *@math;` |

- 내 파일에서도 된다: `import area@"geometry";`
- `import read@os;`만 쓰면 `os.size(...)`는 쓸 수 없다. 둘 다 쓰려면 `import os;`도 적는다.
- `gui`는 `import gui;`로만 쓴다.

## 내 모듈 만들기

`calc.ddak`:

```ddak
int twice(int x) { return x * 2; }
private int secret() { return 42; }   // 밖에서는 안 보인다
```

추가하고 나면 어느 폴더에서든 `import calc;`로 쓴다.

```bash
ddak add calc.ddak            # 파일
ddak add 폴더                 # 안에 폴더이름.ddak이나 main.ddak이 있어야 한다
ddak add 주인/저장소          # GitHub
ddak add my-lib as mylib      # 이름 정하기
ddak add calc.ddak --here     # 이 폴더의 modules/에만
ddak list
ddak remove calc
```

찾는 순서는 내장 모듈, 가까운 `modules/` 폴더(위 폴더로 올라가며), `~/.ddak/modules/`이다.
추가한 모듈은 복사본이라서, 원본을 고쳤으면 `ddak add`를 다시 한다.

## gui

```ddak
import gui;

int main() {
    int count = 0;

    gui.window("카운터", 320, 160) {
        gui.label(count).size(32).align("center");
        gui.button("+1") { count++; }
    }
}
```

### 규칙 세 가지

1. **변수가 곧 화면이다.** `count`를 바꾸면 라벨도 바뀐다.
2. **`{ }`의 뜻은 둘 중 하나다.** `window`나 `row`에서는 안에 들어갈 것, `button`에서는 눌렀을 때 할 일이다.
3. **`if`, `for`, 함수를 그대로 쓴다.** 화면용 문법이 따로 없다.

### 기억할 변수는 window 밖에

무슨 일이 생길 때마다 `window`의 `{ }`를 처음부터 다시 실행하고, 달라진 곳만 고친다. 안에서 선언한 변수는 매번 처음 값으로 돌아간다. 파일 읽기처럼 한 번만 할 일도 밖이나 버튼의 `{ }`에 쓴다.

### 입력

값을 바꾸는 위젯에는 변수를 넘긴다. 사용자가 바꾸면 변수가 바뀌고, 변수를 바꾸면 화면이 바뀐다.

```ddak
import gui;

int main() {
    string name, memo;
    int age = 0, volume = 50;
    bool agree = false;
    string color = "빨강";

    gui.window("입력", 360, 420) {
        gui.input(name, "이름") { gui.message("안녕, " + name); }   // Enter를 눌렀을 때
        gui.input(age, "나이");                                     // int라서 숫자만 들어간다
        gui.textarea(memo, "메모");
        gui.checkbox("동의", agree);
        gui.select({"빨강", "파랑"}, color);
        gui.slider(volume, 0, 100);
        gui.progress(volume);
        gui.button("보내기").enabled(agree) { gui.close(); }
    }
    cout << name << " " << age << endl;   // 창을 닫으면 여기로 온다
}
```

`checkbox`, `select`, `slider`, `textarea`에 `{ }`를 붙이면 값이 바뀔 때 실행된다.

### 배치와 내 부품

부품은 그냥 함수다. 값을 바꿔야 하면 참조(`&`)로 받는다.

```ddak
import gui;

struct Player { string name; int score = 0; };

void row(Player& p) {
    gui.row {
        gui.label(p.name + ": " + to_string(p.score));
        gui.button("+1") { p.score++; }
    }
}

int main() {
    vector<Player> players = {Player{"철수"}, Player{"영희"}};

    gui.window("점수판") {
        for (auto& p : players) row(p);
        if (players.empty()) gui.label("아무도 없음");
        gui.button("추가") { players.push_back(Player{"새 친구"}); }
    }
}
```

### 시간, 키보드, 다른 창

```ddak
import gui;

int main() {
    int seconds = 0;
    bool run = true;

    gui.window("타이머", 240, 120) {
        gui.label(seconds).size(40).align("center");
        gui.timer(1000) { if (run) seconds++; }      // 1초마다
        gui.key("Space") { run = !run; }
        gui.button("정보") {
            gui.window("정보") {                     // 닫을 때까지 앞 창은 기다린다
                gui.label("Space를 누르면 멈춘다");
                gui.button("닫기") { gui.close(); }
            }
        }
    }
}
```

오래 걸리는 일은 `go`로 돌린다. 버튼의 `{ }`에서 바로 하면 끝날 때까지 창이 멈춘다.

```ddak
import gui;
import http;

int main() {
    string status = "대기 중";

    gui.window("받기") {
        gui.label(status);
        gui.button("받기") {
            status = "받는 중...";
            go [&] {
                auto [r, err] = http.get("https://example.com");
                status = err ? "실패" : to_string(r.status);
            }();
        }
    }
}
```

### 전체 목록

| 담는 것 | |
|---|---|
| `gui.window("제목", 너비, 높이) { }` | 창. 닫힐 때까지 여기서 기다린다 |
| `gui.row { }` `gui.column { }` | 가로, 세로 |
| `gui.grid(3) { }` | 한 줄에 3개씩 |
| `gui.scroll { }` `gui.group("제목") { }` | 스크롤, 제목 있는 테두리 |

| 보여 주는 것 | |
|---|---|
| `gui.label(값)` | 문자열이나 숫자 |
| `gui.image("a.png")` `gui.progress(70)` | 이미지, 진행률(0~100) |
| `gui.line()` `gui.space()` `gui.space(20)` | 선, 남는 자리 채우기, 20픽셀 띄우기 |

| 받는 것 | `{ }`가 실행될 때 |
|---|---|
| `gui.button("이름")` | 눌렀을 때 |
| `gui.input(변수, "안내")` | Enter를 눌렀을 때 |
| `gui.textarea(변수, "안내")` | 바뀔 때 |
| `gui.checkbox("이름", 변수)` | 바뀔 때 |
| `gui.select({"a", "b"}, 변수)` | 바뀔 때. 변수가 `string`이면 고른 값, `int`면 순서(0부터) |
| `gui.slider(변수, 최소, 최대)` | 바뀔 때 |
| `gui.timer(밀리초)` `gui.key("Space")` | 시간마다, 키를 눌렀을 때 |

| 함수 | |
|---|---|
| `gui.message("글")` | 알림 창 |
| `gui.confirm("글")` | 예를 누르면 `true` |
| `gui.close()` | 창 닫기 |

모양은 뒤에 이어 붙인다: `gui.button("삭제").color("red").width(100) { ... }`

| 모양 | |
|---|---|
| `.color("red")` `.background("#eeeeee")` | 글자색, 배경색 |
| `.size(20)` `.bold()` | 글자 크기, 굵게 |
| `.width(100)` `.height(40)` | 크기 |
| `.align("center")` | `"left"` `"center"` `"right"` |
| `.gap(8)` `.padding(12)` | 담는 것의 사이 간격, 안쪽 여백 |
| `.enabled(조건)` `.tooltip("설명")` `.password()` | 누를 수 있는지, 설명, 글자 숨기기 |

### 헷갈리기 쉬운 것

- `return`은 그 `{ }`만 끝낸다. `main`이 끝나지 않는다.
- 버튼의 `{ }`에서는 `gui.label` 같은 위젯을 만들 수 없다. 변수를 바꾸고, 화면에서 `if`로 보여 준다. 새 창은 열 수 있다.

## 0.1 코드 옮기기

`gui::Window`를 쓰던 코드는 첫 줄만 바꾸면 그대로 돌아간다. Qt 방식은 이제 `qt` 모듈이다.

```ddak
import qt as gui;   // 전에는 import gui;

int main() {
    auto win = new gui::Window("창", 320, 160);
    win->add(new gui::Label("그대로 된다"));
    win->run();
}
```
