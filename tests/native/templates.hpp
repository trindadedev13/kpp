/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
/* Nothing here is in a library: templates, inline functions and classes */
#pragma once
#include <algorithm>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace tpl
{

template <typename T>
T biggest(T a, T b)
{
    return a < b ? b : a;
}
template <typename T, typename U = T>
U convert(T v)
{
    return static_cast<U>(v);
}
template <int N>
int constant()
{
    return N;
}

template <typename T>
class box
{
public:
    box() = default;
    explicit box(T v) : value(v) {}
    T get() const { return value; }
    void set(T v) { value = v; }
    template <typename U>
    U as() const { return static_cast<U>(value); }
    template <typename U>
    auto add(U other) const { return value + other; }
    box operator+(box const &o) const { return box(value + o.value); }
    bool operator==(box const &o) const { return value == o.value; }
    static int alive() { return 7; }
    T value{};
};

inline int counter = 0;

/** to be inherited by the language */
template <typename T>
class list_view
{
public:
    explicit list_view(std::string title) : m_title(std::move(title)) { counter++; }
    virtual ~list_view() { counter--; }
    virtual int size() const = 0;
    virtual T at(int i) const = 0;
    virtual std::string label(T const &v, std::string const &prefix) { return prefix + "?"; }
    virtual box<T> boxed(box<T> const &b) { return b; }
    virtual void selected(int) noexcept {}
    virtual char const *kind() { return "view"; }
    int plain() const { return 1; }
    T total() const
    {
        T t{};
        for (int i = 0; i < size(); ++i)
            t = t + at(i);
        return t;
    }
    std::string draw()
    {
        std::string text = m_title + "(" + kind() + "):";
        for (int i = 0; i < size(); ++i)
            text += " " + label(at(i), "#");
        return text;
    }
    std::string const &title() const { return m_title; }
    int level = 3;

private:
    std::string m_title;
};
template <typename T>
T total_of(list_view<T> const &v) { return v.total(); }
template <typename T>
T unwrap(list_view<T> &v, T value) { return v.boxed(box<T>(value)).get(); }
inline void delete_view(list_view<int> *v) { delete v; }

/** inline functions and classes */
inline int twice(int v) { return v * 2; }
static inline double half(double v) { return v / 2; }
constexpr int answer() { return 42; }
inline std::string shout(std::string const &s) { return s + "!"; }
inline auto deduced(int v) { return v + 0.5; }
inline int fails() { throw std::runtime_error("inline error"); }
int not_defined(int v);

class token
{
public:
    token(std::string text, int kind = 1) : m_text(std::move(text)), m_kind(kind) { counter++; }
    token(token const &o) : m_text(o.m_text), m_kind(o.m_kind) { counter++; }
    ~token() { counter--; }
    std::string const &text() const { return m_text; }
    int kind() const;
    token next() const { return token(m_text + "+", m_kind + 1); }
    auto size() const { return m_text.size(); }
    template <typename T>
    T scaled(T by) const { return static_cast<T>(m_kind) * by; }

private:
    std::string m_text;
    int m_kind;
};
inline int token::kind() const { return m_kind; }
inline std::size_t length(token t) { return t.size(); }

struct options
{
    int width = 80;
    std::string title = "none";
    std::vector<int> sizes{1, 2, 3};
    int total() const
    {
        int t = 0;
        for (int s : sizes)
            t += s;
        return t;
    }
};

/** abstract, with everything in the header */
class animal
{
public:
    virtual ~animal() = default;
    virtual std::string sound() const = 0;
    virtual int legs() const { return 4; }
    std::string speak() const { return m_name + ": " + sound(); }

protected:
    explicit animal(std::string name) : m_name(std::move(name)) {}
    std::string m_name;
};
inline std::string ask(animal const &a) { return a.speak() + " " + std::to_string(a.legs()); }

/** the same base by two ways */
struct device
{
    device() { counter++; }
    virtual ~device() { counter--; }
    virtual int id() const { return number; }
    int number = 10;
};
struct reader : virtual device
{
    virtual int read() const { return number + 1; }
    int reads = 1;
};
struct writer : virtual device
{
    virtual int write(int v) { return number += v; }
    int writes = 2;
};
struct disk : reader, writer
{
    int id() const override { return number + 100; }
    double speed = 1.5;
};
inline int id_of(device const &d) { return d.id(); }
inline int read_from(reader const &r) { return r.read(); }
inline reader *make_reader() { return new disk; }

inline namespace v2
{
inline int version() { return 2; }
} // namespace v2

inline std::vector<int> numbers() { return {3, 1, 2}; }
inline int sum(std::vector<int> const &v)
{
    int t = 0;
    for (int i : v)
        t += i;
    return t;
}
inline std::unique_ptr<token> make_token() { return std::make_unique<token>("unique"); }

} // namespace tpl
