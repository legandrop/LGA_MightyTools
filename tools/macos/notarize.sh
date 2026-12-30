#!/bin/bash
set -euo pipefail

# Notariza un .app o un .dmg firmado con Developer ID, le abrocha el ticket ("staple") y
# comprueba que Gatekeeper lo acepte como lo veria otra Mac.
# Pieza canonica de LGA_Base_QT_C_Py: cada app la copia IDENTICA y no la edita.
# Detalle: docs/Doc_Firma_Apple.md §5.
#
# Uso: notarize.sh <App.app | archivo.dmg>
#
# La credencial NO pasa por aca: notarytool la lee del llavero por el nombre del perfil
# (LGA_NOTARY_PROFILE, por defecto LGA-notary), que carga Lega a mano una sola vez.
#
# Salida: 0 notarizado y abrochado; 1 Apple lo rechazo, se corto el envio o fallo algo;
#         2 no se puede notarizar aca (no es Developer ID, o Apple no responde con ese perfil).
# Todo lo que no es 0 deja el archivo SIN notarizar, y el mensaje lo nombra.
# Prueba sin salir a Apple: tools/macos/test_notarize.sh de LGA_Base_QT_C_Py.

PROFILE="${LGA_NOTARY_PROFILE:-LGA-notary}"
TARGET="${1:-}"
[[ $# -eq 1 && -n "$TARGET" ]] || { echo "Uso: $0 <App.app | archivo.dmg>" >&2; exit 1; }
TARGET="${TARGET%/}"
[[ -e "$TARGET" ]] || { echo "ERROR: no existe $TARGET" >&2; exit 1; }

case "$TARGET" in
    *.app|*.dmg) ;;
    *) echo "ERROR: solo notariza .app o .dmg: $TARGET" >&2; exit 1 ;;
esac

# Se captura antes de buscar: con pipefail, `codesign | grep -q` da falso aunque encuentre la linea
# (grep corta la tuberia y codesign muere por SIGPIPE).
SIG_INFO="$(/usr/bin/codesign -dv --verbose=2 "$TARGET" 2>&1 || true)"
if [[ "$SIG_INFO" != *$'\n'"Authority=Developer ID Application:"* ]]; then
    echo "Sin notarizar: $(basename "$TARGET") no esta firmado con Developer ID."
    exit 2
fi

WORK="$(mktemp -d "${TMPDIR:-/tmp}/lga_notarize_XXXXXX")"
trap 'rm -rf "$WORK"' EXIT
NAME="$(basename "$TARGET")"
RETRY_DELAY="${LGA_NET_RETRY_DELAY:-5}"   # se acorta solo para probar

# Un campo de la ultima respuesta de notarytool. Con el archivo vacio (envio cortado) PlistBuddy
# escribe "Error Reading File..." en la salida NORMAL: el texto vale solo si sale con 0.
plist_value() {
    local value
    value="$(/usr/libexec/PlistBuddy -c "Print :$1" "$WORK/out.plist" 2>/dev/null)" || return 1
    printf '%s' "$value"
}
UUID_RE='^[0-9A-Fa-f]{8}(-[0-9A-Fa-f]{4}){3}-[0-9A-Fa-f]{12}$'

# Sin red tambien falla: se reintenta y se muestra lo que dijo notarytool, sin suponer que falta
# la credencial.
for attempt in 1 2 3 4; do
    xcrun notarytool history --keychain-profile "$PROFILE" >/dev/null 2>"$WORK/err.txt" && break
    if [[ $attempt -eq 4 ]]; then
        echo "ERROR: $NAME queda SIN notarizar: Apple no respondio con el perfil '$PROFILE'."
        tail -5 "$WORK/err.txt" | sed 's/^/   /'
        echo "  Sin red, repetir. Si falta la credencial, se carga una vez, a mano: docs/Doc_Firma_Apple.md §4"
        echo "  de LGA_Base_QT_C_Py."
        exit 2
    fi
    sleep "$RETRY_DELAY"
done

# Un .app se sube como zip (ditto, que conserva symlinks y la firma); un .dmg, tal cual.
UPLOAD="$TARGET"
if [[ "$TARGET" == *.app ]]; then
    UPLOAD="$WORK/$(basename "$TARGET" .app).zip"
    ditto -c -k --sequesterRsrc --keepParent "$TARGET" "$UPLOAD"
