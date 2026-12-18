# LgaMacSdk.cmake - SDK de macOS sin version, para que actualizar Xcode no rompa la compilacion.
#
# Fuente canonica: LGA_Base_QT_C_Py/cmake/LgaMacSdk.cmake (doc: docs/Doc_SDK_Mac_Xcode.md).
# Cada app tiene una copia identica en su cmake/: se cambia aca y se copia, nunca se edita alla.
#
# Uso: incluirlo ANTES de project(), justo despues de cmake_minimum_required():
#     include("${CMAKE_CURRENT_LIST_DIR}/cmake/LgaMacSdk.cmake")
#
# Que resuelve. Sin CMAKE_OSX_SYSROOT, CMake 3.x lo resuelve con la ruta VERSIONADA del SDK
# (.../SDKs/MacOSX27.2.sdk) y la guarda en CMakeCache.txt junto con los frameworks que encuentra
# (OPENGL_*, WrapOpenGL_AGL...). Al actualizar Xcode esa carpeta desaparece (las versionadas son
# enlaces a MacOSX.sdk) y la compilacion falla con "'array' file not found" o
# "TargetConditionals.h not found". Este modulo:
#   1. Fija CMAKE_OSX_SYSROOT en el MacOSX.sdk sin version del Xcode activo (xcode-select -p), o
#      en el de CommandLineTools si no hay Xcode.
#   2. Si la cache ya apunta a un SDK versionado o inexistente, lo cambia por el estable y desecha
#      toda entrada de la cache que nombre un .../SDKs/MacOSX<algo>.sdk que ya no existe, para que
#      los find_* la vuelvan a buscar. Tambien corrige esas rutas en CMakeFiles/<ver>/CMake*Compiler.cmake.
#
# No hace nada fuera de macOS (Windows, Linux), ni en builds de iOS/tvOS/watchOS/visionOS, ni si
# el sysroot es otro valor elegido a mano (iphoneos, un SDK fuera de .../SDKs/MacOSX*.sdk), ni con
# SDKROOT en el entorno. Para desactivarlo: -DLGA_MAC_SDK_KEEP=ON.

include_guard(GLOBAL)

if(NOT CMAKE_HOST_APPLE OR LGA_MAC_SDK_KEEP)
    return()
