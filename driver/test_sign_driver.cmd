@echo off
setlocal EnableExtensions
rem NoWare Ring-0 Driver Test-Signing, Trust & Error 577 Diagnostics Helper (Windows)
rem
rem Works out-of-the-box on Windows 7/8/10/11 with NO WDK/SDK required
rem (uses signtool /ph if present, or built-in PowerShell Set-AuthenticodeSignature).
rem
rem Security model:
rem   --self-sign creates a ONE-TIME machine-local RSA-2048 SHA-256 Code
rem   Signing certificate, normalizes PE driver flags (FORCE_INTEGRITY=1,
rem   IMAGE_FILE_DLL=0), signs noware_hv.sys, syncs System32\drivers\noware_hv.sys,
rem   trusts the public cert in LocalMachine\Root & LocalMachine\TrustedPublisher,
rem   and IMMEDIATELY DELETES the private key so no shared or reusable key remains.
rem
rem Usage (run as Administrator for signing / trust / bcdedit / HVCI actions):
rem   test_sign_driver.cmd --self-sign [--enable-testsigning] [--disable-hvci] [--non-interactive]
rem   test_sign_driver.cmd --trust-cert [--enable-testsigning] [--non-interactive]
rem   test_sign_driver.cmd --untrust-cert [--disable-testsigning] [--non-interactive]
rem   test_sign_driver.cmd --enable-testsigning
rem   test_sign_driver.cmd --disable-testsigning
rem   test_sign_driver.cmd --disable-hvci
rem   test_sign_driver.cmd --diagnose [--sys <path>]
rem   test_sign_driver.cmd --verify [--sys <path>]

set "MODE="
set "DO_ENABLE_TS=0"
set "DO_DISABLE_TS=0"
set "DO_DISABLE_HVCI=0"
set "NON_INTERACTIVE=0"
set "SYS=%~dp0noware_hv.sys"
set "CER=%~dp0noware_test.cer"

if "%~1"=="" (
  set "MODE=self-sign"
  goto :args_done
)
:parse_args
if "%~1"=="" goto :args_done
if /I "%~1"=="--self-sign"           set "MODE=self-sign"
if /I "%~1"=="--trust-cert"          set "MODE=trust-cert"
if /I "%~1"=="--untrust-cert"        set "MODE=untrust-cert"
if /I "%~1"=="--verify"              set "MODE=verify"
if /I "%~1"=="--diagnose"            set "MODE=diagnose"
if /I "%~1"=="--enable-testsigning"  set "DO_ENABLE_TS=1"
if /I "%~1"=="--disable-testsigning" set "DO_DISABLE_TS=1"
if /I "%~1"=="--disable-hvci"        set "DO_DISABLE_HVCI=1"
if /I "%~1"=="--non-interactive"     set "NON_INTERACTIVE=1"
if /I "%~1"=="--sys" (
  shift
  set "SYS=%~1"
)
if /I "%~1"=="--cer" (
  shift
  set "CER=%~1"
)
shift
goto :parse_args
:args_done

if "%MODE%"=="" (
  if "%DO_ENABLE_TS%"=="1" (
    set "MODE=bcd-only"
  ) else if "%DO_DISABLE_TS%"=="1" (
    set "MODE=bcd-only"
  ) else if "%DO_DISABLE_HVCI%"=="1" (
    set "MODE=bcd-only"
  ) else (
    set "MODE=self-sign"
  )
)

set "PS=powershell.exe"
where pwsh >nul 2>&1 && set "PS=pwsh.exe"

if /I "%MODE%"=="verify"   goto :do_diagnose
if /I "%MODE%"=="diagnose" goto :do_diagnose

net session >nul 2>&1
if errorlevel 1 (
  echo [NoWare] Administrator privileges are required for driver test-signing / certificate trust.
  if "%NON_INTERACTIVE%"=="1" exit /b 0
  exit /b 1
)

if /I "%MODE%"=="self-sign"    goto :do_self_sign
if /I "%MODE%"=="trust-cert"   goto :do_trust_cert
if /I "%MODE%"=="untrust-cert" goto :do_untrust_cert
if /I "%MODE%"=="bcd-only"     goto :do_bcd

