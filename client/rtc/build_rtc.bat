@echo off
setlocal

rem ==============================================================
rem  Build llfcrtc.dll with clang-cl + libc++
rem
rem  Why not MSVC: webrtc.lib was built by clang-cl with libc++
rem  (symbols look like std::__Cr::basic_string), so MSVC STL objects
rem  can never link against it (LNK2019).
rem
rem  libc++ runtime is already inside webrtc.lib, only headers are needed.
rem  ABI config lives in third_party\libcxx-config (namespace __Cr).
rem ==============================================================

set RTC=%~dp0
set ROOT=%~dp0..\..
set WRT=%ROOT%\third_party\webrtc_pkg\webrtc
set CLANG=%ROOT%\third_party\llvm-toolchain\clang+llvm-23.1.5-x86_64-pc-windows-msvc
set LIBCXX_INC=%ROOT%\third_party\_unpack2\src\llvm-project-23.1.5.src\libcxx\include
set LIBCXX_CFG=%ROOT%\third_party\libcxx-config
set OUT=%RTC%out
if not "%~1"=="" set OUT=%RTC%%~1

if not exist "%OUT%" mkdir "%OUT%"
if not exist "%CLANG%\bin\clang-cl.exe" (
  echo MISSING_CLANG
  exit /b 1
)
if not exist "%LIBCXX_INC%\string" (
  echo MISSING_LIBCXX_INCLUDE
  exit /b 1
)

echo [1/2] compile rtcbridge.cpp
"%CLANG%\bin\clang-cl.exe" /nologo /c /std:c++20 /EHsc /MD /O2 /Ob2 /DNDEBUG /DWEBRTC_WIN /DNOMINMAX /DWIN32_LEAN_AND_MEAN /D_CRT_SECURE_NO_WARNINGS /D_WINSOCK_DEPRECATED_NO_WARNINGS /DLLFC_RTC_BUILD /bigobj /utf-8 /W0 /I"%LIBCXX_CFG%" /I"%LIBCXX_INC%" /I"%WRT%\include" /I"%WRT%\include\third_party\abseil-cpp" /Fo"%OUT%\rtcbridge.obj" "%RTC%rtcbridge.cpp"
if errorlevel 1 goto fail

echo [2/2] link llfcrtc.dll
"%CLANG%\bin\clang-cl.exe" /nologo "%OUT%\rtcbridge.obj" "%WRT%\lib\webrtc.lib" winmm.lib ws2_32.lib secur32.lib crypt32.lib advapi32.lib userenv.lib iphlpapi.lib dmoguids.lib wmcodecdspuuid.lib msdmo.lib strmiids.lib ole32.lib oleaut32.lib shlwapi.lib version.lib bcrypt.lib d3d11.lib dxgi.lib ntdll.lib dwmapi.lib gdi32.lib user32.lib shell32.lib oleacc.lib /link /DLL /NODEFAULTLIB:libc++.lib /NODEFAULTLIB:libc++abi.lib /NODEFAULTLIB:libunwind.lib /OUT:"%OUT%\llfcrtc.dll" /IMPLIB:"%OUT%\llfcrtc.lib" /PDB:"%OUT%\llfcrtc.pdb"
if errorlevel 1 goto fail

echo BUILD_OK
exit /b 0

:fail
echo BUILD_FAILED
exit /b 1
