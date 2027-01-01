/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#include "cpplib.hpp"

#include <stdexcept>

namespace geo
{

static int g_alive = 0;
int shape::created = 0;

vec vec::operator+(vec const &o) const
{
    return {x + o.x, y + o.y};
}
vec vec::operator*(float k) const
{
    return {x * k, y * k};
}
bool vec::operator==(vec const &o) const
{
    return x == o.x && y == o.y;
}
float &vec::operator[](int i)
{
    return i ? y : x;
}
float vec::dot(vec const &o) const
{
    return x * o.x + y * o.y;
}
vec operator-(vec a, vec b)
{
    return {a.x - b.x, a.y - b.y};
}

shape::shape(std::string name)
    : m_name{std::move(name)}
{
    g_alive++;
    created++;
}
shape::~shape()
{
    g_alive--;
}
double shape::area() const
{
    return 0;
}
std::string shape::describe() const
{
    return m_name + ":" + std::to_string(static_cast<int>(area()));
}
int shape::scaled(int k)
{
    return k + m_secret;
}
double shape::twice() const
{
    return area() * 2;
}
std::string const &shape::name() const
{
    return m_name;
}
void shape::rename(std::string const &name)
{
    m_name = name;
}
void shape::rename(int number)
{
    m_name = "n" + std::to_string(number);
}
int shape::alive()
{
    return g_alive;
}

circle::circle(double r, std::string name)
    : shape{std::move(name)},
      radius{r}
{
}
double circle::area() const
{
    return 3 * radius * radius;
}

int named::id() const
{
    return base_id;
}
both::both()
    : circle{2}
{
}
int both::id() const
{
    return base_id + 100;
}

element::element(int t) : tag(t) {}
element::~element() = default;
int element::weight() const { return tag; }
solid::solid() : element(1) {}
int solid::density() const { return sides * 2; }
colored::colored() : element(2) {}
int colored::color() const { return tag + 1; }
gem::gem() : element(30) {}
int gem::weight() const { return tag * 2; }
int weigh(element const &e) { return e.weight(); }
int weigh_solid(solid const &s) { return s.weight() + s.density(); }

std::string report(shape const &s)
{
    return "[" + s.describe() + "]";
}
double total_area(std::vector<shape *> const &shapes)
{
    double total = 0;
    for (auto *s : shapes)
        total += s->area();
    return total;
}
int call_scaled(shape *s, int k)
{
    return s->scaled(k);
}
int id_of(named *n)
{
    return n->id();
}

int over(int)
{
    return 1;
}
int over(double)
{
    return 2;
}
int over(std::string const &)
{
    return 3;
}
int over(vec, int k)
{
    return k;
}
std::string join(std::string a, std::string const &b)
{
    return a + b;
}
mode next(mode m)
{
    return m == mode::fill ? mode::stroke : mode::fill;
}
void fails(int code)
{
    throw std::runtime_error{"code " + std::to_string(code)};
}
int call(int (*fn)(int), int v)
{
    return fn(v);
}

} // namespace geo

extern "C" int plain_c(int v)
{
    return v + 1;
}
