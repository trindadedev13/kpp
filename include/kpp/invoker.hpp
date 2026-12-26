#pragma once

#include <vector>

#include "kpp/object/object.hpp"

namespace kpp
{

// function depends on invoker.
// this invoker has a lot of
// potential circular deps, we need to improve it soon
struct function;

struct invoker
{
    virtual ~invoker() = default;
    virtual obj::object_ref<object> invoke_function(function const &fn,
                                                    obj::object_ref<object> self,
                                                    std::vector<obj::object_ref<object>> args) = 0;
};

} // namespace kpp
