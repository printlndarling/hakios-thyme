# Read-only comparison of Windows PnP and the installed Apple USB discovery service.
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$apple = Get-CimInstance Win32_Service -Filter "Name = 'Apple Mobile Device Service'"
$pnp = @(Get-PnpDevice -PresentOnly | Where-Object { $_.InstanceId -match '^USB\\VID_(1209|05AC|18D1|2717)&PID_' })
$apps = @(Get-Process i4Tools -ErrorAction SilentlyContinue)
$connections = @(Get-NetTCPConnection -ErrorAction SilentlyContinue |
    Where-Object { $_.LocalAddress -eq '127.0.0.1' -and ($_.LocalPort -eq 27015 -or $_.RemotePort -eq 27015) })
$listener = $connections | Where-Object { $_.State -eq 'Listen' -and $_.LocalPort -eq 27015 } |
    Select-Object -First 1
$result = [ordered]@{
    TimestampUtc = [DateTime]::UtcNow.ToString('o')
    WindowsUsb = @($pnp | ForEach-Object {
        [ordered]@{
            Name = $_.FriendlyName
            Status = $_.Status
            HardwareId = ($_.InstanceId -split '\\')[1]
            CompatibleIds = @((Get-PnpDeviceProperty -InstanceId $_.InstanceId -KeyName DEVPKEY_Device_CompatibleIds -ErrorAction SilentlyContinue).Data)
            DriverService = (Get-PnpDeviceProperty -InstanceId $_.InstanceId -KeyName DEVPKEY_Device_Service -ErrorAction SilentlyContinue).Data
            DriverInf = (Get-PnpDeviceProperty -InstanceId $_.InstanceId -KeyName DEVPKEY_Device_DriverInfPath -ErrorAction SilentlyContinue).Data
        }
    })
    AppleServiceState = $(if ($apple) { $apple.State } else { $null })
    AppleServiceOwnsSocket = [bool]($apple -and $listener -and $listener.OwningProcess -eq $apple.ProcessId)
    I4ToolsConnectedToAppleService = [bool]($apple -and $listener -and @($connections | Where-Object {
        $_.State -eq 'Established' -and $_.RemotePort -eq 27015 -and $_.OwningProcess -in $apps.Id
    }).Count)
    AppleListDevices = $null
}

if ($result.AppleServiceOwnsSocket) {
    $client = New-Object Net.Sockets.TcpClient
    try {
        if (!$client.ConnectAsync('127.0.0.1', 27015).Wait(3000)) { throw 'Apple discovery socket timed out' }
        $client.ReceiveTimeout = 3000
        $client.SendTimeout = 3000
        $stream = $client.GetStream()
        $body = [Text.Encoding]::UTF8.GetBytes(
            '<?xml version="1.0" encoding="UTF-8"?><plist version="1.0"><dict><key>MessageType</key><string>ListDevices</string><key>ProgName</key><string>HakiOS native discovery probe</string></dict></plist>')
        $writer = New-Object IO.BinaryWriter $stream
        $writer.Write([uint32](16 + $body.Length))
        $writer.Write([uint32]1)
        $writer.Write([uint32]8)
        $writer.Write([uint32]1)
        $writer.Write($body)
        $writer.Flush()

        $reader = New-Object IO.BinaryReader $stream
        $length = $reader.ReadUInt32()
        $version = $reader.ReadUInt32()
        $message = $reader.ReadUInt32()
        $tag = $reader.ReadUInt32()
        if ($length -lt 16 -or $length -gt 65536 -or $version -ne 1 -or $message -ne 8 -or $tag -ne 1) {
            throw 'Unexpected reply header from Apple discovery service'
        }
        $reply = $reader.ReadBytes([int]($length - 16))
        if ($reply.Length -ne $length - 16) { throw 'Incomplete Apple discovery reply' }
        $settings = New-Object Xml.XmlReaderSettings
        $settings.DtdProcessing = [Xml.DtdProcessing]::Ignore
        $xml = New-Object Xml.XmlDocument
        $inputString = New-Object IO.StringReader ([Text.Encoding]::UTF8.GetString($reply))
        $xmlReader = [Xml.XmlReader]::Create($inputString, $settings)
        try { $xml.Load($xmlReader) } finally { $xmlReader.Dispose(); $inputString.Dispose() }
        $dict = $xml.SelectSingleNode('/plist/dict')
        if (!$dict) { throw 'Apple discovery reply has no plist dictionary' }
        $deviceList = $dict.SelectSingleNode("key[text()='DeviceList']/following-sibling::*[1][self::array]")
        $nativeError = $dict.SelectSingleNode("key[text()='Number']/following-sibling::*[1][self::integer]")
        if (!$deviceList -and !$nativeError) { throw 'Apple discovery reply has neither a device list nor a result code' }
        $result.AppleListDevices = [ordered]@{
            DeviceCount = $(if ($deviceList) { $deviceList.SelectNodes('dict').Count } else { 0 })
            ResultCode = $(if ($nativeError) { [int]$nativeError.InnerText } else { $null })
        }
    } catch {
        $result.AppleListDevices = [ordered]@{ ProbeError = $_.Exception.GetBaseException().Message }
    } finally {
        $client.Dispose()
    }
}
[pscustomobject]$result | ConvertTo-Json -Depth 6
