
cmake_minimum_required(VERSION 3.22)
project(kpp C CXX)

set(CMAKE_C_STANDARD 23)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(KPP_STATIC "Build static library" ON)
option(KPP_SHARED "Build shared library" ON)

if(NOT KPP_STATIC AND NOT KPP_SHARED)
    message(FATAL_ERROR "At least one library type must be enabled")
endif()

set(KPP_SOURCES
    src/function.cpp
    src/interpreter.cpp
    src/lexer.cpp
    src/o_struct.cpp
    src/object.cpp
    src/parser.cpp
    src/token.cpp
    src/capi.cpp)

find_package(PkgConfig REQUIRED)
pkg_check_modules(FFI REQUIRED IMPORTED_TARGET libffi)

# static lib
if(KPP_STATIC)
    add_library(kpp_static STATIC ${KPP_SOURCES})

    target_include_directories(kpp_static PUBLIC include)

    target_compile_definitions(kpp_static PUBLIC KPP_STATIC)

    target_link_libraries(kpp_static PRIVATE PkgConfig::FFI)

    set_target_properties(kpp_static PROPERTIES
        OUTPUT_NAME kpp)

    install(TARGETS kpp_static
        ARCHIVE DESTINATION lib)
endif()

# shared lib
if(KPP_SHARED)
    add_library(kpp_shared SHARED ${KPP_SOURCES})

    target_include_directories(kpp_shared PUBLIC include)

    target_compile_definitions(kpp_shared PRIVATE KPP_BUILD)

    target_link_libraries(kpp_shared PRIVATE PkgConfig::FFI)

    set_target_properties(kpp_shared PROPERTIES
        OUTPUT_NAME kpp)

    install(TARGETS kpp_shared
        LIBRARY DESTINATION lib
        RUNTIME DESTINATION bin)
endif()

# executable
if(NOT KPP_STATIC AND NOT KPP_SHARED)
    add_executable(kpp
        src/main.cpp
        ${KPP_SOURCES})

    target_include_directories(kpp PRIVATE include)
    target_link_libraries(kpp PRIVATE PkgConfig::FFI)

else()
    add_executable(kpp src/main.cpp)

    if(KPP_STATIC)
        target_link_libraries(kpp PRIVATE kpp_static)
    else()
        target_link_libraries(kpp PRIVATE kpp_shared)
    endif()
endif()

install(TARGETS kpp
    RUNTIME DESTINATION bin)
