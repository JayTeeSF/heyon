param(
  [Parameter(Mandatory = $true)]
  [string[]]$Path,
  [Parameter(Mandatory = $true)]
  [string]$CertificateThumbprint,
  [Parameter(Mandatory = $true)]
  [string]$TimestampUrl,
  [string]$SignTool = ""
)

$ErrorActionPreference = "Stop"
Set-StrictMode -Version Latest

function Find-HeySignTool {
  param([string]$Requested)

  if ($Requested) {
    if (-not (Test-Path -LiteralPath $Requested)) {
      throw "signtool.exe does not exist: $Requested"
    }
    return (Resolve-Path -LiteralPath $Requested).Path
  }

  $command = Get-Command signtool.exe -ErrorAction SilentlyContinue
  if ($command) { return $command.Source }

  $kits = Join-Path ${env:ProgramFiles(x86)} "Windows Kits\10\bin"
  if (Test-Path -LiteralPath $kits) {
    $candidate = Get-ChildItem -LiteralPath $kits -Directory |
      Sort-Object Name -Descending |
      ForEach-Object { Join-Path $_.FullName "x64\signtool.exe" } |
      Where-Object { Test-Path -LiteralPath $_ } |
      Select-Object -First 1
    if ($candidate) { return $candidate }
  }

  throw "signtool.exe was not found in PATH or the Windows 10 SDK"
}

if ($CertificateThumbprint -notmatch '^[0-9A-Fa-f ]+$') {
  throw "CertificateThumbprint must contain only hexadecimal characters"
}
if (-not [Uri]::IsWellFormedUriString($TimestampUrl, [UriKind]::Absolute)) {
  throw "TimestampUrl must be an absolute URL"
}

$tool = Find-HeySignTool -Requested $SignTool
$thumbprint = $CertificateThumbprint.Replace(" ", "")
foreach ($item in $Path) {
  $resolved = (Resolve-Path -LiteralPath $item).Path
  & $tool sign /sha1 $thumbprint /fd SHA256 /tr $TimestampUrl /td SHA256 $resolved
  if ($LASTEXITCODE -ne 0) {
    throw "Authenticode signing failed for $resolved with exit code $LASTEXITCODE"
  }
  & $tool verify /pa /all $resolved
  if ($LASTEXITCODE -ne 0) {
    throw "Authenticode verification failed for $resolved with exit code $LASTEXITCODE"
  }
  $signature = Get-AuthenticodeSignature -FilePath $resolved
  if ($signature.Status -ne [System.Management.Automation.SignatureStatus]::Valid) {
    throw "Authenticode status is $($signature.Status) for $resolved"
  }
  Write-Output "windows authenticode sign ok path=$resolved status=Valid"
}
