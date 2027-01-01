foreach(name basics collections errors modules scopes structs syntax)
    add_test(NAME language/${name}
        COMMAND kpp ${CMAKE_CURRENT_SOURCE_DIR}/language/${name}.kpp)
endforeach()
