#!/usr/bin/env bash
# build-armhf.sh — compila Mister_duke3d para ARM hard-float (armhf)
#
# Requiere Docker o un sysroot Debian Bullseye armhf. Inspirado en el
# toolchain de sonic-mania-mister.
#
# Uso:
#   ./tools/build-armhf.sh setup        # instalar toolchain (una vez)
#   ./tools/build-armhf.sh wrapper      # compilar el wrapper HPS desde src/mister-wrapper-hps
#   ./tools/build-armhf.sh engine       # compilar solo duke3d-mister
#   ./tools/build-armhf.sh clean        # limpiar artefactos de compilacion del game
#   ./tools/build-armhf.sh clean-wrapper # limpiar artefactos de compilacion del wrapper
#   ./tools/build-armhf.sh test-video   # compilar herramienta de diagnóstico de video
#   ./tools/build-armhf.sh all          # compilar todo
#
# Licencia: GPL-2.0

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"

# Herramienta de cross-compilación
CROSS_PREFIX="arm-linux-gnueabihf-"
CC="${CROSS_PREFIX}gcc"
CXX="${CROSS_PREFIX}g++"
STRIP="${CROSS_PREFIX}strip"
HOSTCC="${HOSTCC:-gcc}"
HOSTCXX="${HOSTCXX:-g++}"

# Directorios de salida
BUILD_DIR="${ROOT_DIR}/build/armhf"
WRAPPER_FULL_SRC_DIR="${ROOT_DIR}/src/mister-wrapper-hps"
WRAPPER_FULL_BUILD_DIR="${ROOT_DIR}/build/mister-wrapper-hps"
DIST_DIR="${ROOT_DIR}/dist"
RUNTIME_DIR="${BUILD_DIR}/lib"
RUNTIME_SRC_DIR="${MISTER_ARM_RUNTIME_SRC:-/usr/arm-linux-gnueabihf/lib}"
RUNTIME_INTERPRETER="/media/fat/games/DUKE3D/lib/ld-linux-armhf.so.3"
RUNTIME_RPATH="/media/fat/games/DUKE3D/lib:/lib:/usr/lib"

RUNTIME_LIBS=(
    ld-linux-armhf.so.3
    libc.so.6
    libm.so.6
    libdl.so.2
    libpthread.so.0
    librt.so.1
    libgcc_s.so.1
    libstdc++.so.6
)

# Flags de compilación para Cortex-A9 (DE10-Nano HPS)
# -fcommon: needed for GCC 10+ compatibility with the project sources.
CFLAGS="-march=armv7-a -mtune=cortex-a9 -mfpu=neon -mfloat-abi=hard -O2 -pipe -fcommon"
CFLAGS="${CFLAGS} -I${ROOT_DIR}/src/platform/mister"
LDFLAGS="-lm -lpthread"

# --------------------------------------------------------------------------
cmd_setup() {
    echo "[setup] Instalando toolchain arm-linux-gnueabihf..."

    if command -v apt-get &>/dev/null; then
        sudo apt-get update
        sudo apt-get install -y gcc-arm-linux-gnueabihf g++-arm-linux-gnueabihf \
             binutils-arm-linux-gnueabihf libasound2-dev:armhf \
               libsdl2-dev:armhf libvorbis-dev:armhf qemu-user-static patchelf
    else
        echo "[setup] No se detectó apt-get. Instala manualmente:"
        echo "  - gcc-arm-linux-gnueabihf"
        echo "  - g++-arm-linux-gnueabihf"
        echo "  - libasound2-dev (armhf)"
        echo "  - libsdl2-dev (armhf)"
        echo "  - patchelf"
        exit 1
    fi

    echo "[setup] Toolchain listo."
}

# --------------------------------------------------------------------------
require_runtime_tools() {
    if ! command -v patchelf &>/dev/null; then
        echo "[runtime] ERROR: falta patchelf en PATH."
        echo "  Instálalo con ./tools/build-armhf.sh setup o tu gestor de paquetes."
        exit 1
    fi
}

stage_runtime_libs() {
    mkdir -p "${RUNTIME_DIR}"

    for lib_name in "${RUNTIME_LIBS[@]}"; do
        local src_path="${RUNTIME_SRC_DIR}/${lib_name}"
        if [ ! -e "${src_path}" ]; then
            echo "[runtime] ERROR: no se encontró ${src_path}"
            exit 1
        fi
        cp -Lf "${src_path}" "${RUNTIME_DIR}/${lib_name}"
    done

    chmod 0755 "${RUNTIME_DIR}/ld-linux-armhf.so.3"
    find "${RUNTIME_DIR}" -maxdepth 1 -type f ! -name 'ld-linux-armhf.so.3' -exec chmod 0644 {} +
}

patch_runtime_binary() {
    local binary_path="$1"

    if [ ! -f "${binary_path}" ]; then
        echo "[runtime] AVISO: ${binary_path} no existe — omitiendo."
        return 0
    fi

    patchelf --set-interpreter "${RUNTIME_INTERPRETER}" "${binary_path}"
    patchelf --force-rpath --set-rpath "${RUNTIME_RPATH}" "${binary_path}"
}

