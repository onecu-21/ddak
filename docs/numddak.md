# 배열: numddak와 sycl

`numddak`는 NumPy처럼 쓰는 배열이고, `sycl`은 같은 배열을 GPU에서 돌린다. 둘은 함수와 문법이 같아서, `import` 한 줄만 바꾸면 GPU로 간다.

```ddak
import numddak as np; // CPU
// import sycl as np;  // GPU

int main() {
    np.Array a = {{1, 2, 3}, {4, 5, 6}};
    cout << a * 2 + 1 << endl;
    cout << a.sum() << " " << a.mean(0) << endl;
}
```

## 만들기

| | |
|---|---|
| `np.Array a = {{1, 2}, {3, 4}};` `np.array({1, 2, 3})` | 값으로. `vector`도 된다 |
| `np.zeros(3)` `np.zeros({2, 3})` `np.ones(...)` `np.full({2, 2}, 7)` | 채워서 |
| `np.arange(10)` `np.arange(2, 10, 3)` `np.linspace(0, 1, 5)` | 차례대로 |
| `np.eye(3)` `np.zeros_like(a)` `np.ones_like(a)` | |
| `np.rand({2, 3})` `np.randn(100)` `np.randint(0, 10, 5)` `np.seed(1)` | 난수. 0~1, 정규분포, 정수(끝은 빼고) |

타입은 `float32` `float64` `int32` `int64` `bool8`이고 마지막에 쓴다: `np.zeros(3, np.float32)`, `np.array({1, 2}, np.float32)`. 쓰지 않으면 소수는 `float64`, 정수는 `int64`이다. 바꿀 때는 `a.astype(np.int32)`.

## 계산

- `+ - * / %`와 비교는 원소마다 한다. `/`는 정수 배열도 소수가 된다. `%`의 부호는 NumPy처럼 뒤의 수를 따른다.
- 모양이 다르면 NumPy처럼 늘려서 맞춘다: `{2, 3}` 배열에 `{3}` 배열을 더할 수 있다.
- 조건은 `&` `|` `!`로 잇고 괄호로 묶는다: `(a > 1) & (a < 5)`
- `if`에는 값이 하나인 배열만 쓸 수 있다: `if ((a > 0).all())`

원소마다: `abs sign square sqrt cbrt exp exp2 expm1 log log2 log10 log1p sin cos tan asin acos atan sinh cosh tanh asinh acosh atanh erf floor ceil round trunc isnan isinf isfinite`, 두 개를 받는 `pow maximum minimum atan2 hypot`, 그리고 `where(조건, a, b)` `clip(a, 최소, 최대)`

줄이기: `sum prod max min mean var std any all argmax argmin`. `a.sum()`은 전체, `a.sum(0)`은 축을 따라. `np.sum(a)`로 써도 된다.

행렬: `matmul`(또는 `a.dot(b)`) `norm det inv solve`, `a.T`

그 밖에: `sort argsort cumsum unique concatenate stack`. `sort` `argsort` `cumsum`은 마지막 축을 따라 한다.

## 꺼내고 바꾸기

```ddak
import numddak as np;

int main() {
    auto a = np.arange(12).reshape(3, 4);
    cout << a[1] << endl;          // 둘째 줄
    cout << a[1, 2] << endl;       // 6
    cout << a[0:2, 1:3] << endl;   // 자르기. 시작:끝:간격, 끝은 빼고
    cout << a[:, -1] << endl;      // 마지막 열
    cout << a[a > 5] << endl;      // 조건에 맞는 것만

    a[0, 0] = 100;
    a[1] = 7;                      // 한 줄 전체
    a[a > 50] = 0;
    a[:, 1] += 1;

    double x = a[2, 3];            // 값이 하나면 숫자가 된다
    vector<int> row = a[0];        // vector로
    cout << x << " " << row << endl;
}
```

모양: `a.shape a.ndim a.size a.dtype`, `reshape(2, -1)` `flatten()` `squeeze()` `transpose({2, 0, 1})`

NumPy와 다른 점: **잘라낸 배열과 `reshape`한 배열은 복사본이다.** 고쳐도 원래 배열은 그대로다. 하지만 `b = a`는 같은 배열이므로, 따로 쓰려면 `a.copy()`를 쓴다.

## sycl에만 있는 것

| | |
|---|---|
| `sycl.devices()` `sycl.device()` | 쓸 수 있는 장치들, 지금 쓰는 장치 |
| `sycl.use("gpu")` `sycl.use("cpu")` `sycl.use("Arc")` | 장치 고르기. 이름의 일부도 된다. 배열을 만들기 전에 부른다 |
| `a.get()` | `numddak` 배열로 가져오기. `numddak` 배열을 받는 `sycl` 함수는 알아서 옮긴다 |
| `sycl.sync()` | GPU가 하던 일을 마칠 때까지 기다리기. 시간을 잴 때 쓴다 |

### 속도

Core Ultra 5 125H와 그 안의 Intel Arc GPU에서 잰 시간(ms, 5번 중 가장 빠른 것). `float32`.

| | `numddak` | `sycl` | NumPy 2.2.4 |
|---|---|---|---|
| `a * b + a`, 2천만 개 | 28 | 7.3 | 24 |
| `sin(a)`, 2천만 개 | 15 | 2.5 | 31 |
| `a.sum()`, 2천만 개 | 1.3 | 1.3 | 4.8 |
| `matmul`, 1000×1000 | 22 | 79 | 5.2 |
| 원소 100개 더하기 1000번 | 1.1 | 46 | 0.7 |

빨라지는 것은 배열이 클 때다. 원소가 몇백 개뿐이면 GPU에 일을 시키는 시간이 더 걸려서 `numddak`가 빠르다. 원소를 하나씩 꺼내는 반복문도 GPU에서는 느리다. 행렬 곱셈은 아직 `numddak`가 더 빠르다.

`sort` `argsort` `cumsum` `unique` `inv` `det` `solve`는 `sycl`에서도 CPU로 가져와서 계산한다.

### 필요한 것

`sycl`은 지금 Linux에서 소스로 빌드했을 때만 된다. 릴리스에는 아직 들어 있지 않다. `numddak`는 어디서나 된다.

- **Intel GPU:** Intel oneAPI의 컴파일러(`icpx`)와 GPU 드라이버(`libze-intel-gpu1`, `intel-opencl-icd`). `cmake`가 `icpx`를 찾으면 `sycl` 모듈도 같이 빌드한다.
- **NVIDIA GPU:** `icpx`에는 NVIDIA용 부품이 없다. 대신 [intel/llvm의 nightly](https://github.com/intel/llvm/releases)와 CUDA로 빌드한다.

```bash
cmake -S . -B build -G Ninja -DDDAK_SYCL_COMPILER=~/sycl_linux/bin/clang++ -DDDAK_SYCL_TARGETS=spir64,nvptx64-nvidia-cuda
ninja -C build
```

AMD GPU는 지원하지 않는다.
