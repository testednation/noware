$ErrorActionPreference = 'Stop'
$root = 'C:\Users\Administrator\Documents\NoWare'

Write-Host "=== 1. Disk Space Verification ==="
$freeGB = [math]::Round((Get-PSDrive C).Free / 1GB, 2)
Write-Host "C: Free Space = $freeGB GB (target >= 30 GB)"

Write-Host "`n=== 2. Universal Disk Engine Tests (test_blk.exe) ==="
& "$root\build\test_blk.exe"
if ($LASTEXITCODE -ne 0) { throw "test_blk failed" }

Write-Host "`n=== 3. Ring-0 Intel VT-x/EPT Hardware Guest Test (test_vmm.exe) ==="
& "$root\build\test_vmm.exe"
if ($LASTEXITCODE -ne 0) { throw "test_vmm failed" }

Write-Host "`n=== 3B. Pillars 1-5 Feature Tests (Snapshots, vTPM2, SLIRP NAT, Importers, Disk Inspector) ==="
& "$root\build\test_pillars.exe"
if ($LASTEXITCODE -ne 0) { throw "test_pillars failed" }

Write-Host "`n=== 4. Full VmMachine + SVGA3D DX11 + Real VHD CoW Boot (noware-cli.exe) ==="
& "$root\build\noware-cli.exe" status
& "$root\build\noware-cli.exe" run --seconds 1 --disk "C:\Program Files\VMware-WSL\distro.vhd"
if ($LASTEXITCODE -ne 0) { throw "noware-cli run failed" }

Write-Host "`n=== 5. WSLReloaded computecore.dll -> nowared -> Ring-0 VT-x/EPT End-to-End Test ==="
cmd /c "cd /d $root && call env.cmd && cl /nologo /O2 /EHsc /MT /std:c++20 tests\test_wsl_integration.cpp /Fe:build\test_wsl_integration.exe /Fo:build\obj\"
if ($LASTEXITCODE -ne 0) { throw "compile test_wsl_integration failed" }

$daemon = Start-Process -FilePath "$root\build\nowared.exe" -PassThru -WindowStyle Hidden
Start-Sleep -Milliseconds 700
try {
    & "$root\build\noware-cli.exe" ping
    & "$root\build\test_wsl_integration.exe"
    if ($LASTEXITCODE -ne 0) { throw "test_wsl_integration failed" }
} finally {
    if ($daemon -and -not $daemon.HasExited) { Stop-Process -Id $daemon.Id -Force }
}

Write-Host "`n=== ALL NOWARE & WSLRELOADED INTEGRATION TESTS PASSED ==="
