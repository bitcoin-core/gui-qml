# Copyright (c) 2026 The Bitcoin Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.

# Writes {"<tag>": <percent>, ...} to OUTPUT: the share of the messages in
# TEMPLATE that each bitcoin_qml_<tag>.ts listed in TS_LIST_FILE translates.
# lrelease ships unfinished entries that have text, so only empty
# translations count as missing.

# Sets <prefix>_<key> for each current message in ts_file, to 1 when it has a
# translation, and lists the keys in <prefix>_keys.
function(read_messages ts_file prefix)
    file(READ "${ts_file}" content)
    # Keep message text from splitting or nesting the CMake lists below.
    string(REPLACE ";" "@semicolon@" content "${content}")
    string(REPLACE "[" "@lbracket@" content "${content}")
    string(REPLACE "]" "@rbracket@" content "${content}")
    string(REPLACE "<context>" ";" contexts "${content}")
    set(keys)
    foreach(context IN LISTS contexts)
        if(NOT context MATCHES "^[ \t\r\n]*<name>([^<]*)</name>")
            continue()
        endif()
        set(name "${CMAKE_MATCH_1}")
        string(REPLACE "<message" ";<message" messages "${context}")
        foreach(message IN LISTS messages)
            if(NOT message MATCHES "^<message"
               OR message MATCHES "<translation type=\"(obsolete|vanished)\""
               OR NOT message MATCHES "<source>([^<]*)</source>")
                continue()
            endif()
            # Last, since every MATCHES above resets CMAKE_MATCH_1.
            set(source "${CMAKE_MATCH_1}")
            set(comment)
            if(message MATCHES "<comment>([^<]*)</comment>")
                set(comment "${CMAKE_MATCH_1}")
            endif()
            string(SHA1 key "${name}\n${source}\n${comment}")
            list(APPEND keys ${key})
            set(translated 0)
            if(message MATCHES "<translation[^>]*>(.*)</translation>")
                string(REGEX REPLACE "</?numerusform[^>]*>" "" text "${CMAKE_MATCH_1}")
                string(STRIP "${text}" text)
                if(NOT text STREQUAL "")
                    set(translated 1)
                endif()
            endif()
            set(${prefix}_${key} ${translated} PARENT_SCOPE)
        endforeach()
    endforeach()
    set(${prefix}_keys ${keys} PARENT_SCOPE)
endfunction()

read_messages("${TEMPLATE}" template)
list(LENGTH template_keys total)

file(STRINGS "${TS_LIST_FILE}" ts_files)
set(entries)
foreach(ts_file IN LISTS ts_files)
    get_filename_component(name "${ts_file}" NAME_WE)
    string(REGEX REPLACE "^bitcoin_qml_" "" tag "${name}")
    read_messages("${ts_file}" locale)
    set(translated 0)
    foreach(key IN LISTS template_keys)
        if(locale_${key})
            math(EXPR translated "${translated} + 1")
        endif()
    endforeach()
    foreach(key IN LISTS locale_keys)
        unset(locale_${key})
    endforeach()
    if(total GREATER 0)
        math(EXPR percent "${translated} * 100 / ${total}")
    else()
        set(percent 0)
    endif()
    list(APPEND entries "\"${tag}\": ${percent}")
endforeach()
list(JOIN entries ", " body)
set(json "{${body}}\n")

if(EXISTS "${OUTPUT}")
    file(READ "${OUTPUT}" previous)
endif()
if(NOT previous STREQUAL json)
    file(WRITE "${OUTPUT}" "${json}")
endif()
