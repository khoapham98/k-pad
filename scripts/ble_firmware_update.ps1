$ErrorActionPreference = 'Stop'

# Usage: .\scripts\ble_firmware_update.ps1 --addr <BLE_device_address> --fw <firmware_file_path>
# All parameters must be provided.

$scriptArgs = @($args)
$argumentError = $null

if (($scriptArgs.Count -lt 1) -or ($scriptArgs[0] -ine '--addr'))
{
    $argumentError = 'Expected --addr as the first argument'
}
elseif (($scriptArgs.Count -lt 2) -or [string]::IsNullOrEmpty($scriptArgs[1]))
{
    $argumentError = 'BLE device address is required'
}
elseif (($scriptArgs.Count -lt 3) -or ($scriptArgs[2] -ine '--fw'))
{
    $argumentError = 'Expected --fw after the BLE device address'
}
elseif (($scriptArgs.Count -lt 4) -or [string]::IsNullOrEmpty($scriptArgs[3]))
{
    $argumentError = 'Firmware file path is required'
}
elseif ($scriptArgs.Count -gt 4)
{
    $argumentError = 'Too many arguments'
}
elseif ([System.IO.Path]::GetExtension($scriptArgs[3]) -ine '.bin')
{
    $argumentError = 'Firmware file must have a .bin extension'
}

if ($null -ne $argumentError)
{
    Write-Host "[ERR ] $argumentError"
    Write-Host '[HINT] Usage: .\scripts\dfu_update_firmware_ble_v2.ps1 --addr BLE_device_address --fw firmware_file_path'
    exit 1
}

$bleDeviceAddress = $scriptArgs[1]
$firmwareArgument = $scriptArgs[3]
$projectRoot = [System.IO.Path]::GetFullPath((Join-Path -Path $PSScriptRoot -ChildPath '..'))
$firmwareDrive = [System.IO.Path]::GetPathRoot($firmwareArgument)
if ([string]::IsNullOrEmpty($firmwareDrive))
{
    $firmwarePath = [System.IO.Path]::GetFullPath((Join-Path -Path $projectRoot -ChildPath $firmwareArgument))
}
else
{
    $firmwarePath = $firmwareArgument
}

if (-not (Test-Path -LiteralPath $firmwarePath))
{
    Write-Host "[ERR ] Firmware file not found: $firmwarePath"
    exit 1
}

if (Test-Path -LiteralPath $firmwarePath -PathType Container)
{
    Write-Host '[ERR ] Firmware path points to a directory'
    exit 1
}

# K-Pad BLE identifiers
$serviceUuid         = [guid]'8f3a0002-7b2c-4d91-a6e4-123456789abc'
$characteristicUuid  = [guid]'8f3a0003-7b2c-4d91-a6e4-123456789abc'
$device              = $null
$serviceResult       = $null
$service             = $null
$characteristicResult = $null
$characteristic      = $null
$exitCode            = 0
$phase               = 'loading WinRT types'

function Wait-WinRT
{
    param
    (
        [Parameter(Mandatory = $true)]
        [object]$Operation,

        [Parameter(Mandatory = $true)]
        [type]$ResultType
    )

    if ($null -eq $Operation)
    {
        throw 'The WinRT API returned a null asynchronous operation.'
    }

    $asTaskMethod = $script:AsTaskOperationMethod
    if ($null -eq $asTaskMethod)
    {
        throw 'The WinRT IAsyncOperation<T> to Task<T> bridge is unavailable.'
    }

    $task = $asTaskMethod.MakeGenericMethod($ResultType).Invoke(
        $null,
        [object[]]@($Operation)
    )

    if ($null -eq $task)
    {
        throw 'The WinRT operation could not be converted to a Task.'
    }

    return $task.GetAwaiter().GetResult()
}

function Close-WinRTObject
{
    param
    (
        [AllowNull()]
        [object]$Object
    )

    if ($null -eq $Object)
    {
        return
    }

    try
    {
        if ($Object -is [System.IDisposable])
        {
            $Object.Dispose()
        }
        elseif ($null -ne $Object.PSObject.Methods['Close'])
        {
            $Object.Close()
        }
    }
    catch
    {
        Write-Host "[WARN] Failed to release WinRT object: $($_.Exception.Message)"
    }
}