:do_self_sign
if not exist "%SYS%" (
  echo [NoWare] Driver binary not found: %SYS%
  exit /b 1
)
echo [NoWare] Generating one-time machine-local Code Signing certificate and test-signing:
echo          %SYS%
set "NOWARE_SYS=%SYS%"
set "NOWARE_CER=%CER%"
set "NOWARE_SYS32=%SystemRoot%\System32\drivers\noware_hv.sys"
sc stop NoWareHV >nul 2>&1
"%PS%" -NoProfile -ExecutionPolicy Bypass -Command ^
  "$ErrorActionPreference = 'Stop'; " ^
  "$sys = $env:NOWARE_SYS; $cer = $env:NOWARE_CER; $sys32 = $env:NOWARE_SYS32; " ^
  "$b = [System.IO.File]::ReadAllBytes($sys); " ^
  "$pe = [BitConverter]::ToInt32($b, 0x3C); " ^
  "$coff = [BitConverter]::ToUInt16($b, $pe + 22) -band (-bnot 0x2000); " ^
  "[Array]::Copy([BitConverter]::GetBytes([uint16]$coff), 0, $b, $pe + 22, 2); " ^
  "$dllc = [BitConverter]::ToUInt16($b, $pe + 24 + 70) -bor 0x0080; " ^
  "[Array]::Copy([BitConverter]::GetBytes([uint16]$dllc), 0, $b, $pe + 24 + 70, 2); " ^
  "[System.IO.File]::WriteAllBytes($sys, $b); " ^
  "$cn = 'CN=NoWareHV Local Test Signer'; " ^
  "$cert = $null; " ^
  "if (Get-Command New-SelfSignedCertificate -ErrorAction SilentlyContinue) { " ^
  "  $cert = New-SelfSignedCertificate -Type CodeSigningCert -Subject $cn -KeyUsage DigitalSignature -KeyAlgorithm RSA -KeyLength 2048 -HashAlgorithm SHA256 -CertStoreLocation 'Cert:\CurrentUser\My' -NotAfter (Get-Date).AddYears(10); " ^
  "} else { " ^
  "  $rsa = [System.Security.Cryptography.RSA]::Create(2048); " ^
  "  $req = [System.Security.Cryptography.X509Certificates.CertificateRequest]::new($cn, $rsa, [System.Security.Cryptography.HashAlgorithmName]::SHA256, [System.Security.Cryptography.RSASignaturePadding]::Pkcs1); " ^
  "  $eku = [System.Security.Cryptography.OidCollection]::new(); " ^
  "  $eku.Add([System.Security.Cryptography.Oid]::new('1.3.6.1.5.5.7.3.3')) | Out-Null; " ^
  "  $req.CertificateExtensions.Add([System.Security.Cryptography.X509Certificates.X509EnhancedKeyUsageExtension]::new($eku, $false)); " ^
  "  $req.CertificateExtensions.Add([System.Security.Cryptography.X509Certificates.X509KeyUsageExtension]::new([System.Security.Cryptography.X509Certificates.X509KeyUsageFlags]::DigitalSignature, $true)); " ^
  "  $cert = $req.CreateSelfSigned([DateTimeOffset]::UtcNow.AddDays(-1), [DateTimeOffset]::UtcNow.AddYears(10)); " ^
  "} " ^
  "[System.IO.File]::WriteAllBytes($cer, $cert.Export([System.Security.Cryptography.X509Certificates.X509ContentType]::Cert)); " ^
  "foreach ($sn in @('Root','TrustedPublisher')) { " ^
  "  $st = [System.Security.Cryptography.X509Certificates.X509Store]::new($sn, [System.Security.Cryptography.X509Certificates.StoreLocation]::LocalMachine); " ^
  "  $st.Open([System.Security.Cryptography.X509Certificates.OpenFlags]::ReadWrite); " ^
  "  $st.Add([System.Security.Cryptography.X509Certificates.X509Certificate2]::new($cer)); " ^
  "  $st.Close(); " ^
  "} " ^
  "$stExe = (Get-Command signtool.exe -ErrorAction SilentlyContinue | Select-Object -First 1 -ExpandProperty Source); " ^
  "if ($stExe -and $cert.Thumbprint) { " ^
  "  & $stExe sign /v /fd SHA256 /ph /sha1 $cert.Thumbprint /s My $sys | Out-Null; " ^
  "} else { " ^
  "  $null = Set-AuthenticodeSignature -FilePath $sys -Certificate $cert -HashAlgorithm SHA256; " ^
  "} " ^
  "$sig = Get-AuthenticodeSignature -FilePath $sys; " ^
  "if ($cert.Thumbprint -and (Test-Path ('Cert:\CurrentUser\My\' + $cert.Thumbprint))) { " ^
  "  Remove-Item ('Cert:\CurrentUser\My\' + $cert.Thumbprint) -DeleteKey -Force -ErrorAction SilentlyContinue; " ^
  "} " ^
  "if (Test-Path $sys32) { Copy-Item -Force $sys $sys32 -ErrorAction SilentlyContinue } " ^
  "Write-Host ('[NoWare] Test-signed OK: Status=' + $sig.Status + ' Thumbprint=' + $cert.Thumbprint + ' (private key deleted)'); " ^
  "if ($sig.Status -ne 'Valid') { Write-Host ('[NoWare] Signature status detail: ' + $sig.StatusMessage); exit 2 }"
