@echo off
set "MSVC_ROOT=C:\BuildTools\VC\Tools\MSVC\14.52.37025"
set "KIT_ROOT=C:\BuildTools\WindowsKits"
set "SDK_INC=%KIT_ROOT%\microsoft.windows.sdk.cpp\c\Include\10.0.28000.0"
set "SDK_LIB64=%KIT_ROOT%\microsoft.windows.sdk.cpp.x64\c"
set "SDK_LIB86=%KIT_ROOT%\microsoft.windows.sdk.cpp.x86\c"
set "WDK_INC=%KIT_ROOT%\microsoft.windows.wdk.x64\c\Include\10.0.28000.0"
set "WDK_LIB64=%KIT_ROOT%\microsoft.windows.wdk.x64\c\Lib\10.0.28000.0"
set "KIT_BIN=%KIT_ROOT%\microsoft.windows.sdk.buildtools\bin\10.0.28000.0\x64"

set "INCLUDE=%MSVC_ROOT%\include;%SDK_INC%\ucrt;%SDK_INC%\um;%SDK_INC%\shared;%SDK_INC%\winrt"
set "LIB=%MSVC_ROOT%\lib\x64;%SDK_LIB64%\ucrt\x64;%SDK_LIB64%\um\x64"
set "PATH=%MSVC_ROOT%\bin\Hostx64\x64;%KIT_BIN%;%PATH%"
