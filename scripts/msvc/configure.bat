@echo off
call "E:\IDE_FOR_ALL\visual studio 2019 professional\VC\Auxiliary\Build\vcvars64.bat"
if errorlevel 1 exit /b 1
cmake -B "F:\CODE\Qt_forNoVS\KITForSC\build_msvc_ninja" -S "F:\CODE\Qt_forNoVS\KITForSC" ^
  -G Ninja ^
  -DCMAKE_MAKE_PROGRAM="F:/Apps/QT/Tools/Ninja/ninja.exe" ^
  -DCMAKE_BUILD_TYPE=Release ^
  -DQT6_DIR="F:/Apps/QT/6.5.3/msvc2019_64/lib/cmake/Qt6" ^
  -DSOUL_ENABLE_BLUETOOTH=ON ^
  -DBUILD_TESTS=ON ^
  -DBUILD_EXAMPLES=ON
