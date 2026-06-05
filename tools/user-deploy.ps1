[CmdletBinding()]
param(
    [switch]$core,
    [switch]$wrapper,
    [switch]$game,
    [string]$Ip = '192.168.1.211',
    [string]$User = 'root',
    [string]$KeyPath = '',
    [int]$Port = 2222,
    [string]$JumpHost = '',
    [string]$Password = '1'
)

$ErrorActionPreference = 'Stop'

$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$rootDir = Split-Path -Parent $scriptDir

$deployEverything = -not ($core -or $wrapper -or $game)
if ($deployEverything) {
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

$bashExe = Get-RequiredCommand -Names @('bash.exe', 'bash') -Label 'bash'

Push-Location $rootDir
try {
    Write-Host "[deploy] Desplegando a ${User}@${Ip}:${Port}"
    $env:MISTER_DEPLOY_CORE = if ($core) { '1' } else { '0' }
    $env:MISTER_DEPLOY_WRAPPER = if ($wrapper) { '1' } else { '0' }
    $env:MISTER_DEPLOY_GAME = if ($game) { '1' } else { '0' }
    & $bashExe './tools/deploy-to-mister.sh' $Ip $User $KeyPath $Port $JumpHost $Password
    if ($LASTEXITCODE -ne 0) {
        throw 'El deploy falló.'
    }
}
finally {
    Remove-Item Env:MISTER_DEPLOY_CORE -ErrorAction SilentlyContinue
    Remove-Item Env:MISTER_DEPLOY_WRAPPER -ErrorAction SilentlyContinue
    Remove-Item Env:MISTER_DEPLOY_GAME -ErrorAction SilentlyContinue
    Pop-Location
}

Write-Host '[deploy] Terminado.'