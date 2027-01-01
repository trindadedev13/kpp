/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
#pragma once
#include <cstddef>
#include <memory>
#include <string>
#include <vector>

#define CPPLIB_API __attribute__((visibility("default")))

namespace geo
{

enum class mode : unsigned char
{
    fill = 1,
    stroke = 4,
};

struct vec
{
    float x, y;
    vec operator+(vec const &o) const;
    vec operator*(float k) const;
    bool operator==(vec const &o) const;
    float &operator[](int i);
    float dot(vec const &o) const;
};
vec operator-(vec a, vec b);

class shape
{
public:
    explicit shape(std::string name);
    virtual ~shape();
    virtual double area() const;
    virtual std::string describe() const;
    virtual int scaled(int k);
    double twice() const;

    std::string const &name() const;
    void rename(std::string const &name);
    void rename(int number);

    static int alive();
    static int const limit = 99;
    static int created;

protected:
    std::string m_name;

private:
    int m_secret = 0;
};

class circle : public shape
{
public:
    circle(double radius, std::string name = "circle");
    double area() const override;
    double radius;
};

class named
{
public:
    virtual ~named() = default;
    virtual int id() const;
    int base_id = 5;
};
class both : public circle, public named
{
public:
    both();
    int id() const override;
};

/** the same base by two ways */
class element
{
public:
    explicit element(int tag);
    virtual ~element();
    virtual int weight() const;
    int tag;
};
class solid : public virtual element
{
public:
    solid();
    virtual int density() const;
    int sides = 3;
};
class colored : public virtual element
{
public:
    colored();
    virtual int color() const;
};
class gem : public solid, public colored
{
public:
    gem();
    int weight() const override;
};
int weigh(element const &e);
int weigh_solid(solid const &s);

/** calls the virtual methods from C++ */
std::string report(shape const &s);
double total_area(std::vector<shape *> const &shapes);
int call_scaled(shape *s, int k);
int id_of(named *n);

int over(int v);
int over(double v);
int over(std::string const &v);
int over(vec v, int k = 3);

std::string join(std::string a, std::string const &b);
mode next(mode m);
void fails(int code);
int call(int (*fn)(int), int v);

template <typename T>
T ignored(T v)
{
    return v;
}

} // namespace geo

extern "C" int plain_c(int v);
