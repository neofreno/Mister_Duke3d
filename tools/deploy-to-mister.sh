#!/usr/bin/env bash
# deploy-to-mister.sh — despliega MiSTer_DN3D a la placa por SSH/rsync
#
# Uso:
#   ./tools/deploy-to-mister.sh <IP_MISTER> [usuario] [clave_ssh]
#
#   IP_MISTER  — dirección IP de la placa (ej: 192.168.1.100)
#   usuario    — usuario SSH (por defecto: root)
#   clave_ssh  — ruta a clave privada SSH (opcional)
#
# El script copia (con rsync, sin --delete para preservar datos del usuario):
#   - El wrapper MiSTer_DN3D a /media/fat/
#   - El engine DN3D-mister a /media/fat/games/DN3D/bin/
#   - El contenido de dist/game a /media/fat/games/DN3D/ (solo faltantes)
#   - El core FPGA (si existe) a /media/fat/_Other/
#
# NO borra ni sobreescribe PAK0.PAK, savegames, ni configs existentes.
# Patrón idéntico al de sonic-mania-mister (rsync sin --delete).
#
# Licencia: GPL-2.0

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
BUILD_DIR="${ROOT_DIR}/build/armhf"
WRAPPER_BUILD_DIR="${ROOT_DIR}/build/mister-wrapper-hps"
DIST_DIR="${ROOT_DIR}/dist"
RUNTIME_INTERPRETER="/media/fat/games/DN3D/lib/ld-linux-armhf.so.3"
RUNTIME_RPATH="/media/fat/games/DN3D/lib:/lib:/usr/lib"

DEPLOY_CORE="${MISTER_DEPLOY_CORE:-1}"
DEPLOY_WRAPPER="${MISTER_DEPLOY_WRAPPER:-1}"
DEPLOY_GAME="${MISTER_DEPLOY_GAME:-1}"

MISTER_IP="${1:-}"
MISTER_USER="${2:-root}"
SSH_KEY_OPT=""
if [ -n "${3:-}" ]; then
    SSH_KEY_OPT="-i $3"
fi
# Puerto SSH: por defecto 22.
MISTER_PORT="${4:-22}"
# Jump host (ProxyJump): ej. user@192.168.1.50 para llegar al MiSTer a través de otro PC.
JUMP_HOST="${5:-}"
# Contraseña SSH (opcional). Si se pasa, se usará sshpass.
MISTER_PASS="${6:-${MISTER_PASS:-}}"

if [ -z "${MISTER_IP}" ]; then
    echo "Uso: $0 <IP_MISTER> [usuario] [clave_ssh] [puerto] [jump_host] [password]"
    echo "Ejemplo directo:       $0 192.168.2.11"
    echo "Ejemplo portforwarding: $0 192.168.1.211 root '' 2222 '' 1"
    echo "Ejemplo jump host:     $0 192.168.2.11 root '' 22 alexxnr@192.168.1.211"
    exit 1
fi

JUMP_OPT=""
if [ -n "${JUMP_HOST}" ]; then
    JUMP_OPT="-o ProxyJump=${JUMP_HOST}"
fi

SSH_OPTS="-p ${MISTER_PORT} -o StrictHostKeyChecking=no -o ConnectTimeout=10 ${SSH_KEY_OPT} ${JUMP_OPT}"

# ControlMaster: abre el túnel SSH una sola vez; todas las operaciones
# siguientes (ssh + rsync) lo reutilizan sin volver a pedir contraseña.
_CTL_SOCK="/tmp/mister-deploy-$$-ctl"
SSH_OPTS_CTL="${SSH_OPTS} -o ControlMaster=auto -o ControlPath=${_CTL_SOCK} -o ControlPersist=60"

# Prefijo sshpass si hay contraseña
SSHPASS_PREFIX=""
RSYNC_SSHPASS=""
if [ -n "${MISTER_PASS}" ]; then
    if ! command -v sshpass &>/dev/null; then
        echo "[deploy] ERROR: se requiere sshpass (apt-get install -y sshpass)"
        exit 1
    fi
    export SSHPASS="${MISTER_PASS}"
    SSHPASS_PREFIX="sshpass -e"
    RSYNC_SSHPASS="sshpass -e "
fi

# Abre el master en background (aquí el usuario introduce la contraseña, una sola vez)
open_control_master() {
    ${SSHPASS_PREFIX} ssh ${SSH_OPTS_CTL} -nNf "${MISTER_USER}@${MISTER_IP}"
}

# Cierra el master al salir (limpieza)
close_control_master() {
    ssh -p "${MISTER_PORT}" -o ControlPath="${_CTL_SOCK}" -O exit \
        "${MISTER_USER}@${MISTER_IP}" 2>/dev/null || true
}
trap close_control_master EXIT

remote_exec() {
    ssh ${SSH_OPTS_CTL} "${MISTER_USER}@${MISTER_IP}" "$@"
}

# rsync un único fichero a un destino remoto (sin --delete)
remote_rsync_file() {
    local src="$1"
    local dst_dir="$2"
    rsync -rlt --no-perms --no-owner --no-group \
        -e "${RSYNC_SSHPASS}ssh ${SSH_OPTS_CTL}" \
        "${src}" \
        "${MISTER_USER}@${MISTER_IP}:${dst_dir}/"
}