fi

echo "Notarizando $(basename "$TARGET") con Apple (suele tardar de 1 a 10 minutos)..."
# 3 reintentos cada 5 s cuando el envio no llega a Apple (regla de red de LGA). Si Apple ya le
# dio un id al envio, no se reenvia: se espera ese resultado.
SUB_ID=""
for attempt in 1 2 3 4; do
    xcrun notarytool submit "$UPLOAD" --keychain-profile "$PROFILE" --wait --timeout 30m --output-format plist \
        >"$WORK/out.plist" 2>"$WORK/err.txt" || true
    SUB_ID="$(plist_value id || true)"
    [[ "$SUB_ID" =~ $UUID_RE ]] && break
    SUB_ID=""
    if [[ $attempt -lt 4 ]]; then
        echo "   AVISO: se corto el envio de $NAME (intento $attempt); reintento en $RETRY_DELAY s..."
        tail -3 "$WORK/err.txt" | sed 's/^/   /'
        sleep "$RETRY_DELAY"
    fi
done
if [[ -z "$SUB_ID" ]]; then
    echo "ERROR: $NAME queda SIN notarizar: no se pudo enviar a Apple."
    sed 's/^/   /' "$WORK/err.txt"
    exit 1
fi

# Apple tiene el envio pero la respuesta se corto (la Mac se durmio) o vencio la espera: se
# vuelve a esperar el MISMO envio, sin subirlo otra vez.
STATUS="$(plist_value status || true)"
for attempt in 1 2 3; do
    case "$STATUS" in Accepted|Invalid|Rejected) break ;; esac
    echo "   AVISO: el envio $SUB_ID sigue sin resultado (${STATUS:-sin respuesta}); se vuelve a consultar..."
    sleep "$RETRY_DELAY"
    xcrun notarytool wait "$SUB_ID" --keychain-profile "$PROFILE" --timeout 30m --output-format plist \
        >"$WORK/out.plist" 2>"$WORK/err.txt" || true
    STATUS="$(plist_value status || true)"
done
echo "   Envio $SUB_ID: ${STATUS:-sin respuesta}"

case "$STATUS" in
    Accepted) ;;
    Invalid|Rejected)
        echo "ERROR: $NAME queda SIN notarizar: Apple lo rechazo. Lo que dice el informe:"
        { xcrun notarytool log "$SUB_ID" --keychain-profile "$PROFILE" 2>&1 | sed 's/^/   /' | head -60; } || true
        exit 1
        ;;
    *)
        echo "ERROR: $NAME queda SIN notarizar: Apple recibio el envio pero no se supo el resultado."
        tail -3 "$WORK/err.txt" | sed 's/^/   /'
        echo "  Como termino: xcrun notarytool info $SUB_ID --keychain-profile $PROFILE"
        exit 1
        ;;
esac

# El ticket abrochado deja que Gatekeeper lo acepte sin conexion. stapler a veces no encuentra el
# ticket recien emitido: se reintenta.
for attempt in 1 2 3 4; do
    if xcrun stapler staple -q "$TARGET" >/dev/null 2>&1; then
        break
    fi
    if [[ $attempt -eq 4 ]]; then
        echo "ERROR: Apple acepto el envio pero no se pudo abrochar el ticket a $NAME."
        exit 1
    fi
    sleep "$RETRY_DELAY"
done
if ! xcrun stapler validate -q "$TARGET"; then
    echo "ERROR: el ticket de Apple no quedo bien abrochado a $NAME."
    exit 1
fi

# Como lo veria otra Mac: "source=Notarized Developer ID".
if [[ "$TARGET" == *.app ]]; then
    ASSESS="$(spctl -a -t exec -vv "$TARGET" 2>&1 || true)"
else
    ASSESS="$(spctl -a -t open --context context:primary-signature -vv "$TARGET" 2>&1 || true)"
fi
if [[ "$ASSESS" != *"source=Notarized Developer ID"* ]]; then
    echo "ERROR: Gatekeeper no da por notarizado a $NAME:"
    printf '%s\n' "$ASSESS" | sed 's/^/   /'
    exit 1
fi
echo "OK: $(basename "$TARGET") notarizado y abrochado (Gatekeeper: Notarized Developer ID)."