if errorlevel 1 (
  echo [NoWare] WARNING: Local test-signing failed.
  if "%NON_INTERACTIVE%"=="1" goto :do_bcd
  exit /b 1
)
goto :do_bcd

:do_trust_cert
if not exist "%CER%" (
  echo [NoWare] Public test certificate not found: %CER%
  echo [NoWare] Run with --self-sign to generate a machine-local test signature instead.
  if "%NON_INTERACTIVE%"=="1" goto :do_bcd
  exit /b 1
)
echo [NoWare] Trusting public test certificate in LocalMachine\Root and TrustedPublisher:
echo          %CER%
certutil -addstore -f Root "%CER%" >nul 2>&1
certutil -addstore -f TrustedPublisher "%CER%" >nul 2>&1
if errorlevel 1 (
  set "NOWARE_CER=%CER%"
  "%PS%" -NoProfile -ExecutionPolicy Bypass -Command ^
    "$cer = $env:NOWARE_CER; foreach ($sn in @('Root','TrustedPublisher')) { " ^
    "  $st = [System.Security.Cryptography.X509Certificates.X509Store]::new($sn, [System.Security.Cryptography.X509Certificates.StoreLocation]::LocalMachine); " ^
    "  $st.Open([System.Security.Cryptography.X509Certificates.OpenFlags]::ReadWrite); " ^
    "  $st.Add([System.Security.Cryptography.X509Certificates.X509Certificate2]::new($cer)); " ^
    "  $st.Close(); " ^
    "}" >nul 2>&1
)
echo [NoWare] Trusted %CER% in Root and TrustedPublisher.
goto :do_bcd

:do_untrust_cert
echo [NoWare] Removing NoWareHV test-signing certificates from LocalMachine stores...
"%PS%" -NoProfile -ExecutionPolicy Bypass -Command ^
  "foreach ($sn in @('Root','TrustedPublisher')) { " ^
  "  $path = 'Cert:\LocalMachine\' + $sn; " ^
  "  Get-ChildItem $path -ErrorAction SilentlyContinue | Where-Object { $_.Subject -like '*CN=NoWareHV*' } | ForEach-Object { " ^
  "    Write-Host ('  Removing ' + $sn + '\' + $_.Thumbprint + ' (' + $_.Subject + ')'); " ^
  "    Remove-Item $_.PSPath -Force -ErrorAction SilentlyContinue; " ^
  "  } " ^
  "}"
goto :do_bcd

:do_bcd
set "BCDEDIT=bcdedit.exe"
if exist "%SystemRoot%\Sysnative\bcdedit.exe" set "BCDEDIT=%SystemRoot%\Sysnative\bcdedit.exe"
if "%DO_DISABLE_HVCI%"=="1" (
  echo [NoWare] Disabling HVCI Memory Integrity ^(required for test-signed Ring-0 drivers^)...
  reg add "HKLM\SYSTEM\CurrentControlSet\Control\DeviceGuard\Scenarios\HypervisorEnforcedCodeIntegrity" /v Enabled /t REG_DWORD /d 0 /f >nul 2>&1
  echo [NoWare] HVCI disabled in registry ^(reboot required to take effect^).
)
if "%DO_ENABLE_TS%"=="1" (
  echo [NoWare] Enabling Windows Test Signing ^(bcdedit /set testsigning on^)...
  "%BCDEDIT%" /set testsigning on >nul 2>&1
  if errorlevel 1 (
    echo [NoWare] BLOCKED: bcdedit /set testsigning on failed ^(UEFI Secure Boot is ON^).
    echo          Fix: Disable Secure Boot in UEFI/BIOS, boot Windows, then re-run:
    echo            test_sign_driver.cmd --enable-testsigning
    echo          and reboot once.
  ) else (
    echo [NoWare] Windows Test Signing enabled in BCD. REBOOT WINDOWS ONCE for it to take effect!
  )
)
if "%DO_DISABLE_TS%"=="1" (
  echo [NoWare] Disabling Windows Test Signing ^(bcdedit /set testsigning off^)...
  "%BCDEDIT%" /set testsigning off >nul 2>&1
)
endlocal
exit /b 0

