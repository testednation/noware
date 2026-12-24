@echo off
setlocal
cd /d "%~dp0.."
call env.cmd

if not exist build\driver mkdir build\driver

echo === Compiling NoWare Ring-0 VT-x/EPT Driver (noware_hv.sys) ===
set "KM_INC=%WDK_INC%\km;%WDK_INC%\shared;%WDK_INC%\km\crt;%SDK_INC%\shared"
set "KM_LIB=%WDK_LIB64%\km\x64"

ml64 /nologo /c /Fo build\driver\vmx_asm.obj driver\vmx_asm.asm || exit /b 1

cl /nologo /kernel /O2 /W3 /WX- /GS- /Zi /D_AMD64_ /DAMD64 /DPOOL_ZERO_DOWN_LEVEL_SUPPORT ^
   /Iinclude /I"%WDK_INC%\km" /I"%WDK_INC%\shared" /I"%WDK_INC%\km\crt" /I"%SDK_INC%\shared" ^
   /c driver\driver.c driver\vmx.c driver\nested_vmx.c driver\ept.c driver\svm.c /Fobuild\driver\ || exit /b 1

link /nologo /DRIVER /SUBSYSTEM:NATIVE /NODEFAULTLIB /ENTRY:DriverEntry /INTEGRITYCHECK /OPT:REF /OPT:ICF ^
   /LIBPATH:"%KM_LIB%" /OUT:build\driver\noware_hv.sys ^
   build\driver\driver.obj build\driver\vmx.obj build\driver\nested_vmx.obj build\driver\ept.obj build\driver\svm.obj build\driver\vmx_asm.obj ^
   ntoskrnl.lib hal.lib || exit /b 1

echo === Test-Signing noware_hv.sys ===
pwsh -NoProfile -Command ^
  "$pfx = 'build\driver\noware_test.pfx'; " ^
  "$cer = 'build\driver\noware_test.cer'; " ^
  "if (-not (Test-Path $pfx)) { " ^
  "  $rsa = [System.Security.Cryptography.RSA]::Create(2048); " ^
  "  $req = [System.Security.Cryptography.X509Certificates.CertificateRequest]::new('CN=NoWareHV Test Cert', $rsa, [System.Security.Cryptography.HashAlgorithmName]::SHA256, [System.Security.Cryptography.RSASignaturePadding]::Pkcs1); " ^
  "  $eku = [System.Security.Cryptography.OidCollection]::new(); " ^
  "  $eku.Add([System.Security.Cryptography.Oid]::new('1.3.6.1.5.5.7.3.3')) | Out-Null; " ^
  "  $req.CertificateExtensions.Add([System.Security.Cryptography.X509Certificates.X509EnhancedKeyUsageExtension]::new($eku, $false)); " ^
  "  $req.CertificateExtensions.Add([System.Security.Cryptography.X509Certificates.X509KeyUsageExtension]::new([System.Security.Cryptography.X509Certificates.X509KeyUsageFlags]::DigitalSignature, $false)); " ^
  "  $cert = $req.CreateSelfSigned([DateTimeOffset]::UtcNow.AddDays(-1), [DateTimeOffset]::UtcNow.AddYears(10)); " ^
  "  [System.IO.File]::WriteAllBytes($pfx, $cert.Export([System.Security.Cryptography.X509Certificates.X509ContentType]::Pfx, 'noware')); " ^
  "  [System.IO.File]::WriteAllBytes($cer, $cert.Export([System.Security.Cryptography.X509Certificates.X509ContentType]::Cert)); " ^
  "  foreach ($sn in @('Root','TrustedPublisher')) { " ^
  "    $st = [System.Security.Cryptography.X509Certificates.X509Store]::new($sn, [System.Security.Cryptography.X509Certificates.StoreLocation]::LocalMachine); " ^
  "    $st.Open([System.Security.Cryptography.X509Certificates.OpenFlags]::ReadWrite); " ^
  "    $st.Add([System.Security.Cryptography.X509Certificates.X509Certificate2]::new($cer)); " ^
  "    $st.Close(); " ^
  "  } " ^
  "  Write-Host ('Created & trusted cert: ' + $cert.Thumbprint); " ^
  "}" || exit /b 1

signtool sign /v /fd SHA256 /ph /f build\driver\noware_test.pfx /p noware build\driver\noware_hv.sys || exit /b 1
signtool verify /pa /v build\driver\noware_hv.sys >nul 2>&1
copy /Y driver\noware_hv.inf build\driver\ >nul
copy /Y driver\install_driver.cmd build\driver\ >nul
copy /Y driver\install_autostart.cmd build\driver\ >nul
copy /Y driver\uninstall_driver.cmd build\driver\ >nul
copy /Y driver\driver_ctl.cmd build\driver\ >nul
copy /Y driver\test_sign_driver.cmd build\driver\ >nul
copy /Y driver\generate_cat.cmd build\driver\ >nul

echo === Build and Test-Sign Succeeded: build\driver\noware_hv.sys (public cert: build\driver\noware_test.cer) ===
