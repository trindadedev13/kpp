/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Aquiles Trindade
 */
/* kpp/embed.hpp, and more than one interpreter in different threads */
#undef NDEBUG
#include <cassert>
#include <cstdio>
#include <thread>

#include "kpp/embed.hpp"

int main()
{
    kpp::engine k;
    int total = 0;
    k.set("add",
          [&](int v)
          {
              total += v;
          });
    k.set("join",
          [](std::string a, std::vector<int> b)
          {
              return a + std::to_string(b.size());
          });
    k.set("name", "world");
    k.set("list", std::vector<double>{1, 2.5});
    k.eval("add(5) add(6)");
    assert(total == 11);
    assert(k.eval<std::string>("join(name, [1, 2])") == "world2");
    assert(k.eval<std::vector<double>>("list.push(4)").size() == 3);
    k.eval("work twice(x) { x * 2 }");
    assert(k.call<int>("twice", 21) == 42);
    assert(!k.eval<std::optional<int>>("null"));

    bool failed = false;
    try
    {
        k.eval("join(1)");
    }
    catch (kpp::script_error const &e)
    {
        failed = !e.trace.empty();
    }
    assert(failed);

    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t)
        threads.emplace_back(
            [&k]
            {
                kpp::engine mine;
                for (int i = 0; i < 200; ++i)
                {
                    assert(mine.eval<int>("let a = 1 a + 1") == 2);
                    k.eval("add(1)");
                }
            });
    for (auto &t : threads)
        t.join();
    assert(total == 811);
    std::puts("embed++ ok");
}
