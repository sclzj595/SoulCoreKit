@echo off
call "E:\IDE_FOR_ALL\visual studio 2019 professional\VC\Auxiliary\Build\vcvars64.bat"
if errorlevel 1 exit /b 1
cmake --build "F:\CODE\Qt_forNoVS\KITForSC\build_msvc_ninja" --target %* -j 8
