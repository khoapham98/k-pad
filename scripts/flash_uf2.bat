@echo off
setlocal enabledelayedexpansion

REM UF2 Flash Script for boards with UF2 bootloader support
REM Usage: .\scripts\flash_uf2.bat <uf2_file_path>
REM If no parameter provided, defaults to build\k-pad\zephyr\zephyr.signed.uf2

REM Configuration
set "DEFAULT_UF2=build\k-pad\zephyr\zephyr.signed.uf2"
set "TIMEOUT_SEC=15"
set "UF2_DRIVE="

REM Determine UF2 file path
if "%~1"=="" (
    set "UF2_FILE=%DEFAULT_UF2%"
    echo [INFO] No file specified, using default: %DEFAULT_UF2%
) else (
    set "UF2_FILE=%~1"
)

REM Check file exists
if not exist "!UF2_FILE!" (
    echo [ERR ] File not found: !UF2_FILE!
    if "%~1"=="" (
        echo [HINT] Make sure the firmware has been built and converted first
        echo        Run: west build -p always -b xiao_ble --sysbuild
    )
    exit /b 1
)

echo [INFO] Found UF2 file: !UF2_FILE!
for %%A in ("!UF2_FILE!") do echo [INFO] Size: %%~zA bytes

REM Auto-detect UF2 bootloader drive
echo [INFO] Auto-detecting UF2 bootloader drive...
set "WAIT_COUNT=0"

:DETECT_DRIVE
for %%D in (D E F G H I J K L M N O P Q R S T U V W X Y Z) do (
    if exist "%%D:\" (
        REM Check for UF2 bootloader indicators
        if exist "%%D:\INFO_UF2.TXT" (
            set "UF2_DRIVE=%%D:"
            echo [ OK ] Found UF2 bootloader at !UF2_DRIVE!
            goto :COPY_FILE
        )
        if exist "%%D:\INDEX.HTM" (
            REM Additional check for common UF2 bootloader file
            findstr /C:"UF2" "%%D:\INDEX.HTM" >nul 2>&1
            if !errorlevel! equ 0 (
                set "UF2_DRIVE=%%D:"
                echo [ OK ] Found UF2 bootloader at !UF2_DRIVE!
                goto :COPY_FILE
            )
        )
    )
)

REM If not found, wait and retry
set /a "WAIT_COUNT+=1"

if !WAIT_COUNT! gtr %TIMEOUT_SEC% (
    echo [ERR ] Timeout! UF2 bootloader drive not found
    echo [HINT] Make sure board is in UF2 bootloader mode:
    echo        - Double-click RESET button
    echo        - Check if USB cable supports data transfer
    exit /b 1
)

echo [WAIT] Waiting for UF2 bootloader drive... (!WAIT_COUNT!/%TIMEOUT_SEC%s)
timeout /t 1 /nobreak >nul
goto :DETECT_DRIVE

:COPY_FILE
echo [INFO] Flashing to !UF2_DRIVE!...
copy /Y "!UF2_FILE!" "!UF2_DRIVE!\" >nul

if errorlevel 1 (
    echo [ERR ] Copy failed
    exit /b 1
)

echo [ OK ] Flash successful!
echo [INFO] Board will reset automatically

REM Wait for drive to disappear (board reset)
timeout /t 2 /nobreak >nul

if not exist "!UF2_DRIVE!\" (
    echo [ OK ] Board has reset
) else (
    echo [INFO] Board should reset shortly
)

endlocal
exit /b 0
