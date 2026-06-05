#!/usr/bin/env bash
# package-release.sh — empaqueta el release de MiSTer_DN3D
#
# Genera un ZIP con la estructura de instalación correcta para MiSTer.
# NO incluye PAK0.PAK ni ningún dato de juego comercial.
#
# Estructura del ZIP resultante:
#   MiSTer_DN3D                   <- wrapper HPS (raíz de /media/fat/)
#   _Other/DN3D.rbf               <- core FPGA
#   games/DN3D/bin/DN3D-mister   <- engine ARM
#   games/DN3D/lib/*              <- runtime ARM privado (glibc/libgcc)
#   games/DN3D/README_INSTALL.txt <- instrucciones de instalación
#
# Uso:
#   ./tools/package-release.sh [VERSION]
#   VERSION por defecto: fecha YYYYMMDD
#
# Licencia: GPL-2.0

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
BUILD_DIR="${ROOT_DIR}/build/armhf"
WRAPPER_BUILD_DIR="${ROOT_DIR}/build/mister-wrapper-hps"
DIST_DIR="${ROOT_DIR}/dist"
VERSION="${1:-$(date +%Y%m%d)}"
RELEASE_NAME="MiSTer_DN3D_${VERSION}"
STAGE_DIR="/tmp/${RELEASE_NAME}"
OUTPUT_ZIP="${DIST_DIR}/${RELEASE_NAME}.zip"
RUNTIME_INTERPRETER="/media/fat/games/DN3D/lib/ld-linux-armhf.so.3"
RUNTIME_RPATH="/media/fat/games/DN3D/lib:/lib:/usr/lib"

echo "[package] Versión: ${VERSION}"

# --------------------------------------------------------------------------
# Comprobar que los artefactos compilados existen
# --------------------------------------------------------------------------
check_artifact() {
    if [ ! -f "$1" ]; then
        echo "[package] ERROR: no se encuentra $1"
        echo "  Ejecuta primero: ./tools/build-armhf.sh all"
        exit 1
    fi
}

ensure_runtime_binary() {
    local binary_path="$1"
    local tag="$2"

    if [ ! -f "${binary_path}" ]; then
        return 0
    fi

    if ! command -v patchelf &>/dev/null; then
        echo "[package] AVISO: patchelf no está disponible; no se puede ajustar ${tag}."
        return 0
    fi

    local current_interp=""
    local current_rpath=""

    current_interp="$(patchelf --print-interpreter "${binary_path}" 2>/dev/null || true)"
    current_rpath="$(patchelf --print-rpath "${binary_path}" 2>/dev/null || true)"

    if [ "${current_interp}" = "${RUNTIME_INTERPRETER}" ] && [ "${current_rpath}" = "${RUNTIME_RPATH}" ]; then
        return 0
    fi

    echo "[package] Ajustando runtime ELF para ${tag}..."
    patchelf --set-interpreter "${RUNTIME_INTERPRETER}" "${binary_path}"
    patchelf --force-rpath --set-rpath "${RUNTIME_RPATH}" "${binary_path}"
}

select_wrapper_artifact() {
    local full_wrapper="${WRAPPER_BUILD_DIR}/MiSTer_DN3D"
    local lite_wrapper="${BUILD_DIR}/MiSTer_DN3D"

    if [ -f "${full_wrapper}" ]; then
        printf '%s\n' "${full_wrapper}"
        return 0
    fi

    if [ -f "${lite_wrapper}" ]; then
        printf '%s\n' "${lite_wrapper}"
        return 0
    fi

    return 1
}

WRAPPER_SRC="$(select_wrapper_artifact || true)"
if [ -z "${WRAPPER_SRC}" ]; then
    echo "[package] ERROR: no se encuentra ningún wrapper MiSTer_DN3D"
    echo "  Se buscó en ${WRAPPER_BUILD_DIR} y ${BUILD_DIR}"
    exit 1