try
{
    if (($PSVersionTable.PSEdition -ne 'Desktop') -or
        ($PSVersionTable.PSVersion.Major -ne 5) -or
        ($PSVersionTable.PSVersion.Minor -ne 1))
    {
        throw 'Run this script in Windows PowerShell 5.1 (Desktop edition).'
    }

    Add-Type -AssemblyName System.Runtime.WindowsRuntime

    [void][Windows.Devices.Bluetooth.BluetoothLEDevice, Windows.Devices.Bluetooth, ContentType=WindowsRuntime]
    [void][Windows.Devices.Bluetooth.BluetoothCacheMode, Windows.Devices.Bluetooth, ContentType=WindowsRuntime]
    [void][Windows.Devices.Bluetooth.BluetoothConnectionStatus, Windows.Devices.Bluetooth, ContentType=WindowsRuntime]
    [void][Windows.Storage.Streams.IBuffer, Windows.Storage.Streams, ContentType=WindowsRuntime]
    [void][Windows.Devices.Bluetooth.GenericAttributeProfile.GattDeviceServicesResult, Windows.Devices.Bluetooth, ContentType=WindowsRuntime]
    [void][Windows.Devices.Bluetooth.GenericAttributeProfile.GattCharacteristicsResult, Windows.Devices.Bluetooth, ContentType=WindowsRuntime]
    [void][Windows.Devices.Bluetooth.GenericAttributeProfile.GattCharacteristicProperties, Windows.Devices.Bluetooth, ContentType=WindowsRuntime]
    [void][Windows.Devices.Bluetooth.GenericAttributeProfile.GattCommunicationStatus, Windows.Devices.Bluetooth, ContentType=WindowsRuntime]
    [void][Windows.Devices.Bluetooth.GenericAttributeProfile.GattWriteOption, Windows.Devices.Bluetooth, ContentType=WindowsRuntime]
    [void][Windows.Devices.Bluetooth.GenericAttributeProfile.GattWriteResult, Windows.Devices.Bluetooth, ContentType=WindowsRuntime]

    # Windows PowerShell 5.1 cannot call this generic extension method directly.
    $script:AsTaskOperationMethod = $null
    foreach ($method in [System.WindowsRuntimeSystemExtensions].GetMethods())
    {
        if (($method.Name -ne 'AsTask') -or (-not $method.IsGenericMethodDefinition))
        {
            continue
        }

        $parameters = $method.GetParameters()
        if ($parameters.Count -ne 1)
        {
            continue
        }

        if ($parameters[0].ParameterType.Name -eq 'IAsyncOperation`1')
        {
            $script:AsTaskOperationMethod = $method
            break
        }
    }

    if ($null -eq $script:AsTaskOperationMethod)
    {
        throw 'Could not find AsTask<T>(IAsyncOperation<T>) in this WinRT runtime.'
    }

    $phase = 'getting the K-Pad device object'
    Write-Host '[INFO] Getting K-Pad device...'
    $deviceAddressHex = $bleDeviceAddress -replace '[:-]', ''
    $deviceAddress = [System.Convert]::ToUInt64($deviceAddressHex, 16)
    $operation = [Windows.Devices.Bluetooth.BluetoothLEDevice]::FromBluetoothAddressAsync($deviceAddress)
    $device = Wait-WinRT $operation ([Windows.Devices.Bluetooth.BluetoothLEDevice])

    if ($null -eq $device)
    {
        throw 'WinRT did not find the K-Pad device. It may not be paired or present in the Windows Bluetooth cache.'
    }

    $connectionStatusBefore = $device.ConnectionStatus.ToString()
    Write-Host "[INFO] WinRT connection status: $connectionStatusBefore"

    if ($connectionStatusBefore -ne 'Connected')
    {
        throw 'WinRT reports the device as disconnected. Refusing GATT discovery and write because those operations can initiate a connection.'
    }

    Write-Host '[INFO] Checking K-Pad DFU endpoint...'
    $connectionStatusBeforeDiscovery = $device.ConnectionStatus.ToString()
    if ($connectionStatusBeforeDiscovery -ne 'Connected')
    {
        throw 'The device disconnected before GATT discovery. Refusing to start GATT operations.'
    }

    $phase = 'looking up the DFU service'
    $operation = $device.GetGattServicesForUuidAsync(
        $serviceUuid,
        [Windows.Devices.Bluetooth.BluetoothCacheMode]::Uncached
    )
    $serviceResult = Wait-WinRT $operation (
        [Windows.Devices.Bluetooth.GenericAttributeProfile.GattDeviceServicesResult]
    )

    if ($serviceResult.Status -ne [Windows.Devices.Bluetooth.GenericAttributeProfile.GattCommunicationStatus]::Success)
    {
        throw "DFU service lookup failed with status $($serviceResult.Status)."
    }

    if ($serviceResult.Services.Count -eq 0)
    {
        throw 'The DFU service was not found on the K-Pad.'
    }

    $service = $serviceResult.Services[0]
    Write-Host "[ OK ] DFU service found: $($service.Uuid)"

    $phase = 'looking up the DFU characteristic'
    $operation = $service.GetCharacteristicsForUuidAsync(
        $characteristicUuid,
        [Windows.Devices.Bluetooth.BluetoothCacheMode]::Uncached
    )
    $characteristicResult = Wait-WinRT $operation (
        [Windows.Devices.Bluetooth.GenericAttributeProfile.GattCharacteristicsResult]
    )

    if ($characteristicResult.Status -ne [Windows.Devices.Bluetooth.GenericAttributeProfile.GattCommunicationStatus]::Success)
    {
        throw "DFU characteristic lookup failed with status $($characteristicResult.Status)."
    }

    $characteristicCount = $characteristicResult.Characteristics.Count

    if ($characteristicCount -eq 0)
    {
        throw "The K-Pad service has no characteristic matching UUID $characteristicUuid."
    }

    $characteristic = $characteristicResult.Characteristics[0]
    Write-Host "[ OK ] DFU characteristic found: $($characteristic.Uuid)"

    $connectionStatusBeforeWrite = $device.ConnectionStatus.ToString()
    if ($connectionStatusBeforeWrite -ne 'Connected')
    {
        throw 'WinRT reports the device as disconnected before the write. Refusing to start a GATT operation.'
    }

    $writeProperty = [Windows.Devices.Bluetooth.GenericAttributeProfile.GattCharacteristicProperties]::Write
    if (($characteristic.CharacteristicProperties -band $writeProperty) -eq 0)
    {
        throw 'The DFU characteristic does not advertise the GATT Write property.'
    }

    $phase = 'building the one-byte DFU request'
    [byte[]]$requestBytes = @([byte]0x01)
    $buffer = [System.Runtime.InteropServices.WindowsRuntime.WindowsRuntimeBufferExtensions]::AsBuffer(
        $requestBytes
    )

    if (($null -eq $buffer) -or ($buffer.Length -ne 1))
    {
        throw 'Failed to create a one-byte WinRT IBuffer for the DFU request.'
    }

    if (-not ($buffer -is [Windows.Storage.Streams.IBuffer]))
    {
        throw 'The request payload does not implement Windows.Storage.Streams.IBuffer.'
    }

    $connectionStatusBeforeWrite = $device.ConnectionStatus.ToString()
    if ($connectionStatusBeforeWrite -ne 'Connected')
    {
        throw 'WinRT reports the device as disconnected before the write. Refusing to start a GATT operation.'
    }

    $phase = 'writing byte 0x01 to the DFU characteristic'
    Write-Host '[INFO] Sending DFU request...'
    $operation = $characteristic.WriteValueWithResultAsync(
        $buffer,
        [Windows.Devices.Bluetooth.GenericAttributeProfile.GattWriteOption]::WriteWithResponse
    )
    $writeResult = Wait-WinRT $operation (
        [Windows.Devices.Bluetooth.GenericAttributeProfile.GattWriteResult]
    )

    if ($writeResult.Status -ne [Windows.Devices.Bluetooth.GenericAttributeProfile.GattCommunicationStatus]::Success)
    {
        $protocolError = $writeResult.ProtocolError
        throw "GATT Write failed: status=$($writeResult.Status), protocolError=$protocolError."
    }

    $connectionStatusAfter = $device.ConnectionStatus.ToString()
    if ($connectionStatusAfter -ne 'Connected')
    {
        throw 'The GATT Write reported Success, but WinRT now reports the device as disconnected.'
    }

    Write-Host '[ OK ] DFU request sent'
}
catch
{
    $exitCode = 1
    Write-Host "[ERR ] ${phase}: $($_.Exception.Message)"
}
finally
{
    if (($null -ne $serviceResult) -and ($null -ne $serviceResult.Services))
    {
        foreach ($serviceToClose in $serviceResult.Services)
        {
            Close-WinRTObject $serviceToClose
        }
    }

    Close-WinRTObject $device

    $characteristic = $null
    $characteristicResult = $null
    $service = $null
    $serviceResult = $null
    $device = $null

    # Garbage collection is a safety net; Dispose/Close performs the actual release.
    [System.GC]::Collect()
    [System.GC]::WaitForPendingFinalizers()
}

if ($exitCode -ne 0)
{
    exit $exitCode
}

Write-Host '[INFO] Uploading firmware...'
$errorActionPreferenceBeforeUpload = $ErrorActionPreference
$ErrorActionPreference = 'Continue'
& smpmgr --ble $bleDeviceAddress --timeout 10 image upload $firmwarePath
$uploadExitCode = $LASTEXITCODE
$ErrorActionPreference = $errorActionPreferenceBeforeUpload
if ($uploadExitCode -ne 0)
{
    Write-Host '[ERR ] Firmware upload failed'
    exit 1
}

Write-Host '[ OK ] Firmware upload completed'
exit 0
