# Mister_duke3d

Port de **Duke Nukem 3D** para MiSTer FPGA (DE10-Nano) usando el patrón ARM software renderer + FPGA
scanout, inspirado en [sonic-mania-mister](https://github.com/kimchiman52/sonic-mania-mister).

> **Esto no es un core FPGA de Duke Nukem 3D.** El motor, la lógica de juego y el render corren 100% en
> el ARM Cortex-A9 del HPS. La FPGA solo escanea un framebuffer RGB565 escrito en DDR3 y genera
> la señal de vídeo nativa.

---

## Arquitectura

```
MiSTer OSD
  -> main=Mister_duke3d  (MiSTer.ini)
  -> Mister_duke3d wrapper
  -> carga DUKE3D.rbf
    -> valida duke3d.grp
       -> execve() duke3d-mister
            -> render software 320x200 (8-bit palettized)
        -> showframe() (MISTER_PLATFORM): convierte paleta -> RGB565
        -> native_video_writer: escribe BUF0/BUF1 en DDR3 @0x3A000000
        -> audio por ALSA (HPS Linux)
  FPGA: native_video_reader
      -> lee DDR3 y genera salida de video nativa 15 kHz
       -> salida HDMI / DAC / CRT
```

## Mapa de memoria DDR3

| Región   | Offset       | Tamaño      | Descripción                         |
|----------|--------------|-------------|-------------------------------------|
| CTRL     | +0x00000     | 64 B        | active_buf, frame_counter (ARM→FPGA)|
| FEEDBACK | +0x00040     | 64 B        | displayed_buf, vblank_cnt (FPGA→ARM)|
| BUF0     | +0x00100     | 153 600 B   | 320×240 × 2 bytes RGB565            |
| BUF1     | +0x25900     | 153 600 B   | 320×240 × 2 bytes RGB565            |

Base física: `0x3A000000`

## Requisitos

- MiSTer FPGA (DE10-Nano)
- `duke3d.grp` aportado por el usuario (shareware o versión completa) — **no redistribuible**
- Toolchain armhf (Debian Bullseye, como en sonic-mania-mister)
- Quartus Prime para sintetizar el core FPGA

## Instalación (release)

```
/media/fat/
  Mister_duke3d          <- wrapper HPS (copiar aquí)
  _Other/
    DUKE3D.rbf           <- core FPGA
  games/DUKE3D/
    bin/duke3d-mister    <- engine ARM
    duke3d.grp          <- APORTADO POR EL USUARIO
    music/              <- opcional (alternativas .ogg/.mid)
```

## Configuración MiSTer.ini

Añade o ajusta estas líneas en `/media/fat/MiSTer.ini`:

```ini
[DUKE3D]
main=Mister_duke3d
vga_scaler=0

[Mister_duke3d]
main=Mister_duke3d
; REQUERIDO: desactiva el escalador de vídeo; el core genera timing nativo.
; Con vga_scaler=1 la imagen aparece en negro o corrupta.
vga_scaler=0
```

Mantén ambas secciones. Hay bitstreams antiguos que anuncian `DUKE3D` como
nombre de core y otros más nuevos que anuncian `Mister_duke3d`; si falta una de
las dos, MiSTer puede cargar el RBF pero no ejecutar el wrapper.

El firmware de MiSTer invoca el wrapper pasando la ruta del RBF como `argv[1]`:

```
/media/fat/Mister_duke3d /media/fat/_Other/DUKE3D.rbf
```

La unica ubicacion valida del codigo fuente del wrapper es
`src/mister-wrapper-hps/`. `build/mister-wrapper-hps/` contiene solo
artefactos compilados.

## Compilar

La forma simple de uso diario en Windows es con estos scripts:

```powershell
# Todo: core + wrapper + game
pwsh -File .\tools\user-build.ps1

# Solo una parte
pwsh -File .\tools\user-build.ps1 -core
pwsh -File .\tools\user-build.ps1 -wrapper
pwsh -File .\tools\user-build.ps1 -game

# Forzar recompilacion completa del game (sin incremental)
pwsh -File .\tools\user-build.ps1 -game -clean

# Deploy a la MiSTer configurada por defecto
pwsh -File .\tools\user-deploy.ps1

# Deploy solo una parte
pwsh -File .\tools\user-deploy.ps1 -core
pwsh -File .\tools\user-deploy.ps1 -wrapper
pwsh -File .\tools\user-deploy.ps1 -game
```

`user-build.ps1` compila el core en `C:\Temp\DUKE3D_build_user` para evitar
los problemas de Quartus dentro del workspace sincronizado, y luego copia el
`DUKE3D.rbf` generado a `dist/_Other/DUKE3D.rbf`.

`-wrapper` compila solo el wrapper HPS. `-game` compila solo el engine y luego
prepara el runtime ARM asociado. Por defecto, `-game` usa compilacion
incremental (`make`). Si quieres recompilar el engine desde cero, añade
`-clean` junto con `-game`.

Con `-wrapper -clean`, el script limpia primero los artefactos del wrapper y
luego recompila el wrapper antes de preparar el runtime ARM.

```bash
# Toolchain armhf (una vez)
./tools/build-armhf.sh setup

# Compilar engine + wrapper y preparar runtime ARM privado
./tools/build-armhf.sh all

# Compilar el proyecto Quartus desde fpga/ y generar el RBF canónico
pushd fpga
quartus_sh --flow compile DUKE3D
quartus_cpf -c -o bitstream_compression=on ../build/quartus-root/DUKE3D.sof ../dist/_Other/DUKE3D.rbf
popd

# Empaquetar release
./tools/package-release.sh

# Desplegar a MiSTer por SSH
./tools/deploy-to-mister.sh <IP_MISTER>
```

El proyecto Quartus vive en `fpga/`. Sus salidas de compilación van a
`build/quartus-root/`, y el único artefacto RBF canónico del repo es
`dist/_Other/DUKE3D.rbf`.

`deploy-to-mister.sh` despliega exclusivamente `dist/_Other/DUKE3D.rbf`.
Si ese archivo no existe, el script avisa y omite el core FPGA.

`build-armhf.sh all` también deja un runtime ARM privado en
`build/armhf/lib/` y parchea `Mister_duke3d` y `duke3d-mister` para cargar ese
loader desde `/media/fat/games/DUKE3D/lib`. Eso evita depender de la versión de
glibc instalada en la MiSTer.

`./tools/build-armhf.sh wrapper` compila el wrapper full directamente desde
`src/mister-wrapper-hps/` y deja los binarios en `build/armhf/` y
`build/mister-wrapper-hps/`.

## MVP — criterios de éxito

1. MiSTer arranca Duke Nukem 3D desde `_Other`.
2. El wrapper valida `duke3d.grp` y lanza el engine.
3. Aparece el menú de Duke Nukem 3D en 240p/HDMI.
4. Se puede jugar el primer nivel (`E1L1: Hollywood Holocaust`) con teclado y ratón USB.
5. El frame counter DDR3 avanza sin tearing evidente.
6. Audio básico por ALSA (ruta HPS Linux) funciona sin cortes graves.

## Licencia

El código fuente de este repositorio se distribuye bajo **GPL-2.0** (siguiendo la licencia del
código fuente de Duke Nukem 3D). Los datos del juego (`duke3d.grp` y recursos asociados) **no están incluidos** y
siguen sujetos al copyright de 3D Realms / Gearbox / Bethesda según la edición.

Ver `LICENSES/` para el texto completo.

## Referencias

- [sonic-mania-mister](https://github.com/kimchiman52/sonic-mania-mister) — patrón base ARM+FPGA
- [3s-mister-arm](https://github.com/kimchiman52/3s-mister-arm) — segundo ejemplo del mismo patrón
- Duke Nukem 3D (fuentes y ports comunitarios) — referencia de código y comportamiento del juego
- Motor base técnico del port anterior — referencia de integración ARM/software renderer

