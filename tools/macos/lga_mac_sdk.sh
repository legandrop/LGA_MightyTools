#!/bin/bash
# lga_mac_sdk.sh - repara los arboles de build de CMake que quedaron apuntando a un SDK de macOS
# que ya no existe (pasa cada vez que se actualiza Xcode: .../SDKs/MacOSX27.2.sdk desaparece).
#
# Fuente canonica: LGA_Base_QT_C_Py/tools/macos/lga_mac_sdk.sh (doc: docs/Doc_SDK_Mac_Xcode.md).
# Cada app tiene una copia identica: se cambia aca y se copia, nunca se edita alla.
#
# Uso: tools/macos/lga_mac_sdk.sh <carpeta de build> [otra carpeta...]
#      tools/macos/lga_mac_sdk.sh --print-sdk   (imprime el MacOSX.sdk sin version; sale con 1 si no hay)
#   Busca los CMakeCache.txt de cada carpeta y de sus sub-builds (hasta 3 niveles, sin los
#   *-subbuild de FetchContent). Para cada cache que nombra un .../SDKs/MacOSX<algo>.sdk que ya no
#   existe, vuelve a configurar ese arbol con el MacOSX.sdk sin version y desecha (-U) las
#   entradas viejas, para que CMake las vuelva a buscar. Si no hay nada viejo, no corre nada.
#   Hace falta aunque el CMakeLists incluya cmake/LgaMacSdk.cmake: un sub-build que no se vuelve
#   a configurar solo (o que sale de un proyecto sin el modulo) quedaria roto.
# No borra nada. Fuera de macOS no hace nada. Sale con 1 si una reconfiguracion falla.

[ "$(uname -s)" = "Darwin" ] || exit 0

stable_sdk() {
    local dev c
    dev="$(xcode-select -p 2>/dev/null)"
    for c in "$dev/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk" \
             "$dev/SDKs/MacOSX.sdk" \
             "/Library/Developer/CommandLineTools/SDKs/MacOSX.sdk"; do
        if [ -n "$c" ] && [ -d "$c" ]; then
            echo "$c"
            return 0
        fi
    done
    return 1
}

if ! SDK="$(stable_sdk)"; then
    echo "lga_mac_sdk: no se encontro un MacOSX.sdk sin version." >&2
    [ "${1:-}" = "--print-sdk" ] && exit 1
    exit 0
fi

# --print-sdk: solo imprime el SDK estable (para pasarlo como -DCMAKE_OSX_SYSROOT en vez de la ruta
# versionada de `xcrun --show-sdk-path`).
if [ "${1:-}" = "--print-sdk" ]; then
    echo "$SDK"
    exit 0
fi
command -v cmake >/dev/null 2>&1 || exit 0

# Rutas de inclusion y enlace implicitas que CMake guardo al detectar el compilador: se cambian por las del
# MacOSX.sdk de la misma carpeta (mismo contenido; las versionadas son enlaces a el).
fix_compiler_files() {
    local f ref to
    for f in "$1"/CMakeFiles/*/CMake*Compiler.cmake; do
        [ -f "$f" ] || continue
        while IFS= read -r ref; do
            [ -z "$ref" ] && continue
            [ -d "$ref" ] && continue
            to="${ref%/*}/MacOSX.sdk"
            [ -d "$to" ] || to="$SDK"
            sed -i '' "s#${ref}#${to}#g" "$f"
        done < <(grep -oE '/[^]["; ]*/SDKs/MacOSX[^]/["; ]*\.sdk' "$f" | sort -u)
    done
}

status=0
for root in "$@"; do
    [ -d "$root" ] || continue
    while IFS= read -r cache; do
        dir="$(dirname "$cache")"
        stale=()
        sysroot_stale=false
        while IFS= read -r line; do
            name="${line%%=*}"
            name="${name%%:*}"
            bad=false
            while IFS= read -r ref; do
                [ -z "$ref" ] && continue
                [ -d "$ref" ] || { bad=true; break; }
            done < <(printf '%s\n' "${line#*=}" | grep -oE '/[^]["; <>]*/SDKs/MacOSX[^]/["; <>]*\.sdk')
            if [ "$bad" = true ]; then
                if [ "$name" = "CMAKE_OSX_SYSROOT" ]; then
                    sysroot_stale=true
                elif [[ "$name" == *FLAGS* ]]; then
                    echo "lga_mac_sdk: AVISO: $name de $dir nombra un SDK que ya no existe; corregilo a mano." >&2
                else
                    stale+=(-U "$name")
                fi
            fi
        done < <(grep -E '^[A-Za-z_][^:=]*(:[A-Z]+)?=.*/SDKs/MacOSX' "$cache")

        fix_compiler_files "$dir"
        if [ "$sysroot_stale" = false ] && [ ${#stale[@]} -eq 0 ]; then
            continue
        fi
        src="$(sed -n 's/^CMAKE_HOME_DIRECTORY:INTERNAL=//p' "$cache" | head -1)"
        if [ -z "$src" ] || [ ! -f "$src/CMakeLists.txt" ]; then
            echo "lga_mac_sdk: AVISO: $dir apunta a un SDK que ya no existe y no se encontro su fuente ($src)." >&2
            continue
        fi
        echo "lga_mac_sdk: $dir apuntaba a un SDK que ya no existe; se vuelve a configurar con $SDK"
        args=()
        if [ "$sysroot_stale" = true ]; then
            args+=(-DCMAKE_OSX_SYSROOT="$SDK")
        fi
        if cmake -S "$src" -B "$dir" ${args[@]+"${args[@]}"} ${stale[@]+"${stale[@]}"} >"$dir/lga_mac_sdk.log" 2>&1; then
            echo "lga_mac_sdk:   listo (log: $dir/lga_mac_sdk.log)"
        else
            echo "lga_mac_sdk:   ERROR al configurar $dir (ver $dir/lga_mac_sdk.log)" >&2
            status=1
        fi
    done < <(find "$root" -maxdepth 4 -name CMakeCache.txt -not -path '*-subbuild/*' 2>/dev/null)
done
exit $status
