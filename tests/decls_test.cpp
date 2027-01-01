/*
 * The same source is compiled by the C++ compiler and read by our declaration parser,
 * then symbols, sizes, offsets and virtual table slots must match.
 */
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <string>
#include <vector>

#include "kpp/ffi/decls.hpp"

#define BOTH(name, ...)                                                                            \
    __VA_ARGS__                                                                                    \
    static char const name[] = #__VA_ARGS__;

#if defined(__APPLE__)
/** without weak, the linker hides inline constructors and virtual methods */
#    define USED __attribute__((used, noinline, weak))
#else
#    define USED __attribute__((used, noinline))
#endif

BOTH(cpp_source,
namespace geo {
    enum Kind { Round = 4, Flat, Big = Round << 3 };
    enum class Mode : unsigned char { A, B = 7 };
    struct Vec { float x, y; };
    struct Mixed { char a; double b; short c[3]; Vec v; };
    class Shape {
    public:
        USED explicit Shape(int id, char const *name = nullptr) : m_id(id), m_name(name) {}
        USED virtual ~Shape() {}
        USED virtual double area() const { return 0; }
        USED virtual void move(Vec const &by, Vec *out = nullptr) {}
        USED int id() const { return m_id; }
        USED static int count(int a, long b) { return 1; }
        USED Shape &self() { return *this; }
        USED Shape *clone(Shape const &other, Shape *a, Shape const *b, Shape &c) { return a; }
        USED bool operator==(Shape const &o) const { return true; }
        USED Vec operator+(Vec v) const { return v; }
        USED double &operator[](int i);
    protected:
        int m_id;
        char const *m_name;
        char m_tail;
    };
    class Named {
    public:
        USED virtual char const *title() const { return ""; }
        USED virtual ~Named() {}
        int extra;
    };
    class Circle : public Shape, public Named {
    public:
        USED Circle(double r) : Shape(1), radius(r) {}
        USED double area() const override { return radius; }
        USED virtual void grow(double by) {}
        USED char const *title() const override { return "circle"; }
        char flag;
        double radius;
        unsigned bits : 3;
        unsigned more : 7;
        int last;
    };
    class Tail : public Shape {
    public:
        char packed_in_tail;
    };
    struct Empty {};
    struct WithEmpty : Empty { int x; };
    namespace deep {
        USED inline void f(Vec, Vec *, Vec const *, Shape &, Kind, Mode, Mode *) {}
    }
    USED inline Vec g(Vec a, int (*cb)(Vec, int), void (*other)(Vec, int), int (*again)(Vec, int)) { return a; }
}
USED inline void s1(std::string a, std::string const &b, std::string *c, std::string const &d) {}
USED inline std::string s2(std::vector<int> const &v, std::vector<int> *w, std::vector<std::string> &x) { return ""; }
USED inline std::string s3(int a) { return ""; }
USED inline std::string s4(std::vector<geo::Vec> *v) { return ""; }
USED inline void n1(unsigned char, signed char, unsigned short, unsigned, long, unsigned long, long long, unsigned long long, bool, float, wchar_t) {}
USED inline void n2(char const *const *a, char **b, void *c, void const *d, int (&e)[4], int &&f, char const *const *g) {}
USED inline void n3(int first, ...) {}
USED inline geo::Vec operator*(geo::Vec a, float b) { return a; }
)


USED double &geo::Shape::operator[](int)
{
    static double d;
    return d;
}

BOTH(c_source,
typedef struct { unsigned char r, g, b, a; } Color;
struct node { struct node *next; union { int i; double d; char text[12]; }; Color color; int (*callback)(struct node *, void *); };
typedef struct node node_t;
struct bits { unsigned a : 3; unsigned b : 30; char c; unsigned short d : 9; unsigned long e : 40; int f; };
struct __attribute__((packed)) tight { char a; int b; double c; };
struct matrix { float m[4][4]; };
)

using namespace kpp::ffi;

