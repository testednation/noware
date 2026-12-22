@echo off
setlocal
rem NoWare ring-0 driver installer (auto-start enabled). Run as Administrator.
rem This script never changes bcdedit / Secure Boot / code-signing policy.
set "SYS=%~dp0noware_hv.sys"
if not exist "%SYS%" (
  echo noware_hv.sys not found next to this script: %SYS%
  exit /b 1
)
net session >nul 2>&1
if errorlevel 1 (
  echo Please run this script as Administrator.
  exit /b 1
)
echo Installing NoWareHV kernel service (auto-start) from:
echo   %SYS%
echo.

rem If Windows test-signing mode is ALREADY enabled and noware_hv.sys is unsigned,
rem locally test-sign it with a trusted self-signed cert so Windows KMCS accepts it.
set "PSBIN=pwsh"
where pwsh >nul 2>&1 || set "PSBIN=powershell"
"%PSBIN%" -NoProfile -ExecutionPolicy Bypass -Command ^
  "$sys = '%SYS%'; " ^
  "$sig = Get-AuthenticodeSignature -FilePath $sys; " ^
  "if ($sig.Status -ne 'Valid') { " ^
  "  $ts = (bcdedit /enum '{current}' 2>$null | Select-String -Pattern 'testsigning\s+Yes'); " ^
  "  if ($ts) { " ^
  "    Write-Host 'Test-signing mode detected and driver is unsigned - applying local test signature...'; " ^
  "    $my = [System.Security.Cryptography.X509Certificates.X509Store]::new('My', [System.Security.Cryptography.X509Certificates.StoreLocation]::LocalMachine); " ^
  "    $my.Open([System.Security.Cryptography.X509Certificates.OpenFlags]::ReadWrite); " ^
  "    $cert = $my.Certificates | Where-Object { $_.Subject -eq 'CN=NoWareHV Test Cert' -and $_.HasPrivateKey } | Select-Object -First 1; " ^
  "    if (-not $cert) { " ^
  "      $rsa = [System.Security.Cryptography.RSA]::Create(2048); " ^
  "      $req = [System.Security.Cryptography.X509Certificates.CertificateRequest]::new('CN=NoWareHV Test Cert', $rsa, [System.Security.Cryptography.HashAlgorithmName]::SHA256, [System.Security.Cryptography.RSASignaturePadding]::Pkcs1); " ^
  "      $eku = [System.Security.Cryptography.OidCollection]::new(); " ^
  "      $eku.Add([System.Security.Cryptography.Oid]::new('1.3.6.1.5.5.7.3.3')) | Out-Null; " ^
  "      $req.CertificateExtensions.Add([System.Security.Cryptography.X509Certificates.X509EnhancedKeyUsageExtension]::new($eku, $false)); " ^
  "      $req.CertificateExtensions.Add([System.Security.Cryptography.X509Certificates.X509KeyUsageExtension]::new([System.Security.Cryptography.X509Certificates.X509KeyUsageFlags]::DigitalSignature, $false)); " ^
  "      $ephem = $req.CreateSelfSigned([DateTimeOffset]::UtcNow.AddDays(-1), [DateTimeOffset]::UtcNow.AddYears(10)); " ^
  "      $pfxBytes = $ephem.Export([System.Security.Cryptography.X509Certificates.X509ContentType]::Pfx, 'noware'); " ^
  "      $cert = [System.Security.Cryptography.X509Certificates.X509Certificate2]::new($pfxBytes, 'noware', [System.Security.Cryptography.X509Certificates.X509KeyStorageFlags]::MachineKeySet -bor [System.Security.Cryptography.X509Certificates.X509KeyStorageFlags]::PersistKeySet -bor [System.Security.Cryptography.X509Certificates.X509KeyStorageFlags]::Exportable); " ^
  "      $my.Add($cert); " ^
  "    } " ^
  "    $my.Close(); " ^
  "    $pubCert = [System.Security.Cryptography.X509Certificates.X509Certificate2]::new($cert.Export([System.Security.Cryptography.X509Certificates.X509ContentType]::Cert)); " ^
  "    foreach ($sn in @('Root','TrustedPublisher')) { " ^
  "      $st = [System.Security.Cryptography.X509Certificates.X509Store]::new($sn, [System.Security.Cryptography.X509Certificates.StoreLocation]::LocalMachine); " ^
  "      $st.Open([System.Security.Cryptography.X509Certificates.OpenFlags]::ReadWrite); " ^
  "      if (-not ($st.Certificates | Where-Object { $_.Thumbprint -eq $pubCert.Thumbprint })) { $st.Add($pubCert) }; " ^
  "      $st.Close(); " ^
  "    } " ^
  "    $res = Set-AuthenticodeSignature -FilePath $sys -Certificate $cert -HashAlgorithm SHA256; " ^
  "    Write-Host ('Test-sign status: ' + $res.Status + ' (' + $res.StatusMessage + ')'); " ^
  "  } " ^
  "}"

sc query NoWareHV >nul 2>&1
if not errorlevel 1 (
  echo NoWareHV service already exists - stopping and updating it for auto-start.
  sc stop NoWareHV >nul 2>&1
  sc config NoWareHV type= kernel start= auto binPath= "%SYS%"
  if errorlevel 1 (
    sc delete NoWareHV >nul 2>&1
    sc create NoWareHV type= kernel start= auto binPath= "%SYS%"
    if errorlevel 1 exit /b 1
  )
) else (
  sc create NoWareHV type= kernel start= auto binPath= "%SYS%"
  if errorlevel 1 exit /b 1
)
sc start NoWareHV
if errorlevel 1 (
  echo.
  echo Driver did not start. If error 577: unsigned/untrusted driver blocked by
  echo Secure Boot / HVCI / driver signature enforcement. On a test PC, enable
  echo test-signing mode:  bcdedit /set testsigning on  ^(then reboot^),
  echo then re-run this script to locally test-sign and start the driver.
  exit /b 1
)
echo NoWareHV started and configured for automatic boot start. Device: \\.\NoWareHV
endlocal
