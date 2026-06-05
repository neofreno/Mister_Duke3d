# dist/ — artefactos de release

Esta carpeta contiene los artefactos compilados listos para instalar en MiSTer.

## Estructura esperada tras el build

```
dist/
  MiSTer_DN3D_YYYYMMDD.zip     <- release empaquetado por package-release.sh
  _Other/
    DN3D.rbf                   <- bitstream FPGA canónico (generado por Quartus)
```

## Generar el release

```bash
# 1. Compilar binarios ARM y su runtime privado
./tools/build-armhf.sh all

# 2. Compilar el proyecto Quartus desde fpga/ y emitir el RBF canónico
pushd fpga
quartus_sh --flow compile DN3D
quartus_cpf -c -o bitstream_compression=on ../build/quartus-root/DN3D.sof ../dist/_Other/DN3D.rbf
popd

# 3. Empaquetar
./tools/package-release.sh
```

## Nota legal

El ZIP de release **no incluye** ni debe incluir `duke3d.grp`
ni ningún asset de DN3D. Solo se distribuye código GPL y el core FPGA.
