# Mods' side of the game's code, run at configure on the patched copy of the decomp before it is compiled. The Vita
# loads no mod plugins; what is here is kept because it decides how the game's code is compiled.
#
# kf4_mods_unstatic: the game's static functions are made exported, in the patched copy: `static` taken off each
# file-scope function's definition and declarations. Left static: the `static inline` helpers the patches add
# (wrap_angle: the game inlined those too), and a static name two files define (a helper a patch copied; the
# configure's log names them).
#
# kf4_mods_game_interface: the game's interface for mods, as one ID: a hash of the game's headers (patched) and every
# function's prototype.

# a file-scope static function's declaration or definition: `static`, its type, its name, then '(' (a variable's
# name is never followed by one)
set(KF4_MOD_STATIC_FUNCTION "\nstatic ([A-Za-z_][A-Za-z0-9_ \t*]*[ *])([A-Za-z_][A-Za-z0-9_]*)\\(")

# the static functions a file defines or declares, each once
function(kf4_mods_static_names text out_var)
    string(REGEX MATCHALL "${KF4_MOD_STATIC_FUNCTION}" found "\n${text}")
    set(names)
    foreach(match IN LISTS found)
        string(REGEX REPLACE "${KF4_MOD_STATIC_FUNCTION}" "\\1" type "${match}")
        string(REGEX REPLACE "${KF4_MOD_STATIC_FUNCTION}" "\\2" name "${match}")
        if(NOT type MATCHES "^inline[ \t]")
            list(APPEND names ${name})
        endif()
    endforeach()
    list(REMOVE_DUPLICATES names)
    set(${out_var} ${names} PARENT_SCOPE)
endfunction()

# A name two files define static (a helper a patch copied) would be defined twice once exported: it stays static
# in both, and can't be hooked.
function(kf4_mods_unstatic game_dir)
    file(GLOB_RECURSE sources ${game_dir}/*.c)
    set(all)
    foreach(source IN LISTS sources)
        file(READ ${source} text)
        kf4_mods_static_names("${text}" names)
        list(APPEND all ${names})
    endforeach()
    list(SORT all)
    set(previous "")
    set(twice)
    foreach(name IN LISTS all)
        if(name STREQUAL previous)
            list(APPEND twice ${name})
        endif()
        set(previous ${name})
    endforeach()
    foreach(source IN LISTS sources)
        file(READ ${source} text)
        kf4_mods_static_names("${text}" names)
        if(NOT names)
            continue()
        endif()
        set(text "\n${text}")
        foreach(name IN LISTS names)
            if(NOT name IN_LIST twice)
                string(REGEX REPLACE "\nstatic ([A-Za-z_][A-Za-z0-9_ \t*]*[ *]${name}\\()" "\n\\1" text "${text}")
            endif()
        endforeach()
        string(SUBSTRING "${text}" 1 -1 text)
        file(WRITE ${source} "${text}")
    endforeach()
    list(REMOVE_DUPLICATES twice)
    if(twice)
        message(STATUS "Mods: static in more than one game file, so not hookable: ${twice}")
    endif()
endfunction()

function(kf4_mods_game_interface game_dir out_var)
    file(GLOB_RECURSE headers RELATIVE ${game_dir} ${game_dir}/*.h)
    list(SORT headers)
    set(all "")
    foreach(header IN LISTS headers)
        file(READ ${game_dir}/${header} text)
        string(APPEND all "== ${header}\n${text}")
    endforeach()
    # every function's definition line: its prototype (the decomp writes each on one line)
    file(GLOB_RECURSE sources RELATIVE ${game_dir} ${game_dir}/*.c)
    list(SORT sources)
    foreach(source IN LISTS sources)
        file(READ ${game_dir}/${source} text)
        string(REGEX MATCHALL "\n[A-Za-z_][A-Za-z0-9_ \t*]*[ *][A-Za-z_][A-Za-z0-9_]*\\([^\n;{}]*\\)[ \t]*{" protos
            "\n${text}")
        string(APPEND all "== ${source}\n${protos}\n")
    endforeach()
    string(REPLACE "\r" "" all "${all}") # (the same on a Windows checkout)
    string(SHA256 hash "${all}")
    string(SUBSTRING ${hash} 0 12 hash)
    set(${out_var} ${hash} PARENT_SCOPE)
endfunction()
