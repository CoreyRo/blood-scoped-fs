#Requires -Version 7.3
# Run from a clean checkout with Blood 0.0.30, Aorta 0.3.2, Git, Node and Clang.
[CmdletBinding()]
param()
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
$root = (Resolve-Path "$PSScriptRoot/../..").Path
$stage = [IO.Directory]::CreateTempSubdirectory('scopedfs-check-').FullName
Push-Location -LiteralPath $root
try {
    $compiler = if ($env:BLOOD_BIN) { $env:BLOOD_BIN } else { (Get-Command blood -CommandType Application | Select-Object -First 1).Source }
    $doctor = & aorta doctor | ConvertFrom-Json
    if (!$doctor.ok -or $doctor.aorta -cne '0.3.2' -or $doctor.version -cnotmatch '^blood 0\.0\.30(\s|$)' -or
        (Resolve-Path -LiteralPath $doctor.executable).Path -ne (Resolve-Path -LiteralPath $compiler).Path) {
        throw 'Expected Aorta 0.3.2 using the same pinned Blood 0.0.30 compiler.'
    }
    & $compiler check --frozen --offline
    & $compiler lint --frozen --offline
    & $compiler test --frozen --offline --engine native
    $suffix = if ($IsWindows) { '.exe' } else { '' }
    & $compiler build --frozen --offline owner.main -o "$stage/owner$suffix"
    $flags = @(if ($IsLinux) { '-pthread' })
    $clang = if ($env:BLOOD_CC) { $env:BLOOD_CC } else { 'clang' }
    & $clang -std=c11 -Ilibrary tests/checkpoint_probe.c library/scoped_native.c library/checkpoint.c @flags -o "$stage/probe$suffix"
    node tests/checkpoint_acceptance.cjs "$stage/probe$suffix"
    node scripts/ci/consume.cjs
} finally {
    Pop-Location
    [IO.Directory]::Delete($stage, $true)
}