static int failures = 0;
#define CHECK(cond)                                                                                \
    do                                                                                             \
    {                                                                                              \
        if (!(cond))                                                                               \
        {                                                                                          \
            failures++;                                                                            \
            std::printf("FAIL line %d: %s\n", __LINE__, #cond);                                    \
        }                                                                                          \
    } while (0)

static std::size_t offset(char const *type, char const *field)
{
    auto f = parse_type(type)->find_field(field);
    return f ? f->offset : 9999;
}

template <typename T>
static void **vtable(T *obj)
{
    return *reinterpret_cast<void ***>(obj);
}

int main()
{
    /** the attributes are macros, so they aren't expanded in the string */
    std::string src = cpp_source;
    for (std::size_t at; (at = src.find("USED ")) != std::string::npos;)
        src.erase(at, 5);
    auto decls = parse_declarations(src, {.cpp = true});

    std::size_t symbols = 0;
    auto check_symbol = [&](cpp_function const &fn)
    {
        symbols++;
        /** compilers may emit just one of the two constructors */
        if (!dlsym(RTLD_DEFAULT, fn.symbol.c_str()) &&
            (fn.base_symbol.empty() || !dlsym(RTLD_DEFAULT, fn.base_symbol.c_str())))
        {
            failures++;
            std::printf("FAIL no symbol %s for %s\n", fn.symbol.c_str(), fn.name.c_str());
        }
    };
    for (auto const &f : decls.functions)
        check_symbol(f.fn);
    for (auto const &t : decls.types)
        if (t.type->cls)
            for (auto const &m : t.type->cls->methods)
                if (!m.is_defaulted)
                    check_symbol(m);
    CHECK(symbols == 27);

    CHECK(parse_type("geo::Mixed")->size == sizeof(geo::Mixed));
    CHECK(offset("geo::Mixed", "v") == offsetof(geo::Mixed, v));
    CHECK(parse_type("geo::Shape")->size == sizeof(geo::Shape));
    CHECK(parse_type("geo::Named")->size == sizeof(geo::Named));
    CHECK(parse_type("geo::Circle")->size == sizeof(geo::Circle));
    CHECK(parse_type("geo::Tail")->size == sizeof(geo::Tail));
    CHECK(parse_type("geo::WithEmpty")->size == sizeof(geo::WithEmpty));
    CHECK(parse_type("geo::Empty")->size == sizeof(geo::Empty));

    geo::Circle c{2};
    auto at = [&](void const *p)
    {
        return static_cast<std::size_t>(static_cast<char const *>(p) - reinterpret_cast<char *>(&c));
    };
    CHECK(offset("geo::Circle", "flag") == at(&c.flag));
    CHECK(offset("geo::Circle", "radius") == at(&c.radius));
    CHECK(offset("geo::Circle", "last") == at(&c.last));
    CHECK(offset("geo::Circle", "extra") == at(&c.extra));
    CHECK(base_offset(*parse_type("geo::Circle"), *parse_type("geo::Named")) ==
          at(static_cast<geo::Named *>(&c)));

    auto const &circle = *parse_type("geo::Circle")->cls;
    for (auto const &m : circle.methods)
        if (m.is_virtual && m.type == cpp_function::kind::method)
            CHECK(vtable(&c)[m.slot] == dlsym(RTLD_DEFAULT, m.symbol.c_str()));

    long long big = 0;
    for (auto const &k : decls.constants)
        if (k.name == "Big")
            big = k.value.i;
    CHECK(big == geo::Big);

    parse_declarations(c_source, {});
    CHECK(parse_type("Color")->size == sizeof(Color));
    CHECK(parse_type("struct node")->size == sizeof(node));
    CHECK(offset("node", "d") == offsetof(node, d));
    CHECK(offset("node_t", "callback") == offsetof(node, callback));
    CHECK(parse_type("struct bits")->size == sizeof(bits));
    CHECK(offset("struct bits", "f") == offsetof(bits, f));
    CHECK(parse_type("tight")->size == sizeof(tight));
    CHECK(parse_type("matrix")->size == sizeof(matrix));

    CHECK(parse_type("int (*)(char const *, ...)")->declare("f") == "int (*f)(const char *, ...)");
    CHECK(parse_type("void (*(*)(int, void (*)(int)))(int)")->declare("signal") ==
          "void (*(*signal)(int, void (*)(int)))(int)");
    CHECK(parse_type("double[2][3]")->declare("m") == "double m[2][3]");

    declarations macros;
    parse_macros("#define A 0x10\n#define B (A << 2 | 1)\n#define C \"x\" \"y\"\n#define D 1.5f\n"
                 "#define E ((unsigned char)-1)\n#define F(x) x\n#define G unknown\n#define H ~0u\n",
                 macros);
    CHECK(macros.constants.size() == 6);
    CHECK(macros.constants[1].value.i == 65);
    CHECK(macros.constants[2].value.s == "xy");
    CHECK(macros.constants[3].value.d == 1.5);
    CHECK(macros.constants[4].value.i == 255);

    std::printf(failures ? "FAILED\n" : "decls ok (%zu symbols)\n", symbols);
    return failures != 0;
}