fi

check_artifact "${BUILD_DIR}/DN3D-mister"

RBF_SRC="${DIST_DIR}/_Other/DN3D.rbf"
if [ ! -f "${RBF_SRC}" ]; then
    echo "[package] AVISO: ${RBF_SRC} no existe."
    echo "  El release se creará sin el RBF. Compila el proyecto Quartus primero."
    RBF_PRESENT=0
else
    RBF_PRESENT=1
fi

# --------------------------------------------------------------------------
# Montar el staging directory
# --------------------------------------------------------------------------
rm -rf "${STAGE_DIR}"
mkdir -p "${STAGE_DIR}/_Other"
mkdir -p "${STAGE_DIR}/games/DN3D/bin"
mkdir -p "${STAGE_DIR}/games/DN3D/lib"
mkdir -p "${STAGE_DIR}/games/DN3D/id1"   # vacío, el usuario pone sus PAKs

# Wrapper HPS (va en la raíz de /media/fat/)
cp "${WRAPPER_SRC}" "${STAGE_DIR}/MiSTer_DN3D"
ensure_runtime_binary "${STAGE_DIR}/MiSTer_DN3D" "MiSTer_DN3D"

# Engine ARM
cp "${BUILD_DIR}/DN3D-mister" "${STAGE_DIR}/games/DN3D/bin/DN3D-mister"
ensure_runtime_binary "${STAGE_DIR}/games/DN3D/bin/DN3D-mister" "DN3D-mister"

# Runtime ARM privado (si existe)
if [ -d "${BUILD_DIR}/lib" ] && [ -n "$(find "${BUILD_DIR}/lib" -maxdepth 1 -type f 2>/dev/null)" ]; then
    cp -a "${BUILD_DIR}/lib/." "${STAGE_DIR}/games/DN3D/lib/"
fi

# Core FPGA (si existe)
if [ "${RBF_PRESENT}" -eq 1 ]; then
    cp "${RBF_SRC}" "${STAGE_DIR}/_Other/DN3D.rbf"
fi

# Instrucciones de instalación
cat > "${STAGE_DIR}/games/DN3D/README_INSTALL.txt" << 'EOF'
=== MiSTer_DN3D — Instrucciones de instalación ===

1. Copia el contenido de este ZIP a /media/fat/ en tu MiSTer
   (sobreescribiendo la estructura de carpetas):

     MiSTer_DN3D            -> /media/fat/MiSTer_DN3D
     _Other/                 -> /media/fat/_Other/
     games/DN3D/            -> /media/fat/games/DN3D/

    El release incluye un runtime ARM privado en games/DN3D/lib para evitar
    dependencias con la glibc del sistema MiSTer.

2. Copia tu PAK0.PAK (y opcionalmente PAK1.PAK) a:
     /media/fat/games/DN3D/id1/PAK0.PAK

   IMPORTANTE: PAK0.PAK NO está incluido en este release.
   Es propiedad de id Software / Bethesda.
   Puedes obtener la versión shareware desde GOG, Steam u otras fuentes.

3. En el menú OSD de MiSTer, navega a _Other y selecciona
    DN3D.rbf. El wrapper MiSTer_DN3D se lanzará automáticamente.

4. Controles:
   - Teclado y ratón USB recomendados (Fase 1).
   - Gamepad USB también soportado vía SDL.

=== Licencia ===
Código GPL-2.0. Los datos del juego siguen siendo propiedad de sus autores.
EOF

# --------------------------------------------------------------------------
# Crear ZIP
# --------------------------------------------------------------------------
mkdir -p "${DIST_DIR}"
(cd "${STAGE_DIR}" && zip -r "${OUTPUT_ZIP}" .)
rm -rf "${STAGE_DIR}"

echo "[package] Release creado: ${OUTPUT_ZIP}"
ls -lh "${OUTPUT_ZIP}"
