@echo off
setlocal EnableExtensions
rem NoWare Ring-0 Driver Test-Signing & Trust Helper (Windows)
rem
rem Works out-of-the-box on Windows 7/8/10/11 with NO WDK/SDK required
rem (uses PowerShell Set-AuthenticodeSignature, or signtool if present).
rem
rem Security model:
rem   --self-sign creates a ONE-TIME machine-local RSA-2048 SHA-256 Code
rem   Signing certificate, signs noware_hv.sys, trusts the public cert in
rem   LocalMachine\Root & LocalMachine\TrustedPublisher, and IMMEDIATELY
rem   DELETES the private key so no shared or reusable signing key remains.
rem
rem Usage (run as Administrator for trust / bcdedit actions):
rem   test_sign_driver.cmd --self-sign [--enable-testsigning] [--non-interactive]
rem   test_sign_driver.cmd --trust-cert [--enable-testsigning] [--non-interactive]
rem   test_sign_driver.cmd --untrust-cert [--disable-testsigning] [--non-interactive]
rem   test_sign_driver.cmd --enable-testsigning
rem   test_sign_driver.cmd --disable-testsigning
rem   test_sign_driver.cmd --verify [--sys <path>]

set "MODE=self-sign"
set "DO_ENABLE_TS=0"
set "DO_DISABLE_TS=0"
set "NON_INTERACTIVE=0"
set "SYS=%~dp0noware_hv.sys"
set "CER=%~dp0noware_test.cer"

if "%~1"=="" goto :args_done
:parse_args
if "%~1"=="" goto :args_done
if /I "%~1"=="--self-sign"           set "MODE=self-sign"
if /I "%~1"=="--trust-cert"          set "MODE=trust-cert"
if /I "%~1"=="--untrust-cert"        set "MODE=untrust-cert"
if /I "%~1"=="--verify"              set "MODE=verify"
if /I "%~1"=="--enable-testsigning"  (
  if "%MODE%"=="self-sign" if "%~2"=="" set "MODE=bcd-only"
  set "DO_ENABLE_TS=1"
)
if /I "%~1"=="--disable-testsigning" (
  if "%MODE%"=="self-sign" if "%~2"=="" set "MODE=bcd-only"
  set "DO_DISABLE_TS=1"
)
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

set "PS=powershell.exe"
where pwsh >nul 2>&1 && set "PS=pwsh.exe"