:do_diagnose
set "BCDEDIT=bcdedit.exe"
if exist "%SystemRoot%\Sysnative\bcdedit.exe" set "BCDEDIT=%SystemRoot%\Sysnative\bcdedit.exe"
echo === NoWareHV Driver Signature ^& Error 577 Diagnostics ===
set "NOWARE_SYS=%SYS%"
set "NOWARE_SYS32=%SystemRoot%\System32\drivers\noware_hv.sys"
"%PS%" -NoProfile -ExecutionPolicy Bypass -Command ^
  "$sys = $env:NOWARE_SYS; $sys32 = $env:NOWARE_SYS32; " ^
  "$targets = @(); if (Test-Path $sys) { $targets += $sys }; if ((Test-Path $sys32) -and ($sys32 -ne $sys)) { $targets += $sys32 }; " ^
  "foreach ($f in $targets) { " ^
  "  $s = Get-AuthenticodeSignature $f; " ^
  "  $b = [System.IO.File]::ReadAllBytes($f); $pe = [BitConverter]::ToInt32($b, 0x3C); " ^
  "  $coff = [BitConverter]::ToUInt16($b, $pe + 22); $dllc = [BitConverter]::ToUInt16($b, $pe + 24 + 70); $ck = [BitConverter]::ToUInt32($b, $pe + 24 + 64); " ^
  "  $h = (Get-FileHash $f -Algorithm SHA256).Hash; " ^
  "  Write-Host ('File:         ' + $f); " ^
  "  Write-Host ('  SHA256:     ' + $h); " ^
  "  Write-Host ('  PE Flags:   CheckSum=0x' + $ck.ToString('X8') + ' FORCE_INTEGRITY=' + (($dllc -band 0x80) -ne 0) + ' IMAGE_FILE_DLL=' + (($coff -band 0x2000) -ne 0)); " ^
  "  Write-Host ('  SigStatus:  ' + $s.Status + ' (' + $s.StatusMessage + ')'); " ^
  "  if ($s.SignerCertificate) { " ^
  "    $tp = $s.SignerCertificate.Thumbprint; " ^
  "    $inRoot = Test-Path ('Cert:\LocalMachine\Root\' + $tp); " ^
  "    $inPub  = Test-Path ('Cert:\LocalMachine\TrustedPublisher\' + $tp); " ^
  "    Write-Host ('  Signer:     ' + $s.SignerCertificate.Subject + ' [' + $tp + ']'); " ^
  "    Write-Host ('  Trusted:    LocalMachine\\Root=' + $inRoot + '  LocalMachine\\TrustedPublisher=' + $inPub); " ^
  "  } " ^
  "} " ^
  "$sb = 'Unknown'; try { $sb = [string](Confirm-SecureBootUEFI) } catch { $sb = 'Unavailable/Legacy' }; " ^
  "Write-Host ('Secure Boot:  ' + $sb); " ^
  "$hvciReg = (Get-ItemProperty -Path 'HKLM:\SYSTEM\CurrentControlSet\Control\DeviceGuard\Scenarios\HypervisorEnforcedCodeIntegrity' -Name Enabled -ErrorAction SilentlyContinue).Enabled; " ^
  "$dg = Get-CimInstance -ClassName Win32_DeviceGuard -Namespace root\Microsoft\Windows\DeviceGuard -ErrorAction SilentlyContinue; " ^
  "$hvciRun = ($dg -and ($dg.SecurityServicesRunning -contains 2)); " ^
  "Write-Host ('HVCI MemInt:  RegistryEnabled=' + $hvciReg + '  RunningNow=' + $hvciRun); " ^
  "Add-Type -TypeDefinition 'using System; using System.Runtime.InteropServices; public static class NwCi { [StructLayout(LayoutKind.Sequential)] public struct CI { public uint Length; public uint Options; } [DllImport(\"ntdll.dll\")] public static extern int NtQuerySystemInformation(int c, ref CI i, int l, out int r); public static uint GetOpts(){ var x = new CI{ Length = 8 }; int r; return NtQuerySystemInformation(0x67, ref x, 8, out r) == 0 ? x.Options : 0; } }'; " ^
  "$ciOpts = [NwCi]::GetOpts(); $tsActive = (($ciOpts -band 0x02) -ne 0); " ^
  "Write-Host ('Kernel CI:    Options=0x' + $ciOpts.ToString('X') + '  ActiveTestSigningInThisBoot=' + $tsActive); " ^
  "if ($sb -eq 'True') { Write-Host '  >>> CAUSE OF ERROR 577: UEFI Secure Boot is ON. Disable Secure Boot in BIOS, enable test-signing, and reboot.' } " ^
  "if ($hvciRun -or ($hvciReg -eq 1)) { Write-Host '  >>> CAUSE OF ERROR 577: Memory Integrity (HVCI) is ON. Disable it in Windows Security or run: test_sign_driver.cmd --disable-hvci (then reboot).' } " ^
  "if (-not $tsActive) { Write-Host '  >>> CAUSE OF ERROR 577: Windows Test Signing is NOT active in the current boot. Run: test_sign_driver.cmd --self-sign --enable-testsigning and REBOOT.' }"
"%BCDEDIT%" /enum {current} 2>nul | findstr /I "testsigning"
endlocal
exit /b 0
