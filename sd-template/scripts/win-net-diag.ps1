param(
    [string]$InterfaceAlias = ""
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Continue"

Write-Output "=== ScriptKnife Read-Only Windows Network Diagnostics ==="
Write-Output ("Host: " + $env:COMPUTERNAME)
Write-Output ("Timestamp (UTC): " + (Get-Date).ToUniversalTime().ToString("yyyy-MM-ddTHH:mm:ssZ"))
if (-not [string]::IsNullOrWhiteSpace($InterfaceAlias)) {
    Write-Output ("Interface Filter: " + $InterfaceAlias)
}

Write-Output ""
Write-Output "--- Adapter Link Status ---"
if ([string]::IsNullOrWhiteSpace($InterfaceAlias)) {
    Get-NetAdapter | Select-Object Name, Status, LinkSpeed, MacAddress | Format-Table -AutoSize
} else {
    Get-NetAdapter -Name $InterfaceAlias | Select-Object Name, Status, LinkSpeed, MacAddress | Format-Table -AutoSize
}

Write-Output "--- IPv4 / IPv6 Addresses ---"
if ([string]::IsNullOrWhiteSpace($InterfaceAlias)) {
    Get-NetIPAddress | Where-Object { $_.AddressFamily -in @("IPv4", "IPv6") } |
        Select-Object InterfaceAlias, AddressFamily, IPAddress, PrefixLength | Format-Table -AutoSize
} else {
    Get-NetIPAddress -InterfaceAlias $InterfaceAlias | Where-Object { $_.AddressFamily -in @("IPv4", "IPv6") } |
        Select-Object InterfaceAlias, AddressFamily, IPAddress, PrefixLength | Format-Table -AutoSize
}

Write-Output "--- Routes & Default Gateways ---"
if ([string]::IsNullOrWhiteSpace($InterfaceAlias)) {
    Get-NetRoute | Where-Object { $_.DestinationPrefix -in @("0.0.0.0/0", "::/0") -or $_.NextHop -ne "0.0.0.0" } |
        Select-Object InterfaceAlias, DestinationPrefix, NextHop, RouteMetric | Format-Table -AutoSize
} else {
    Get-NetRoute -InterfaceAlias $InterfaceAlias |
        Select-Object InterfaceAlias, DestinationPrefix, NextHop, RouteMetric | Format-Table -AutoSize
}

Write-Output "--- DNS Servers ---"
if ([string]::IsNullOrWhiteSpace($InterfaceAlias)) {
    Get-DnsClientServerAddress | Where-Object { $_.ServerAddresses.Count -gt 0 } |
        Select-Object InterfaceAlias, AddressFamily, @{ Name = "Servers"; Expression = { $_.ServerAddresses -join ", " } } |
        Format-Table -AutoSize
} else {
    Get-DnsClientServerAddress -InterfaceAlias $InterfaceAlias |
        Select-Object InterfaceAlias, AddressFamily, @{ Name = "Servers"; Expression = { $_.ServerAddresses -join ", " } } |
        Format-Table -AutoSize
}
