cmake_minimum_required(VERSION 3.22)
project(kpp VERSION 0.2.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

option(KPP_STATIC "Build static library" ON)
option(KPP_SHARED "Build shared library" ON)
option(KPP_CPP "Use C++ libraries: classes, templates and inline functions" ON)
option(KPP_OBJC "Use Objective-C classes" ON)
option(KPP_JIT "Turn what runs many times into machine code" ON)
option(KPP_TESTS "Build the tests" ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()

include(GNUInstallDirs)
find_package(Threads REQUIRED)

set(KPP_SOURCES
    src/ast.cpp
    src/builtins/collections.cpp
    src/builtins/globals.cpp
    src/builtins/numbers.cpp
    src/builtins/objects.cpp
    src/builtins/pointers.cpp
    src/builtins/strings.cpp
    src/c_api.cpp
    src/compiler.cpp
    src/directives.cpp
    src/ffi/abi.cpp
    src/ffi/bindings.cpp
    src/ffi/ctype.cpp
    src/ffi/decls.cpp
    src/ffi/library.cpp
    src/ffi/marshal.cpp
    src/ffi/toolchain.cpp
    src/interpreter.cpp
    src/jit/jit.cpp
    src/lexer.cpp
    src/object.cpp
    src/parser.cpp
    src/token.cpp
    src/vm.cpp
)

# the bridges that can be left out. Without them only C can be called
set(KPP_DEFINITIONS)
if(KPP_CPP)
    list(APPEND KPP_SOURCES
        src/ffi/class_layout.cpp
        src/ffi/cpp.cpp
        src/ffi/cpp_bridge.cpp
        src/ffi/dynamic.cpp
        src/ffi/glue.cpp)
else()
    list(APPEND KPP_SOURCES src/ffi/no_cpp.cpp)
    list(APPEND KPP_DEFINITIONS KPP_NO_CPP)
endif()
if(KPP_OBJC)
    list(APPEND KPP_SOURCES src/ffi/objc.cpp)
else()
    list(APPEND KPP_SOURCES src/ffi/no_objc.cpp)
    list(APPEND KPP_DEFINITIONS KPP_NO_OBJC)
endif()

if(NOT KPP_JIT)
    list(APPEND KPP_DEFINITIONS KPP_NO_JIT)
endif()

# compiled once, used by the libraries and by the executable. Nothing else is needed: the only
# dependencies are the standard library, threads and dlopen
add_library(kpp_objects OBJECT ${KPP_SOURCES})
target_include_directories(kpp_objects PUBLIC include)
target_link_libraries(kpp_objects PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
target_compile_definitions(kpp_objects PRIVATE ${KPP_DEFINITIONS})
target_compile_options(kpp_objects PRIVATE -Wall -Wextra -Wno-missing-field-initializers)

# static lib
if(KPP_STATIC)
    add_library(kpp_static STATIC $<TARGET_OBJECTS:kpp_objects>)
    target_include_directories(kpp_static PUBLIC include)
    target_link_libraries(kpp_static PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
    set_target_properties(kpp_static PROPERTIES OUTPUT_NAME kpp)
    install(TARGETS kpp_static ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
endif()

# shared lib
if(KPP_SHARED)
    add_library(kpp_shared SHARED $<TARGET_OBJECTS:kpp_objects>)
    target_include_directories(kpp_shared PUBLIC include)
    target_link_libraries(kpp_shared PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
    set_target_properties(kpp_shared PROPERTIES OUTPUT_NAME kpp)
    install(TARGETS kpp_shared
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

# executable. It exports the C API, so C libraries loaded by a program can use kpp.h
add_executable(kpp
    src/main.cpp
    src/cli/bindgen.cpp
    src/cli/build.cpp
    src/cli/format.cpp
    src/cli/repl.cpp
    src/cli/test.cpp
    $<TARGET_OBJECTS:kpp_objects>)
target_include_directories(kpp PRIVATE include)
target_link_libraries(kpp PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
set_target_properties(kpp PROPERTIES ENABLE_EXPORTS ON)

install(TARGETS kpp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(DIRECTORY c DESTINATION ${CMAKE_INSTALL_DATADIR}/kpp)

if(KPP_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