cmd_runtime() {
    echo "[runtime] Preparando runtime ARM privado para MiSTer..."
    require_runtime_tools
    stage_runtime_libs
    patch_runtime_binary "${BUILD_DIR}/Mister_duke3d"
    patch_runtime_binary "${BUILD_DIR}/duke3d-mister"
    echo "[runtime] OK: ${RUNTIME_DIR}/ + ELF parcheados para usar ${RUNTIME_INTERPRETER}"
}

# --------------------------------------------------------------------------
cmd_wrapper() {
    echo "[wrapper] Compilando Mister_duke3d wrapper desde src/mister-wrapper-hps..."
    mkdir -p "${BUILD_DIR}"
    mkdir -p "${WRAPPER_FULL_BUILD_DIR}"

    make -C "${WRAPPER_FULL_SRC_DIR}" -f Makefile.duke3d \
        BASE="${CROSS_PREFIX%?}"

    cp -f "${WRAPPER_FULL_SRC_DIR}/bin/Mister_duke3d" "${WRAPPER_FULL_BUILD_DIR}/Mister_duke3d"
    cp -f "${WRAPPER_FULL_SRC_DIR}/bin/Mister_duke3d" "${BUILD_DIR}/Mister_duke3d"
    ${STRIP} "${BUILD_DIR}/Mister_duke3d"
    echo "[wrapper] OK: ${BUILD_DIR}/Mister_duke3d"
}

