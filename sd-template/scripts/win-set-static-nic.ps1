param(
    [string]$InterfaceAlias = "",
    [string]$IPv4Address = "",
    [string]$PrefixLength = "24",
    [string]$DefaultGateway = "",
    [string]$DnsServers = "",
    [string]$Apply = "no"
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

Write-Output "=== ScriptKnife Windows Static IPv4 Configuration (Preview-First) ==="

if ([string]::IsNullOrWhiteSpace($InterfaceAlias)) {
    throw "Required parameter 'InterfaceAlias' must not be empty."
}
if ([string]::IsNullOrWhiteSpace($IPv4Address)) {
    throw "Required parameter 'IPv4Address' must not be empty."
}

$parsedIp = $null
if (-not [System.Net.IPAddress]::TryParse($IPv4Address.Trim(), [ref]$parsedIp) -or
    $parsedIp.AddressFamily -ne [System.Net.Sockets.AddressFamily]::InterNetwork) {
    throw "Invalid IPv4 address: '$IPv4Address'"
}
$cleanIp = $parsedIp.IPAddressToString

$prefixInt = 0
if (-not [int]::TryParse($PrefixLength.Trim(), [ref]$prefixInt) -or $prefixInt -lt 1 -or $prefixInt -gt 32) {
    throw "Invalid PrefixLength '$PrefixLength' (expected integer 1..32)."
}

$cleanGw = ""
if (-not [string]::IsNullOrWhiteSpace($DefaultGateway)) {
    $parsedGw = $null
    if (-not [System.Net.IPAddress]::TryParse($DefaultGateway.Trim(), [ref]$parsedGw) -or
        $parsedGw.AddressFamily -ne [System.Net.Sockets.AddressFamily]::InterNetwork) {
        throw "Invalid DefaultGateway IPv4 address: '$DefaultGateway'"
    }
    $cleanGw = $parsedGw.IPAddressToString
}

$cleanDnsList = @()
if (-not [string]::IsNullOrWhiteSpace($DnsServers)) {
    foreach ($token in ($DnsServers -split ",")) {
        $trimmed = $token.Trim()
        if ($trimmed.Length -eq 0) { continue }
        $parsedDns = $null
        if (-not [System.Net.IPAddress]::TryParse($trimmed, [ref]$parsedDns) -or
            $parsedDns.AddressFamily -ne [System.Net.Sockets.AddressFamily]::InterNetwork) {
            throw "Invalid IPv4 DNS server address: '$trimmed'"
        }
        $cleanDnsList += $parsedDns.IPAddressToString
    }
}

$applyMode = $Apply.Trim().ToLowerInvariant()
if ($applyMode -notin @("preview", "no", "yes")) {
    throw "Invalid Apply mode '$Apply' (expected 'preview', 'no', or 'yes')."
}

$adapter = Get-NetAdapter -Name $InterfaceAlias -ErrorAction Stop
$existingIpv4 = @(Get-NetIPAddress -InterfaceAlias $InterfaceAlias -AddressFamily IPv4 -ErrorAction SilentlyContinue)
$existingIpv6 = @(Get-NetIPAddress -InterfaceAlias $InterfaceAlias -AddressFamily IPv6 -ErrorAction SilentlyContinue)
$existingRoutes = @(Get-NetRoute -InterfaceAlias $InterfaceAlias -AddressFamily IPv4 -DestinationPrefix "0.0.0.0/0" -ErrorAction SilentlyContinue)
$existingDnsObj = Get-DnsClientServerAddress -InterfaceAlias $InterfaceAlias -AddressFamily IPv4 -ErrorAction SilentlyContinue
$existingDns = if ($null -ne $existingDnsObj -and $null -ne $existingDnsObj.ServerAddresses) {
    @($existingDnsObj.ServerAddresses)
} else {
    @()
}

$beforeIpStr = if ($existingIpv4.Count -gt 0) {
    ($existingIpv4 | ForEach-Object { "$($_.IPAddress)/$($_.PrefixLength)" }) -join ", "
} else {
    "(none)"
}
$beforeGwStr = if ($existingRoutes.Count -gt 0) {
    ($existingRoutes | ForEach-Object { $_.NextHop }) -join ", "
} else {
    "(none)"
}
$beforeDnsStr = if ($existingDns.Count -gt 0) { $existingDns -join ", " } else { "(DHCP / none)" }

$afterGwStr = if ($cleanGw.Length -gt 0) { $cleanGw } else { "$beforeGwStr (preserved)" }
$afterDnsStr = if ($cleanDnsList.Count -gt 0) { ($cleanDnsList -join ", ") } else { "$beforeDnsStr (preserved)" }

Write-Output ""
Write-Output "--- CHANGE PREVIEW (Target Adapter Only; Unrelated NICs & IPv6 Preserved) ---"
$previewRows = @(
    [PSCustomObject]@{ Setting = "Adapter";         Before = "$($adapter.Name) ($($adapter.Status))"; After = "$($adapter.Name) (IPv6 count=$($existingIpv6.Count) preserved)" },
    [PSCustomObject]@{ Setting = "IPv4 Address";    Before = $beforeIpStr;                            After = "$cleanIp/$prefixInt (Static)" },
    [PSCustomObject]@{ Setting = "Default Gateway"; Before = $beforeGwStr;                            After = $afterGwStr },
    [PSCustomObject]@{ Setting = "IPv4 DNS";        Before = $beforeDnsStr;                           After = $afterDnsStr }
)
$previewRows | Format-Table -AutoSize

if ($applyMode -eq "preview") {
    Write-Output "Preview complete (Apply='preview'). No network settings were modified."
    exit 0
}

if ($applyMode -eq "no") {
    $answer = Read-Host "Apply these IPv4 changes to '$InterfaceAlias'? Type YES to confirm (default: N)"
    if ($answer.Trim().ToUpperInvariant() -ne "YES") {
        Write-Output "Cancelled by operator. No network settings were modified."
        exit 0
    }
}

Write-Output "Applying static IPv4 configuration to '$InterfaceAlias'..."
Set-NetIPInterface -InterfaceAlias $InterfaceAlias -AddressFamily IPv4 -Dhcp Disabled -ErrorAction Stop

foreach ($addr in $existingIpv4) {
    Remove-NetIPAddress -InterfaceAlias $InterfaceAlias -AddressFamily IPv4 -IPAddress $addr.IPAddress -Confirm:$false -ErrorAction Stop
}

if ($cleanGw.Length -gt 0) {
    foreach ($rt in $existingRoutes) {
        Remove-NetRoute -InterfaceAlias $InterfaceAlias -AddressFamily IPv4 -DestinationPrefix "0.0.0.0/0" -NextHop $rt.NextHop -Confirm:$false -ErrorAction SilentlyContinue
    }
    New-NetIPAddress -InterfaceAlias $InterfaceAlias -AddressFamily IPv4 -IPAddress $cleanIp -PrefixLength $prefixInt -DefaultGateway $cleanGw -ErrorAction Stop | Out-Null
} else {
    New-NetIPAddress -InterfaceAlias $InterfaceAlias -AddressFamily IPv4 -IPAddress $cleanIp -PrefixLength $prefixInt -ErrorAction Stop | Out-Null
}

if ($cleanDnsList.Count -gt 0) {
    Set-DnsClientServerAddress -InterfaceAlias $InterfaceAlias -ServerAddresses $cleanDnsList -ErrorAction Stop
}

Write-Output "Completed static IPv4 update on '$InterfaceAlias'. Current IPv4 state:"
Get-NetIPAddress -InterfaceAlias $InterfaceAlias -AddressFamily IPv4 | Select-Object InterfaceAlias, IPAddress, PrefixLength | Format-Table -AutoSize
