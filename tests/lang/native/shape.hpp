#pragma once
#include <functional>
#include <ostream>
#include <stdexcept>
#include <string>
#include <vector>
#define SHAPE_MAX 99
namespace shape {
enum Color { Red, Green };
struct Circle { double r; explicit Circle(double r) : r(r) {} void scale(double k) { r *= k; } double area() const { return 3.14159265358979 * r * r; } };
inline std::ostream& operator<<(std::ostream& o, const Circle& c) { return o << "Circle(" << c.r << ")"; }
inline std::vector<int> firstSquares(int n) { std::vector<int> v; for (int i = 1; i <= n; i++) v.push_back(i * i); return v; }
template <class T> T sum(const std::vector<T>& v) { T s{}; for (auto x : v) s += x; return s; }
template <class T> T twice(T x) { return x + x; }
inline void fill(long long& n, std::string& s) { n = 7; s += "!"; }
inline int apply(std::function<long long(long long)> f, int x) { return (int)f(x); }
inline int boom() { throw std::runtime_error("펑"); }
}
