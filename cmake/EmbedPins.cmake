# SPDX-License-Identifier: BSD-3-Clause
#
# casckit_embed_pins(<pins.json> <out.inc>): turn a pin list into the C++
# initializer that src/pins.cpp includes, so the binary needs no data file.
# A malformed list stops the configure step.
# string(JSON): https://cmake.org/cmake/help/latest/command/string.html#json

function(_casckit_check value pattern what)
    if(NOT value MATCHES "${pattern}")
        message(FATAL_ERROR "${what}: unexpected value '${value}'")
    endif()
endfunction()

function(casckit_embed_pins json_path out_path)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${json_path}")
    file(READ "${json_path}" json)
    set(hex32 "^[0-9a-f]+$")

    string(JSON product GET "${json}" product)
    _casckit_check("${product}" "^[a-z0-9_]+$" "${json_path}: product")
    set(out "// Generated from the pin list by cmake/EmbedPins.cmake.\nPinList{\"${product}\",\n{\n")

    string(JSON count LENGTH "${json}" builds)
    math(EXPR last "${count} - 1")
    foreach(i RANGE ${last})
        string(JSON build GET "${json}" builds ${i} build)
        string(JSON version GET "${json}" builds ${i} version)
        _casckit_check("${build}" "^[0-9]+$" "${json_path}: build")
        _casckit_check("${version}" "^[0-9.]+$" "${json_path}: version")
        string(APPEND out "    {${build}, \"${version}\"")
        foreach(field build_config cdn_config exe_ekey)
            string(JSON key GET "${json}" builds ${i} ${field})
            string(LENGTH "${key}" length)
            _casckit_check("${key}" "${hex32}" "${json_path}: ${field}")
            _casckit_check("${length}" "^32$" "${json_path}: length of ${field}")
            string(APPEND out ", \"${key}\"")
        endforeach()
        string(APPEND out "},\n")
    endforeach()
    string(APPEND out "},\n{\n")

    string(JSON count LENGTH "${json}" cdns)
    math(EXPR last "${count} - 1")
    foreach(i RANGE ${last})
        string(JSON region GET "${json}" cdns ${i} region)
        string(JSON path GET "${json}" cdns ${i} path)
        _casckit_check("${region}" "^[a-z]+$" "${json_path}: region")
        _casckit_check("${path}" "^[a-z0-9/]+$" "${json_path}: path")
        string(APPEND out "    {\"${region}\", {\"${path}\", {")
        string(JSON servers LENGTH "${json}" cdns ${i} servers)
        math(EXPR last_server "${servers} - 1")
        foreach(j RANGE ${last_server})
            string(JSON server GET "${json}" cdns ${i} servers ${j})
            _casckit_check("${server}" "^https://[a-z0-9.-]+$" "${json_path}: server")
            string(APPEND out "\"${server}\", ")
        endforeach()
        string(APPEND out "}}},\n")
    endforeach()
    string(APPEND out "}}\n")

    # Rewrites the file only when it changed.
    file(CONFIGURE OUTPUT "${out_path}" CONTENT "${out}" @ONLY)
endfunction()
