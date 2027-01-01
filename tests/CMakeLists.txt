# libraries used by the .kpp files in native/
set(KPP_TEST_LIBS ${CMAKE_CURRENT_BINARY_DIR}/lib)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${KPP_TEST_LIBS})

add_library(clib SHARED native/clib.c)
target_link_libraries(clib PRIVATE Threads::Threads)
add_library(cpplib SHARED native/cpplib.cpp)
add_library(plugin SHARED native/plugin.c)
target_include_directories(plugin PRIVATE ${PROJECT_SOURCE_DIR}/include)
if(APPLE)
    # the symbols of kpp.h come from the executable
    target_link_options(plugin PRIVATE -undefined dynamic_lookup)
endif()
# clib has no optimization, to find errors in the arguments
target_compile_options(clib PRIVATE -O0)

set(native_tests c plugin)
if(KPP_CPP)
    list(APPEND native_tests c_inline cpp templates)
elseif(NOT KPP_OBJC)
    list(APPEND native_tests only_c)
endif()

# Objective-C needs Apple's runtime: objc_msgSend and ARC.
# In Linux, tests/objc_gnustep.sh does the same with GNUstep
if(APPLE AND KPP_OBJC)
    enable_language(OBJC)
    add_library(objclib SHARED native/objclib.m)
    target_compile_options(objclib PRIVATE -fobjc-arc)
    target_link_libraries(objclib PRIVATE "-framework Foundation")
    list(APPEND native_tests objc)
endif()

foreach(name basics collections errors jit modules scopes structs syntax)
    add_test(NAME language/${name}
        COMMAND kpp ${CMAKE_CURRENT_SOURCE_DIR}/language/${name}.kpp)
    if(KPP_JIT)
        # everything as machine code, and nothing
        foreach(option 0 1)
            add_test(NAME language/${name}/jit=${option}
                COMMAND kpp ${CMAKE_CURRENT_SOURCE_DIR}/language/${name}.kpp)
            set_tests_properties(language/${name}/jit=${option} PROPERTIES
                ENVIRONMENT "KPP_JIT=${option}")
        endforeach()
    endif()
endforeach()
foreach(name ${native_tests})
    add_test(NAME native/${name}
        COMMAND kpp -I ${KPP_TEST_LIBS} ${CMAKE_CURRENT_SOURCE_DIR}/native/${name}.kpp
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/native)
    # the code compiled by the test must be from this build
    set_tests_properties(native/${name} PROPERTIES
        ENVIRONMENT "KPP_CACHE=${CMAKE_CURRENT_BINARY_DIR}/cache")
    if(KPP_JIT)
        add_test(NAME native/${name}/jit=1
            COMMAND kpp -I ${KPP_TEST_LIBS} ${CMAKE_CURRENT_SOURCE_DIR}/native/${name}.kpp
            WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/native)
        set_tests_properties(native/${name}/jit=1 PROPERTIES
            ENVIRONMENT "KPP_CACHE=${CMAKE_CURRENT_BINARY_DIR}/cache;KPP_JIT=1"
            # after the other one, which has already called the compiler
            DEPENDS native/${name})
    endif()
endforeach()

add_executable(test_embed_c embed.c $<TARGET_OBJECTS:kpp_objects>)
add_executable(test_embed_cpp embed.cpp $<TARGET_OBJECTS:kpp_objects>)
set(programs embed_c embed_cpp)
if(KPP_CPP)
    add_executable(test_decls decls_test.cpp $<TARGET_OBJECTS:kpp_objects>)
    target_compile_options(test_decls PRIVATE -w)
    list(APPEND programs decls)
endif()
foreach(name ${programs})
    target_include_directories(test_${name} PRIVATE ${PROJECT_SOURCE_DIR}/include)
    target_link_libraries(test_${name} PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
    set_target_properties(test_${name} PROPERTIES LINKER_LANGUAGE CXX ENABLE_EXPORTS ON)
    add_test(NAME ${name} COMMAND test_${name})
endforeach()

add_test(NAME cli COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/cli.sh $<TARGET_FILE:kpp>)

# random signatures, called in both directions
find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
    foreach(seed 1 2)
        set(source ${CMAKE_CURRENT_BINARY_DIR}/abi_fuzz_${seed}.cpp)
        add_custom_command(OUTPUT ${source}
            COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/abi_fuzz.py 120 ${seed} > ${source}
            DEPENDS abi_fuzz.py)
        add_executable(test_abi_${seed} ${source} $<TARGET_OBJECTS:kpp_objects>)
        target_include_directories(test_abi_${seed} PRIVATE ${PROJECT_SOURCE_DIR}/include)
        target_link_libraries(test_abi_${seed} PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
        target_compile_options(test_abi_${seed} PRIVATE -w)
        add_test(NAME abi/${seed} COMMAND test_abi_${seed})

        if(NOT KPP_CPP)
            continue()
        endif()
        # random classes: layout, virtual bases and virtual tables
        set(source ${CMAKE_CURRENT_BINARY_DIR}/class_fuzz_${seed}.cpp)
        add_custom_command(OUTPUT ${source}
            COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/class_fuzz.py 25 ${seed} > ${source}
            DEPENDS class_fuzz.py)
        add_executable(test_classes_${seed} ${source} $<TARGET_OBJECTS:kpp_objects>)
        target_include_directories(test_classes_${seed} PRIVATE ${PROJECT_SOURCE_DIR}/include)
        target_link_libraries(test_classes_${seed} PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
        target_compile_options(test_classes_${seed} PRIVATE -w -O0)
        add_test(NAME classes/${seed} COMMAND test_classes_${seed})
    endforeach()
endif()