remote_rsync_dir() {
    local src_dir="$1"
    local dst_dir="$2"
    rsync -rlt --no-perms --no-owner --no-group \
        -e "${RSYNC_SSHPASS}ssh ${SSH_OPTS_CTL}" \
        "${src_dir}/" \
        "${MISTER_USER}@${MISTER_IP}:${dst_dir}/"
}

# rsync de directorio preservando ficheros ya existentes en destino
remote_rsync_dir_if_missing() {
    local src_dir="$1"
    local dst_dir="$2"
    rsync -rlt --ignore-existing --no-perms --no-owner --no-group \
        -e "${RSYNC_SSHPASS}ssh ${SSH_OPTS_CTL}" \
        "${src_dir}/" \
        "${MISTER_USER}@${MISTER_IP}:${dst_dir}/"
}

ensure_runtime_binary() {
    local binary_path="$1"
    local tag="$2"

    if [ ! -f "${binary_path}" ]; then
        return 0
    fi

    if ! command -v patchelf &>/dev/null; then
        echo "[deploy] AVISO: patchelf no está disponible; no se puede ajustar ${tag}."
        return 0
    fi

    local current_interp=""
    local current_rpath=""

    current_interp="$(patchelf --print-interpreter "${binary_path}" 2>/dev/null || true)"
    current_rpath="$(patchelf --print-rpath "${binary_path}" 2>/dev/null || true)"

    if [ "${current_interp}" = "${RUNTIME_INTERPRETER}" ] && [ "${current_rpath}" = "${RUNTIME_RPATH}" ]; then
        return 0
    fi

    echo "[deploy] Ajustando runtime ELF para ${tag}..."
    patchelf --set-interpreter "${RUNTIME_INTERPRETER}" "${binary_path}"
    patchelf --force-rpath --set-rpath "${RUNTIME_RPATH}" "${binary_path}"
}

