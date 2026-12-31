# Python 모듈 쓰기

설치된 Python 패키지를 `import`해서 쓴다. CPython이 프로그램 안에서 실행된다.

```cpp
import numpy as np, matplotlib.pyplot as plt@python;
import DataFrame@pandas@python;

int main() {
    auto a = np.arange(12).reshape(3, 4);
    cout << a[1:, 0] << " " << a.sum() << endl;

    auto df = DataFrame({{"이름", {"a", "b", "a"}}, {"점수", {1, 2, 3}}});
    for (auto [이름, 묶음] : df.groupby("이름")) cout << 이름 << " " << 묶음["점수"].mean() << endl;
}
```

## import

| Ddak | Python |
|---|---|
| `import torch@python;` | `import torch` |
| `import numpy as np@python;` 또는 `import numpy@python as np;` | `import numpy as np` |
| `import torch.nn as nn, json@python;` | `import torch.nn as nn, json` |
| `import DataFrame, Series as S@pandas@python;` | `from pandas import DataFrame, Series as S` |
| `import Linear@torch.nn@python;` | `from torch.nn import Linear` |

- `*`로 전부 가져올 수는 없다.
- 소스 파일과 같은 폴더의 `.py` 파일도 가져온다. `ddak build`로 만든 프로그램은 실행 파일이 있는 폴더에서 찾는다.
- `import`는 `main`보다 먼저 실행된다. 모듈이 없으면 설치 명령을 알려 주고 멈춘다.

## 값

Python에서 온 값의 타입은 모두 `python.Value`다. 보통은 `auto`로 받는다. 속성, 호출, `[ ]`, 연산자, `for`는 Python과 같다.

```cpp
model.train(true);                       // 메서드
df.sort_values(by = "점수", ascending = false);  // 이름 있는 인자
a[0, 1:3] = 99;                          // 슬라이스와 여러 차원
layer.name = "첫째";
x += 1;
for (auto [k, v] : d.items()) cout << k << v << endl;
if (x == nullptr) ...                    // None인지
```

- `/`는 Python처럼 실수 나눗셈이다. `7 / x`에서 `x`가 Python의 2면 3.5.
- `**`와 `//`, `in`, `@`는 없다. `np.power(a, 2)`, `d.__contains__(k)`, `np.matmul(a, b)`처럼 쓴다.
- 비교의 결과도 Python 값이라서 `a[a > 5]`가 된다. `if`에 바로 넣을 수 있다.

### 타입 변환

필요한 곳에서 자동으로 바뀐다. `int n = x;`, `vector<double> v = a.tolist();`, `f(x)` 모두 된다.

| Ddak | Python |
|---|---|
| `bool` `int` `bigint` `double` `string` | `bool` `int` `int` `float` `str` |
| `number` | `int` 또는 `float` |
| `vector`, `set`, `map` | `list`, `set`, `dict` |
| `pair` | `tuple` |
| `struct` | `dict` (받을 때는 멤버 이름과 같은 속성을 가진 객체도 됨) |
| `json.Value` | 그에 맞는 값 |
| `nullptr` | `None` |

- 인자 자리의 `{1, 2, 3}`은 `list`, `{{"a", 1}, {"b", 2}}`는 `dict`가 된다.
- 바꿀 때는 복사한다. `np.array(v)`를 고쳐도 `v`는 그대로다.
- 숫자를 `string`으로 바꾸려면 `to_string(x)`. 자동으로는 안 된다.
- `int`에 들어가지 않는 숫자는 에러가 난다. 소수는 버린다.
- 람다는 넘길 수 없다. `python.eval("lambda x: x * 2")`처럼 Python 함수를 만들어서 넘긴다.

## 에러

Python 예외는 Ddak의 에러가 된다. 받지 않으면 줄 번호와 함께 멈춘다.

```cpp
auto [r, err] = json.loads("{");      // 값과 에러
auto [a, b, err] = f(x);              // 값 두 개를 나누고 에러
auto [err] = model.save("a.pt");      // 에러만
if (err) cout << err << endl;         // 파이썬 FileNotFoundError: ...
```

마지막 이름은 언제나 에러다. 값 두 개만 나눠 받는 `auto [a, b] = f(x);`는 `b`가 에러가 되니 `auto [a, b, err]`로 쓴다.

## Python 코드 직접 쓰기

```cpp
import python;

python.exec("def twice(x):\n    return x * 2");
cout << python.eval("twice")(21) << endl;
cout << python.version() << endl;
```

`@python`으로 무엇이든 가져왔으면 `import python;`은 쓰지 않아도 된다.

## 어떤 Python을 쓰나

`ddak`을 빌드하거나 설치할 때 Python은 필요 없다. 처음 쓸 때 다음 순서로 찾는다.

1. 환경 변수 `DDAK_PYTHON`에 적은 경로
2. `PATH`의 `python3`
3. `PATH`의 `python`

가상 환경(venv, conda, uv)을 켜고 실행하면 그 환경의 패키지를 쓴다. `ddak build`로 만든 프로그램도 실행하는 컴퓨터의 Python을 같은 방법으로 찾는다.

Python의 공유 라이브러리(libpython)가 있어야 한다. Debian과 Ubuntu에서는 `sudo apt install python3-dev`. pyenv로 만든 Python은 `PYTHON_CONFIGURE_OPTS=--enable-shared`로 설치한 것이어야 한다.

## 알아 둘 것

- Python 함수가 실행되는 동안 다른 goroutine은 멈춘다. Python이 만든 스레드는 계속 돈다.
- 호출마다 변환이 있으므로, 큰 배열을 원소 하나씩 다루는 것보다 NumPy나 torch의 함수로 한 번에 처리하는 것이 빠르다.
- `sort(v.begin(), v.end())`와 `map`의 key에는 `python.Value`를 쓸 수 없다. 비교 함수를 넘기거나 Ddak 타입으로 바꾼다.
