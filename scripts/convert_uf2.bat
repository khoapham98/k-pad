@echo off
setlocal

REM Convert MCUboot-signed application HEX to UF2
REM Usage:  .\scripts\convert_uf2.bat
REM Output: build\k-pad\zephyr\zephyr.signed.uf2

REM Configuration
set "ROOT=%~dp0.."
set "UF2CONV=%ZEPHYR_BASE%\scripts\build\uf2conv.py"
set "INPUT=%ROOT%\build\k-pad\zephyr\zephyr.signed.hex"
set "OUTPUT=%ROOT%\build\k-pad\zephyr\zephyr.signed.uf2"
set "FAMILY_ID=0xADA52840"

REM Check ZEPHYR_BASE
if not defined ZEPHYR_BASE (
    echo [ERR ] ZEPHYR_BASE is not set
    exit /b 1
)

REM Check if input file exists
if not exist "%INPUT%" (
    echo [ERR ] Signed HEX not found: %INPUT%
    echo [HINT] Run: west build -p always -b xiao_ble --sysbuild
    exit /b 1
)
echo [INFO] Found signed application HEX: %INPUT%

REM Check if UF2 converter exists
if not exist "%UF2CONV%" (
    echo [ERR ] uf2conv.py not found: %UF2CONV%
    exit /b 1
)

REM Remove previous output if it exists
if exist "%OUTPUT%" (
    del "%OUTPUT%"
    if errorlevel 1 (
        echo [ERR ] Cannot remove previous UF2 file
        exit /b 1
    )
)

REM Convert signed HEX to UF2
echo [INFO] Converting signed HEX to UF2...
python "%UF2CONV%" -c -f %FAMILY_ID% -o "%OUTPUT%" "%INPUT%"

REM Check conversion result
if errorlevel 1 (
    echo [ERR ] UF2 conversion failed
    exit /b 1
)
echo [ OK ] UF2 conversion completed

endlocal
exit /b 0
