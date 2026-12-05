param(
    [string]$ShareName = "",
    [string]$FolderPath = "",
    [string]$GrantAccount = "Administrators",
    [string]$AccessRight = "Read",
    [string]$Apply = "no"
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

Write-Output "=== ScriptKnife Windows SMB Share Setup (Preview-First) ==="

if ([string]::IsNullOrWhiteSpace($ShareName)) {
    throw "Required parameter 'ShareName' must not be empty."
}
if ($ShareName -notmatch '^[A-Za-z0-9._-]+$') {
    throw "Invalid ShareName '$ShareName' (use alphanumeric, '.', '_', or '-')."
}
if ([string]::IsNullOrWhiteSpace($FolderPath)) {
    throw "Required parameter 'FolderPath' must not be empty."
}

$fullPath = [System.IO.Path]::GetFullPath($FolderPath.Trim())
$rootPath = [System.IO.Path]::GetPathRoot($fullPath)
if ([string]::IsNullOrWhiteSpace($rootPath) -or $fullPath.TrimEnd('\') -eq $rootPath.TrimEnd('\')) {
    throw "Refusing to share drive root '$fullPath'; specify a dedicated folder path."
}

$cleanRight = $AccessRight.Trim()
if ($cleanRight -notin @("Read", "Change", "Full")) {
    throw "Invalid AccessRight '$AccessRight' (expected 'Read', 'Change', or 'Full')."
}

$cleanAccount = if ([string]::IsNullOrWhiteSpace($GrantAccount)) { "Administrators" } else { $GrantAccount.Trim() }

$applyMode = $Apply.Trim().ToLowerInvariant()
if ($applyMode -notin @("preview", "no", "yes")) {
    throw "Invalid Apply mode '$Apply' (expected 'preview', 'no', or 'yes')."
}

$folderExists = Test-Path -LiteralPath $fullPath -PathType Container
$existingShare = Get-SmbShare -Name $ShareName -ErrorAction SilentlyContinue

if ($null -ne $existingShare) {
    $existingTarget = [System.IO.Path]::GetFullPath($existingShare.Path)
    if ($existingTarget.TrimEnd('\') -ne $fullPath.TrimEnd('\')) {
        throw "Conflict: SMB share '$ShareName' already exists pointing to '$($existingShare.Path)' (unrelated shares are never overwritten)."
    }
}

$folderAction = if ($folderExists) { "Keep existing folder (existing NTFS ACLs preserved)" } else { "Create directory '$fullPath'" }
$shareAction = if ($null -ne $existingShare) { "Keep existing share '$ShareName' -> '$fullPath'" } else { "Create new SMB share '$ShareName' -> '$fullPath'" }
$accessAction = "Grant SMB '$cleanRight' access to '$cleanAccount' (existing share grants & NTFS ACLs preserved)"

Write-Output ""
Write-Output "--- CHANGE PREVIEW (Unrelated Shares & Existing NTFS ACLs Preserved) ---"
$previewRows = @(
    [PSCustomObject]@{ Step = "Folder";     PlannedAction = $folderAction },
    [PSCustomObject]@{ Step = "SMB Share";  PlannedAction = $shareAction },
    [PSCustomObject]@{ Step = "SMB Access"; PlannedAction = $accessAction }
)
$previewRows | Format-Table -AutoSize -Wrap

if ($applyMode -eq "preview") {
    Write-Output "Preview complete (Apply='preview'). No folders or SMB shares were modified."
    exit 0
}

if ($applyMode -eq "no") {
    $answer = Read-Host "Apply SMB share setup for '$ShareName' -> '$fullPath'? Type YES to confirm (default: N)"
    if ($answer.Trim().ToUpperInvariant() -ne "YES") {
        Write-Output "Cancelled by operator. No folders or SMB shares were modified."
        exit 0
    }
}

if (-not $folderExists) {
    Write-Output "Creating folder '$fullPath'..."
    New-Item -ItemType Directory -Path $fullPath -Force -ErrorAction Stop | Out-Null
}

if ($null -eq $existingShare) {
    Write-Output "Creating SMB share '$ShareName'..."
    New-SmbShare -Name $ShareName -Path $fullPath -ReadAccess $cleanAccount -ErrorAction Stop | Out-Null
}

if ($cleanRight -ne "Read" -or $null -ne $existingShare) {
    Grant-SmbShareAccess -Name $ShareName -AccountName $cleanAccount -AccessRight $cleanRight -Force -ErrorAction Stop | Out-Null
}

Write-Output "Completed SMB share setup for '$ShareName'. Current share access:"
Get-SmbShareAccess -Name $ShareName | Select-Object Name, AccountName, AccessControlType, AccessRight | Format-Table -AutoSize
