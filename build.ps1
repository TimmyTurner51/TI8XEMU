param([switch]$Quick)
$ErrorActionPreference = 'Stop'
if (!$env:CEDEV) { $env:CEDEV = 'C:/CEdev' }
$env:Path = "$env:CEDEV/bin;" + $env:Path
$env:HOST_PROFILE = '1'
Push-Location $PSScriptRoot
try {
    python tools/resident.py
    if ($LASTEXITCODE) { throw 'Resident generation failed' }
    python tools/gen_fast.py
    if ($LASTEXITCODE) { throw 'Native code generation failed' }
    $target = if ($Quick) { 'bin/TI8XEMU.bin' } else { 'all' }
    & "$env:CEDEV/bin/make.exe" -B -j4 $target
    if ($LASTEXITCODE) { throw 'CEdev build failed' }
    Get-ChildItem bin/TI8XEMU.* | Select-Object Name,Length
    if (!$Quick) { (Get-FileHash bin/TI8XEMU.8xp).Hash }
} finally { Pop-Location }