endif()
if(CMAKE_SYSTEM_NAME AND NOT CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    return()
endif()

# --- SDK estable -------------------------------------------------------------------------------
set(_lga_sdk "")
execute_process(COMMAND xcode-select -p OUTPUT_VARIABLE _lga_dev ERROR_QUIET OUTPUT_STRIP_TRAILING_WHITESPACE)
foreach(_c "${_lga_dev}/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk"
           "${_lga_dev}/SDKs/MacOSX.sdk"
           "/Library/Developer/CommandLineTools/SDKs/MacOSX.sdk")
    if(IS_DIRECTORY "${_c}")
        set(_lga_sdk "${_c}")
        break()
    endif()
endforeach()
if(NOT _lga_sdk)
    message(WARNING "LgaMacSdk: no se encontro un MacOSX.sdk sin version; CMake elige el SDK como siempre.")
    return()
endif()

# --- CMAKE_OSX_SYSROOT -------------------------------------------------------------------------
set(_lga_cur "$CACHE{CMAKE_OSX_SYSROOT}")
set(_lga_new "")
if(_lga_cur STREQUAL "")
    if(NOT CMAKE_TOOLCHAIN_FILE AND "$ENV{SDKROOT}" STREQUAL "")
        set(_lga_new "${_lga_sdk}")
    endif()
elseif(_lga_cur STREQUAL "macosx")
    # "macosx" se resuelve con xcrun a la ruta versionada.
    set(_lga_new "${_lga_sdk}")
elseif(_lga_cur MATCHES "^(.*/SDKs)/MacOSX([^/]*)\\.sdk/?$")
    set(_lga_dir "${CMAKE_MATCH_1}")
    if(NOT CMAKE_MATCH_2 STREQUAL "" OR NOT IS_DIRECTORY "${_lga_cur}")
        # Versionado o inexistente: el MacOSX.sdk de la misma carpeta, o el del Xcode activo.
        if(IS_DIRECTORY "${_lga_dir}/MacOSX.sdk")
            set(_lga_new "${_lga_dir}/MacOSX.sdk")
        else()
            set(_lga_new "${_lga_sdk}")
        endif()
    endif()
endif()
if(_lga_new AND NOT _lga_new STREQUAL _lga_cur)
    set(CMAKE_OSX_SYSROOT "${_lga_new}" CACHE PATH
        "The product will be built against the headers and libraries located inside the indicated SDK." FORCE)
    if(_lga_cur)
        message(STATUS "LgaMacSdk: CMAKE_OSX_SYSROOT ${_lga_cur} -> ${_lga_new}")
    endif()
endif()

# --- Cache con rutas de un SDK que ya no existe ------------------------------------------------
set(_lga_cache "${CMAKE_BINARY_DIR}/CMakeCache.txt")
if(EXISTS "${_lga_cache}")
    file(READ "${_lga_cache}" _lga_txt)
    # Las listas de CMake se cortan en ';' y se traban con corchetes: se esconden antes de partir.
    string(REPLACE ";" "<LGA_SC>" _lga_txt "${_lga_txt}")
    string(REPLACE "[" "<LGA_LB>" _lga_txt "${_lga_txt}")
    string(REPLACE "]" "<LGA_RB>" _lga_txt "${_lga_txt}")
    string(REPLACE "\n" ";" _lga_lines "${_lga_txt}")
    set(_lga_stale "")
    foreach(_l IN LISTS _lga_lines)
        if(NOT _l MATCHES "^([A-Za-z_][^:=]*)(:[A-Z]+)?=(.*/SDKs/MacOSX.*)$")
            continue()
        endif()
        set(_lga_name "${CMAKE_MATCH_1}")
        string(REGEX MATCHALL "/[^\" <>]*/SDKs/MacOSX[^/\" <>]*\\.sdk" _lga_refs "${CMAKE_MATCH_3}")
        foreach(_r IN LISTS _lga_refs)
            if(NOT IS_DIRECTORY "${_r}")
                list(APPEND _lga_stale "${_lga_name}")
                break()
            endif()
        endforeach()
    endforeach()
    list(REMOVE_ITEM _lga_stale CMAKE_OSX_SYSROOT)
    list(REMOVE_DUPLICATES _lga_stale)
    # Las de flags no se desechan: perderian lo demas que el usuario puso ahi.
    set(_lga_flags "${_lga_stale}")
    list(FILTER _lga_flags INCLUDE REGEX "FLAGS")
    list(FILTER _lga_stale EXCLUDE REGEX "FLAGS")
    if(_lga_flags)
        message(WARNING "LgaMacSdk: estas variables nombran un SDK que ya no existe; corregilas a mano: ${_lga_flags}")
    endif()
    if(_lga_stale)
        foreach(_v IN LISTS _lga_stale)
            unset(${_v} CACHE)
        endforeach()
        string(REPLACE ";" ", " _lga_msg "${_lga_stale}")
        message(STATUS "LgaMacSdk: se vuelven a buscar (apuntaban a un SDK que ya no existe): ${_lga_msg}")
    endif()

    # Rutas de inclusion y enlace implicitas que CMake guardo al detectar el compilador.
    file(GLOB _lga_compiler_files "${CMAKE_BINARY_DIR}/CMakeFiles/*/CMake*Compiler.cmake")
    foreach(_f IN LISTS _lga_compiler_files)
        file(READ "${_f}" _lga_c)
        string(REGEX MATCHALL "/[^]\"; []*/SDKs/MacOSX[^]/\"; []*\\.sdk" _lga_refs "${_lga_c}")
        list(REMOVE_DUPLICATES _lga_refs)
        set(_lga_changed FALSE)
        foreach(_r IN LISTS _lga_refs)
            if(NOT IS_DIRECTORY "${_r}" AND _r MATCHES "^(.*/SDKs)/MacOSX[^/]*\\.sdk$")
                set(_lga_to "${CMAKE_MATCH_1}/MacOSX.sdk")
                if(NOT IS_DIRECTORY "${_lga_to}")
                    set(_lga_to "${_lga_sdk}")
                endif()
                string(REPLACE "${_r}" "${_lga_to}" _lga_c "${_lga_c}")
                set(_lga_changed TRUE)
            endif()
        endforeach()
        if(_lga_changed)
            file(WRITE "${_f}" "${_lga_c}")
            message(STATUS "LgaMacSdk: rutas de un SDK que ya no existe corregidas en ${_f}")
        endif()
    endforeach()
endif()

unset(_lga_sdk)
unset(_lga_dev)
unset(_lga_cur)
unset(_lga_new)
unset(_lga_cache)
