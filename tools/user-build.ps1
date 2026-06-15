[CmdletBinding()]
param(
    [switch]$core,
    [switch]$wrapper,
    [switch]$game,
    [switch]$clean
)

$ErrorActionPreference = 'Stop'

$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$rootDir = Split-Path -Parent $scriptDir
$tempRoot = 'C:\Temp'
$tempBuildName = 'DUKE3D_build_user'
$tempBuildDir = Join-Path $tempRoot $tempBuildName

$buildEverything = -not ($core -or $wrapper -or $game)
if ($buildEverything) {
    $core = $true
    $wrapper = $true
    $game = $true
}

function Get-RequiredCommand {
    param(
        [string[]]$Names,
        [string]$Label
    )

    foreach ($name in $Names) {
        $command = Get-Command $name -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($command) {
            return $command.Source
        }
    }

    throw "No se encontró $Label en PATH."
}

function Invoke-BashStep {
    param(
        [string]$Label,
        [string[]]$Arguments
    )

    Write-Host "[build] $Label"
    & $script:bashExe @Arguments
    if ($LASTEXITCODE -ne 0) {
        throw "Fallo en: $Label"
    }
}

function Reset-Directory {
    param([string]$Path)

    if (Test-Path $Path) {
        Remove-Item $Path -Recurse -Force
    }

    New-Item -ItemType Directory -Path $Path -Force | Out-Null
}

function Copy-RequiredCoreSources {
    Write-Host "[core] Preparando copia temporal en $tempBuildDir"
    New-Item -ItemType Directory -Path $tempRoot -Force | Out-Null
    Reset-Directory -Path $tempBuildDir

    Copy-Item -Path (Join-Path $rootDir 'fpga') -Destination (Join-Path $tempBuildDir 'fpga') -Recurse -Force
    Copy-Item -Path (Join-Path $rootDir 'rtl') -Destination (Join-Path $tempBuildDir 'rtl') -Recurse -Force
    Copy-Item -Path (Join-Path $rootDir 'sys') -Destination (Join-Path $tempBuildDir 'sys') -Recurse -Force

    New-Item -ItemType Directory -Path (Join-Path $tempBuildDir 'build\quartus-root') -Force | Out-Null
    New-Item -ItemType Directory -Path (Join-Path $tempBuildDir 'dist\_Other') -Force | Out-Null
}

function Copy-CoreArtifactsBack {
    $tempQuartusDir = Join-Path $tempBuildDir 'build\quartus-root'
    $workspaceQuartusDir = Join-Path $rootDir 'build\quartus-root'
    $tempRbf = Join-Path $tempBuildDir 'dist\_Other\DUKE3D.rbf'
    $workspaceRbfDir = Join-Path $rootDir 'dist\_Other'

    if (-not (Test-Path $tempRbf)) {
        throw "No se generó $tempRbf"
    }

    New-Item -ItemType Directory -Path $workspaceQuartusDir -Force | Out-Null
    New-Item -ItemType Directory -Path $workspaceRbfDir -Force | Out-Null

    Get-ChildItem -Path $tempQuartusDir -File | Copy-Item -Destination $workspaceQuartusDir -Force
    Copy-Item -Path $tempRbf -Destination (Join-Path $workspaceRbfDir 'DUKE3D.rbf') -Force
}

function Invoke-CoreBuild {
    $quartusShExe = Get-RequiredCommand -Names @('quartus_sh.exe', 'quartus_sh') -Label 'Quartus quartus_sh'
    $quartusCpfExe = Get-RequiredCommand -Names @('quartus_cpf.exe', 'quartus_cpf') -Label 'Quartus quartus_cpf'

    Copy-RequiredCoreSources

    $tempFpgaDir = Join-Path $tempBuildDir 'fpga'
    $tempSof = Join-Path $tempBuildDir 'build\quartus-root\DUKE3D.sof'
    $tempRbf = Join-Path $tempBuildDir 'dist\_Other\DUKE3D.rbf'

    Write-Host "[core] Compilando en $tempFpgaDir"
    Push-Location $tempFpgaDir
    try {
        & $quartusShExe '--flow' 'compile' 'DUKE3D'
        if ($LASTEXITCODE -ne 0) {
            throw 'Quartus compile falló.'
        }

        if (-not (Test-Path $tempSof)) {
            throw "No se encontró $tempSof después de compilar."
        }

        & $quartusCpfExe '-c' '-o' 'bitstream_compression=on' $tempSof $tempRbf
        if ($LASTEXITCODE -ne 0) {
            throw 'quartus_cpf falló.'
        }
    }
    finally {
        Pop-Location
    }

    Copy-CoreArtifactsBack
    Write-Host "[core] OK: $(Join-Path $rootDir 'dist\_Other\DUKE3D.rbf')"
}

$bashExe = Get-RequiredCommand -Names @('bash.exe', 'bash') -Label 'bash'

Push-Location $rootDir
try {
    if ($clean -and ($buildEverything -or $game)) {
        Invoke-BashStep -Label 'Limpiando artefactos del game' -Arguments @('./tools/build-armhf.sh', 'clean')
    }

    if ($clean -and ($buildEverything -or $wrapper)) {
        Invoke-BashStep -Label 'Limpiando artefactos del wrapper' -Arguments @('./tools/build-armhf.sh', 'clean-wrapper')
    }

    if ($buildEverything) {
        Invoke-BashStep -Label 'Compilando wrapper + game + runtime' -Arguments @('./tools/build-armhf.sh', 'all')
    }
    else {
        if ($wrapper) {
            Invoke-BashStep -Label 'Compilando wrapper' -Arguments @('./tools/build-armhf.sh', 'wrapper')
        }

        if ($game) {
            Invoke-BashStep -Label 'Compilando game' -Arguments @('./tools/build-armhf.sh', 'engine')
        }

        if ($wrapper -or $game) {
            Invoke-BashStep -Label 'Preparando runtime ARM' -Arguments @('./tools/build-armhf.sh', 'runtime')
        }
    }

    if ($core) {
        Invoke-CoreBuild
    }
}
finally {
    Pop-Location
}

Write-Host '[build] Terminado.'