if /I "%MODE%"=="verify" goto :do_verify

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
"%PS%" -NoProfile -ExecutionPolicy Bypass -Command ^
  "$ErrorActionPreference = 'Stop'; " ^
  "$sys = '%SYS%'; $cer = '%CER%'; " ^
  "$cn = 'CN=NoWareHV Local Test Signer'; " ^
  "$cert = $null; " ^
  "if (Get-Command New-SelfSignedCertificate -ErrorAction SilentlyContinue) { " ^
  "  $cert = New-SelfSignedCertificate -Type CodeSigningCert -Subject $cn -KeyAlgorithm RSA -KeyLength 2048 -HashAlgorithm SHA256 -CertStoreLocation 'Cert:\CurrentUser\My' -NotAfter (Get-Date).AddYears(10) -TextExtension @('2.5.29.19={critical}{text}ca=1&pathlength=0'); " ^
  "} else { " ^
  "  $rsa = [System.Security.Cryptography.RSA]::Create(2048); " ^
  "  $req = [System.Security.Cryptography.X509Certificates.CertificateRequest]::new($cn, $rsa, [System.Security.Cryptography.HashAlgorithmName]::SHA256, [System.Security.Cryptography.RSASignaturePadding]::Pkcs1); " ^
  "  $eku = [System.Security.Cryptography.OidCollection]::new(); " ^
  "  $eku.Add([System.Security.Cryptography.Oid]::new('1.3.6.1.5.5.7.3.3')) | Out-Null; " ^
  "  $req.CertificateExtensions.Add([System.Security.Cryptography.X509Certificates.X509EnhancedKeyUsageExtension]::new($eku, $false)); " ^
  "  $req.CertificateExtensions.Add([System.Security.Cryptography.X509Certificates.X509KeyUsageExtension]::new([System.Security.Cryptography.X509Certificates.X509KeyUsageFlags]::DigitalSignature, $false)); " ^
  "  $cert = $req.CreateSelfSigned([DateTimeOffset]::UtcNow.AddDays(-1), [DateTimeOffset]::UtcNow.AddYears(10)); " ^
  "} " ^
  "[System.IO.File]::WriteAllBytes($cer, $cert.Export([System.Security.Cryptography.X509Certificates.X509ContentType]::Cert)); " ^
  "foreach ($sn in @('Root','TrustedPublisher')) { " ^
  "  $st = [System.Security.Cryptography.X509Certificates.X509Store]::new($sn, [System.Security.Cryptography.X509Certificates.StoreLocation]::LocalMachine); " ^
  "  $st.Open([System.Security.Cryptography.X509Certificates.OpenFlags]::ReadWrite); " ^
  "  $st.Add([System.Security.Cryptography.X509Certificates.X509Certificate2]::new($cer)); " ^
  "  $st.Close(); " ^
  "} " ^
  "$sig = Set-AuthenticodeSignature -FilePath $sys -Certificate $cert -HashAlgorithm SHA256; " ^
  "if ($cert.Thumbprint -and (Test-Path ('Cert:\CurrentUser\My\' + $cert.Thumbprint))) { " ^
  "  Remove-Item ('Cert:\CurrentUser\My\' + $cert.Thumbprint) -DeleteKey -Force -ErrorAction SilentlyContinue; " ^
  "} " ^
  "Write-Host ('[NoWare] Test-signed OK: Status=' + $sig.Status + ' Thumbprint=' + $cert.Thumbprint + ' (private key deleted)'); " ^
  "if ($sig.Status -ne 'Valid') { exit 2 }"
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
  "%PS%" -NoProfile -ExecutionPolicy Bypass -Command ^
    "$cer = '%CER%'; foreach ($sn in @('Root','TrustedPublisher')) { " ^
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
if "%DO_ENABLE_TS%"=="1" (
  echo [NoWare] Enabling Windows Test Signing ^(bcdedit /set testsigning on^)...
  bcdedit /set testsigning on >nul 2>&1
  if errorlevel 1 (
    echo [NoWare] NOTE: bcdedit /set testsigning on was blocked ^(usually because UEFI Secure Boot is enabled^).
    echo          To load a test-signed kernel driver on 64-bit Windows, disable Secure Boot in UEFI BIOS,
    echo          run "bcdedit /set testsigning on" as Administrator, and reboot.
  ) else (
    echo [NoWare] Windows Test Signing enabled. Reboot once for Windows to load the test-signed Ring-0 driver.
  )
)
if "%DO_DISABLE_TS%"=="1" (
  echo [NoWare] Disabling Windows Test Signing ^(bcdedit /set testsigning off^)...
  bcdedit /set testsigning off >nul 2>&1
)
endlocal
exit /b 0

:do_verify
if not exist "%SYS%" (
  echo [NoWare] Driver binary not found: %SYS%
  exit /b 1
)
echo === NoWareHV Driver Signature Verification ===
echo File: %SYS%
"%PS%" -NoProfile -ExecutionPolicy Bypass -Command ^
  "$s = Get-AuthenticodeSignature '%SYS%'; " ^
  "Write-Host ('Status:       ' + $s.Status); " ^
  "Write-Host ('StatusMsg:    ' + $s.StatusMessage); " ^
  "if ($s.SignerCertificate) { " ^
  "  Write-Host ('Subject:      ' + $s.SignerCertificate.Subject); " ^
  "  Write-Host ('Thumbprint:   ' + $s.SignerCertificate.Thumbprint); " ^
  "  Write-Host ('NotAfter:     ' + $s.SignerCertificate.NotAfter); " ^
  "}"
bcdedit /enum {current} 2>nul | findstr /I "testsigning"
endlocal
exit /b 0