# --------------------------------------------------------------------------
cmd_engine() {
    echo "[engine] Compilando duke3d-mister (JFDuke3D)..."

    DN3D_SRC="${ROOT_DIR}/src/DUKE3D"
    if [ ! -d "${DN3D_SRC}" ] || [ -z "$(ls -A "${DN3D_SRC}" 2>/dev/null)" ]; then
        echo "[engine] ERROR: src/DUKE3D/ está vacío."
        echo "  Inicializa el submódulo: git submodule update --init --recursive"
        exit 1
    fi

    mkdir -p "${BUILD_DIR}"

    if [ ! -s "${DN3D_SRC}/rsrc/game_bmp.c" ]; then
        rm -f "${DN3D_SRC}/rsrc/game_bmp.c" "${DN3D_SRC}/rsrc/game_bmp.o"
    fi

    make -C "${DN3D_SRC}/jfbuild" \
        HOSTCXX="${HOSTCXX}" \
        CXXFLAGS="" \
        bin2c

    # Fuerza recompilación del engine de jfbuild con soporte MiSTer.
    # Si libengine.a queda de una build previa (sin MISTER_PLATFORM),
    # el link final de duke3d puede salir sin native_video_writer.
    rm -f "${DN3D_SRC}/jfbuild/libengine.a" "${DN3D_SRC}/jfbuild/libeditor.a"
    # Fuerza recompilación de jfaudiolib para no arrastrar audio backend viejo
    # (driver_sdl.c puede cambiar sin que make regenere la librería en incremental).
    rm -f "${DN3D_SRC}/jfaudiolib/libjfaudiolib.a"
    # IMPORTANTE: también borra .o de jfaudiolib para que cambios de flags
    # (HAVE_VORBIS/HAVE_ALSA) se reflejen en compilación y no queden objetos stale.
    rm -f "${DN3D_SRC}/jfaudiolib/src"/*.o

    # Buscar SDL2 en el sysroot armhf (pkg-config para cross-compilación).
    # Con «libsdl2-dev:armhf» instalado en Debian multiarch la ruta es:
    #   /usr/lib/arm-linux-gnueabihf/pkgconfig/sdl2.pc
    # Si no existe, intentamos el pkg-config del host como fallback.
    _SDL_PKGCONFIG_PATH="/usr/lib/arm-linux-gnueabihf/pkgconfig"
    _ARMHF_PKGCONFIG_PATH="${_SDL_PKGCONFIG_PATH}:/usr/share/pkgconfig"
    if PKG_CONFIG_PATH="${_SDL_PKGCONFIG_PATH}" pkg-config --exists sdl2 2>/dev/null; then
        SDL_CFLAGS_VAL="$(PKG_CONFIG_PATH=${_SDL_PKGCONFIG_PATH} pkg-config --cflags sdl2)"
        SDL_LFLAGS_VAL="$(PKG_CONFIG_PATH=${_SDL_PKGCONFIG_PATH} pkg-config --libs   sdl2)"
    else
        SDL_CFLAGS_VAL="$(sdl2-config --cflags 2>/dev/null || echo '-I/usr/include/SDL2 -D_REENTRANT')"
        SDL_LFLAGS_VAL="$(sdl2-config --libs   2>/dev/null || echo '-lSDL2')"
    fi

    PKG_CONFIG_PATH="${_ARMHF_PKGCONFIG_PATH}" \
    PKG_CONFIG_LIBDIR="${_ARMHF_PKGCONFIG_PATH}" \
    make -C "${DN3D_SRC}/jfbuild" \
        CC="${CC}" \
        CXX="${CXX}" \
        HOSTCC="${HOSTCC}" \
        HOSTCXX="${HOSTCXX}" \
        STRIP="${STRIP}" \
        CFLAGS="${CFLAGS}" \
        CXXFLAGS="${CFLAGS}" \
        PLATFORM=LINUX \
        RENDERTYPE=SDL \
        MISTER_PLATFORM=1 \
        USE_POLYMOST=0 \
        USE_OPENGL=0 \
        USE_ASM=0 \
        RELEASE=1 \
        SDLCONFIG_CFLAGS="${SDL_CFLAGS_VAL}" \
        SDLCONFIG_LIBS="${SDL_LFLAGS_VAL}" \
        libengine.a

    # JFDuke3D usa su propio Makefile; compilamos el binario de Linux/SDL
    # y luego lo renombramos al ejecutable esperado por el wrapper.
    PKG_CONFIG_PATH="${_ARMHF_PKGCONFIG_PATH}" \
    PKG_CONFIG_LIBDIR="${_ARMHF_PKGCONFIG_PATH}" \
    make -C "${DN3D_SRC}" \
        CC="${CC}" \
        CXX="${CXX}" \
        HOSTCC="${HOSTCC}" \
        HOSTCXX="${HOSTCXX}" \
        STRIP="${STRIP}" \
        CFLAGS="${CFLAGS}" \
        CXXFLAGS="${CFLAGS}" \
        PLATFORM=LINUX \
        RENDERTYPE=SDL \
        MISTER_PLATFORM=1 \
        USE_POLYMOST=0 \
        USE_OPENGL=0 \
        USE_ASM=0 \
        RELEASE=1 \
        SDL_CFLAGS="${SDL_CFLAGS_VAL}" \
        SDL_LFLAGS="${SDL_LFLAGS_VAL}" \
        duke3d

    cp -f "${DN3D_SRC}/duke3d" "${BUILD_DIR}/duke3d-mister"
    ${STRIP} "${BUILD_DIR}/duke3d-mister"
    echo "[engine] OK: ${BUILD_DIR}/duke3d-mister"
}

# --------------------------------------------------------------------------
cmd_clean() {
    echo "[clean] Limpiando artefactos del game (JFDuke3D)..."

    DN3D_SRC="${ROOT_DIR}/src/DUKE3D"
    if [ -d "${DN3D_SRC}" ] && [ -n "$(ls -A "${DN3D_SRC}" 2>/dev/null)" ]; then
        make -C "${DN3D_SRC}" clean || true
        make -C "${DN3D_SRC}/jfbuild" clean || true
    fi

    rm -f "${BUILD_DIR}/duke3d-mister"
    echo "[clean] OK"
}

# --------------------------------------------------------------------------
cmd_clean_wrapper() {
    echo "[clean-wrapper] Limpiando artefactos del wrapper..."

    if [ -d "${WRAPPER_FULL_SRC_DIR}" ] && [ -n "$(ls -A "${WRAPPER_FULL_SRC_DIR}" 2>/dev/null)" ]; then
        make -C "${WRAPPER_FULL_SRC_DIR}" -f Makefile.duke3d clean || true
    fi

    rm -f "${BUILD_DIR}/Mister_duke3d"
    rm -f "${WRAPPER_FULL_BUILD_DIR}/Mister_duke3d"
    echo "[clean-wrapper] OK"
}

# --------------------------------------------------------------------------
cmd_test_video() {
    echo "[test-video] Compilando herramienta de diagnóstico de video DDR3..."
    mkdir -p "${BUILD_DIR}"

    ${CC} ${CFLAGS} -Wall -Wextra -static \
        "${ROOT_DIR}/tools/test-video.c" \
        -o "${BUILD_DIR}/test-video"

    echo "[test-video] OK: ${BUILD_DIR}/test-video"
    echo "[test-video] Copia a MiSTer: scp ${BUILD_DIR}/test-video root@<IP>:/media/fat/games/DUKE3D/"
    echo "[test-video] Uso en MiSTer: /media/fat/games/DUKE3D/test-video [bars|checker|solid-red|solid-blue]"
}

# --------------------------------------------------------------------------
cmd_all() {
    cmd_wrapper
    cmd_engine
    cmd_runtime
    echo "[all] Build completo en ${BUILD_DIR}/"
}

# --------------------------------------------------------------------------
case "${1:-help}" in
    setup)       cmd_setup      ;;
    wrapper)     cmd_wrapper    ;;
    engine)      cmd_engine     ;;
    clean)       cmd_clean      ;;
    clean-wrapper) cmd_clean_wrapper ;;
    runtime)     cmd_runtime    ;;
    test-video)  cmd_test_video ;;
    all)         cmd_all        ;;
    *)
        echo "Uso: $0 {setup|wrapper|engine|clean|clean-wrapper|runtime|test-video|all}"
        exit 1
        ;;
esac

