# SPDX-License-Identifier: BSD-3-Clause
#
# casckit_embed_pins(<out.inc> <pins.json>...): turn the lists of builds, one
# file for each game, into the C++ initializers that src/pins.cpp includes, so
# the binary needs no data file.
# A malformed list stops the configure step.
# string(JSON): https://cmake.org/cmake/help/latest/command/string.html#json

function(_casckit_check value pattern what)
    if(NOT value MATCHES "${pattern}")
        message(FATAL_ERROR "${what}: unexpected value '${value}'")
    endif()
endfunction()

function(_casckit_check_key value what)
    string(LENGTH "${value}" length)
    _casckit_check("${value}" "^[0-9a-f]+$" "${what}")
    _casckit_check("${length}" "^32$" "length of ${what}")
endfunction()

# The PinLists of one file, in the variable out_var.
function(_casckit_read_pins json_path out_var)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${json_path}")
    file(READ "${json_path}" json)

    string(JSON cdn_config GET "${json}" cdn_config)
    _casckit_check_key("${cdn_config}" "${json_path}: cdn_config")

    set(cdns "")
    string(JSON count LENGTH "${json}" cdns)
    math(EXPR last "${count} - 1")
    foreach(i RANGE ${last})
        string(JSON region GET "${json}" cdns ${i} region)
        string(JSON path GET "${json}" cdns ${i} path)
        _casckit_check("${region}" "^[a-z]+$" "${json_path}: region")
        _casckit_check("${path}" "^[A-Za-z0-9/-]+$" "${json_path}: path")
        string(APPEND cdns "    {\"${region}\", {\"${path}\", {")
        string(JSON servers LENGTH "${json}" cdns ${i} servers)
        math(EXPR last_server "${servers} - 1")
        foreach(j RANGE ${last_server})
            string(JSON server GET "${json}" cdns ${i} servers ${j})
            _casckit_check("${server}" "^https://[a-z0-9.-]+$" "${json_path}: server")
            string(APPEND cdns "\"${server}\", ")
        endforeach()
        string(APPEND cdns "}, {}, {}, {")
        string(JSON servers LENGTH "${json}" cdns ${i} plain_servers)
        math(EXPR last_server "${servers} - 1")
        foreach(j RANGE ${last_server})
            string(JSON server GET "${json}" cdns ${i} plain_servers ${j})
            _casckit_check("${server}" "^http://[a-z0-9.-]+$" "${json_path}: plain server")
            string(APPEND cdns "\"${server}\", ")
        endforeach()
        string(APPEND cdns "}}},\n")
    endforeach()

    set(out "")
    string(JSON count LENGTH "${json}" products)
    math(EXPR last "${count} - 1")
    foreach(i RANGE ${last})
        string(JSON product GET "${json}" products ${i} product)
        _casckit_check("${product}" "^[a-z0-9_]+$" "${json_path}: product")
        string(APPEND out "PinList{\"${product}\", \"${cdn_config}\",\n{\n")
        string(JSON builds LENGTH "${json}" products ${i} builds)
        math(EXPR last_build "${builds} - 1")
        foreach(j RANGE ${last_build})
            string(JSON build GET "${json}" products ${i} builds ${j} build)
            string(JSON version GET "${json}" products ${i} builds ${j} version)
            string(JSON key GET "${json}" products ${i} builds ${j} build_config)
            _casckit_check("${build}" "^[0-9]+$" "${json_path}: build")
            _casckit_check("${version}" "^[0-9.]+$" "${json_path}: version")
            _casckit_check_key("${key}" "${json_path}: build_config of ${build}")
            string(APPEND out "    {${build}, \"${version}\", \"${key}\"},\n")
        endforeach()
        string(APPEND out "},\n{\n${cdns}}},\n")
    endforeach()

    set(${out_var} "${out}" PARENT_SCOPE)
endfunction()

function(casckit_embed_pins out_path)
    set(out "// Generated from the build lists by cmake/EmbedPins.cmake.\n")
    foreach(json_path IN LISTS ARGN)
        _casckit_read_pins("${json_path}" lists)
        string(APPEND out "${lists}")
    endforeach()
    # Rewrites the file only when it changed.
    file(CONFIGURE OUTPUT "${out_path}" CONTENT "${out}" @ONLY)
endfunction()