select_rbf_artifact() {
    local release_rbf="${DIST_DIR}/_Other/DN3D.rbf"

    if [ -f "${release_rbf}" ]; then
        printf '%s\n' "${release_rbf}"
        return 0
    fi

    return 1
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

ensure_mister_ini_DN3D_section() {
    remote_exec '
INI=/media/fat/MiSTer.ini
if [ ! -f "$INI" ]; then
    touch "$INI"
fi

# [DN3D] — coincide con el RBF desplegado (CONF_STR="DN3D;;")
if grep -q "^\[DN3D\]$" "$INI"; then
    echo "[deploy] MiSTer.ini: [DN3D] ya presente"
else
    cat >> "$INI" <<"EOF"

[DN3D]
main=MiSTer_DN3D
vga_scaler=0
EOF
    echo "[deploy] MiSTer.ini: añadida sección [DN3D]"
fi

# [MiSTer_DN3D] — coincide si el RBF se recompila con CONF_STR="MiSTer_DN3D;;"
if grep -q "^\[MiSTer_DN3D\]$" "$INI"; then
    echo "[deploy] MiSTer.ini: [MiSTer_DN3D] ya presente"
else
    cat >> "$INI" <<"EOF"

[MiSTer_DN3D]
main=MiSTer_DN3D
vga_scaler=0
EOF
    echo "[deploy] MiSTer.ini: añadida sección [MiSTer_DN3D]"
fi
'
}

echo "[deploy] Destino: ${MISTER_USER}@${MISTER_IP}"
echo "[deploy] Selección: core=${DEPLOY_CORE} wrapper=${DEPLOY_WRAPPER} game=${DEPLOY_GAME}"

# --------------------------------------------------------------------------
# Abrir ControlMaster (pide contraseña una sola vez)
# --------------------------------------------------------------------------
echo "[deploy] Abriendo túnel SSH (se pedirá contraseña una sola vez)..."
if ! open_control_master; then
    echo "[deploy] ERROR: no se puede conectar a ${MISTER_IP}:${MISTER_PORT}"
    echo "  Asegúrate de que MiSTer tiene SSH habilitado y la IP es correcta."
    exit 1
fi
echo "[deploy] Conexión OK."

# --------------------------------------------------------------------------
# Crear directorios en MiSTer
# --------------------------------------------------------------------------
echo "[deploy] Creando estructura de directorios..."
remote_exec "mkdir -p /media/fat/_Other /media/fat/games/DN3D/bin /media/fat/games/DN3D/id1 /media/fat/games/DN3D/lib /media/fat/games/DN3D/logs"

# --------------------------------------------------------------------------
# Copiar artefactos con rsync (sin --delete — protege PAK0.PAK y saves)
# --------------------------------------------------------------------------
if [ "${DEPLOY_WRAPPER}" = "1" ]; then
    if WRAPPER_SRC="$(select_wrapper_artifact)"; then
        ensure_runtime_binary "${WRAPPER_SRC}" "$(basename "${WRAPPER_SRC}")"
        echo "[deploy] rsync: wrapper HPS ($(basename "${WRAPPER_SRC}")) desde ${WRAPPER_SRC}..."
        remote_rsync_file "${WRAPPER_SRC}" "/media/fat"
        remote_exec "chmod +x /media/fat/MiSTer_DN3D"
    else
        echo "[deploy] AVISO: wrapper HPS no encontrado — omitiendo."
    fi
else
    echo "[deploy] wrapper HPS desactivado por selección."
fi

if [ "${DEPLOY_GAME}" = "1" ]; then
    if [ -f "${BUILD_DIR}/DN3D-mister" ]; then
        ensure_runtime_binary "${BUILD_DIR}/DN3D-mister" "DN3D-mister"
        echo "[deploy] rsync: engine DN3D ARM..."
        remote_rsync_file "${BUILD_DIR}/DN3D-mister" "/media/fat/games/DN3D/bin"
        remote_exec "chmod +x /media/fat/games/DN3D/bin/DN3D-mister"
    else
        echo "[deploy] AVISO: ${BUILD_DIR}/DN3D-mister no existe — omitiendo."
    fi
else
    echo "[deploy] engine DN3D ARM desactivado por selección."
fi

if [ "${DEPLOY_GAME}" = "1" ]; then
    if [ -d "${DIST_DIR}/game" ] && [ -n "$(find "${DIST_DIR}/game" -mindepth 1 -print -quit 2>/dev/null)" ]; then
        echo "[deploy] rsync: dist/game -> /media/fat/games/DN3D (solo faltantes)..."
        remote_rsync_dir_if_missing "${DIST_DIR}/game" "/media/fat/games/DN3D"
    else
        echo "[deploy] AVISO: ${DIST_DIR}/game está vacío o no existe — omitiendo."
    fi
else
    echo "[deploy] contenido dist/game desactivado por selección."
fi

if [ "${DEPLOY_GAME}" = "1" ]; then
    if [ -f "${BUILD_DIR}/test-video" ]; then
        echo "[deploy] rsync: test-video diagnóstico..."
        remote_rsync_file "${BUILD_DIR}/test-video" "/media/fat/games/DN3D/bin"
        remote_exec "chmod +x /media/fat/games/DN3D/bin/test-video"
    else
        echo "[deploy] AVISO: ${BUILD_DIR}/test-video no existe — omitiendo."
    fi
else
    echo "[deploy] test-video desactivado por selección."
fi

if [ "${DEPLOY_WRAPPER}" = "1" ] || [ "${DEPLOY_GAME}" = "1" ]; then
    if [ -f "${BUILD_DIR}/lib/ld-linux-armhf.so.3" ]; then
        echo "[deploy] rsync: runtime ARM privado..."
        remote_rsync_dir "${BUILD_DIR}/lib" "/media/fat/games/DN3D/lib"
        remote_exec "chmod 755 /media/fat/games/DN3D/lib/ld-linux-armhf.so.3; find /media/fat/games/DN3D/lib -maxdepth 1 -type f ! -name 'ld-linux-armhf.so.3' -exec chmod 644 {} +"
    else
        echo "[deploy] AVISO: ${BUILD_DIR}/lib no existe — omitiendo runtime privado."
    fi
else
    echo "[deploy] runtime ARM privado desactivado por selección."
fi

if [ "${DEPLOY_CORE}" = "1" ]; then
    if RBF_SRC="$(select_rbf_artifact)"; then
        echo "[deploy] rsync: core FPGA ($(basename "${RBF_SRC}")) desde ${RBF_SRC}..."
        remote_rsync_file "${RBF_SRC}" "/media/fat/_Other"
    else
        echo "[deploy] AVISO: core FPGA no encontrado — omitiendo."
    fi
else
    echo "[deploy] core FPGA desactivado por selección."
fi

echo "[deploy] Asegurando contrato MiSTer.ini para autoarranque..."
ensure_mister_ini_DN3D_section

# --------------------------------------------------------------------------
# Crear autoexec.cfg con gamma CRT por defecto (solo si no existe)
# --------------------------------------------------------------------------
remote_exec '
AUTOEXEC=/media/fat/games/DN3D/id1/autoexec.cfg
if [ ! -f "${AUTOEXEC}" ]; then
    cat > "${AUTOEXEC}" <<EOF
// MiSTer_DN3D — configuración por defecto
// Gamma < 1.0 = más brillante (recomendado para CRT)
// Edita a tu gusto: gamma 0.5 (muy brillante) ... 1.0 (original) ... 2.0 (oscuro)
gamma 0.7
EOF
    echo "[deploy] autoexec.cfg creado con gamma 0.7"
else
    echo "[deploy] autoexec.cfg ya existe — no se sobreescribe"
fi
'

# --------------------------------------------------------------------------
# Sincronizar filesystem
# --------------------------------------------------------------------------
remote_exec "sync"

echo "[deploy] Despliegue completado en ${MISTER_IP}."
echo "[deploy] En MiSTer: navega a _Other → DN3D"
echo "[deploy] Para diagnosticar vídeo: ssh ${MISTER_USER}@${MISTER_IP} /media/fat/games/DN3D/bin/test-video bars"
