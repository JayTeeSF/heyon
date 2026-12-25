#Requires -Version 5.1
<#
.SYNOPSIS
  Heyon Programming Language one-line installer for native Windows (PowerShell 5.1+ / 7+).
.DESCRIPTION
  Downloads heyon-<Version>-windows-x64.zip and SHA256SUMS (or reads from -FromDir),
  verifies SHA-256 before extraction, installs atomically under %LOCALAPPDATA%\Heyon,
  links native `hey.exe` as an NTFS hardlink to `heyon.exe` (falling back to copying
  the native binary on non-NTFS filesystems; zero .cmd/.bat wrapper scripts),
  updates User PATH idempotently, and runs `heyon.exe doctor`.
  Zero WSL, zero MSYS2, zero MSVC/Visual Studio required.
.EXAMPLE
  irm https://heyon.dev/install.ps1 | iex
.EXAMPLE
  .\install.ps1 -Version 0.1.14 -Prefix "$env:LOCALAPPDATA\Heyon" -Targets "linux-x64,darwin-arm64"
#>
[CmdletBinding()]
param(
  [string]$Version = "0.1.14",
  [string]$Prefix = "",
  [string]$FromDir = "",
  [string]$BaseUrl = "https://dl.heyon.dev",
  [string]$FallbackBaseUrl = "https://github.com/JayTeeSF/heyon-releases/releases/download",
  [string]$TrustRoot = "",
  [string]$Rotation = "",
  [switch]$AllowUnsigned,
  [string]$Targets = "",
  [switch]$RuntimeOnly,
  [switch]$NoAlias,
  [switch]$NoModifyPath
)

$ErrorActionPreference = "Stop"

function Write-HeyonLog {
  param([string]$Message)
  Write-Host "heyon-install: $Message"
}

function Invoke-HeyonDownload {
  param(
    [string]$Url,
    [string]$OutFile
  )
  try {
    Invoke-WebRequest -Uri $Url -OutFile $OutFile -UseBasicParsing
  } catch {
    if ($Url.StartsWith("$BaseUrl/") -and (-not [string]::IsNullOrWhiteSpace($FallbackBaseUrl)) -and ($FallbackBaseUrl -ne $BaseUrl)) {
      $fbUrl = $FallbackBaseUrl + $Url.Substring($BaseUrl.Length)
      Write-HeyonLog "primary download failed; trying mirror $fbUrl"
      Invoke-WebRequest -Uri $fbUrl -OutFile $OutFile -UseBasicParsing
    } else {
      throw
    }
  }
}

function Fail-HeyonInstall {
  param([string]$Message)
  Write-Error "heyon-install: error: $Message"
  exit 1
}

function Get-ExpectedSha256 {
  param(
    [string]$SumsPath,
    [string]$ArtifactName
  )
  foreach ($rawLine in (Get-Content -Path $SumsPath -Encoding UTF8)) {
    $line = $rawLine.Trim()
    if ($line.Length -lt 66) { continue }
    $parts = $line -split '\s+', 2
    if ($parts.Count -lt 2) { continue }
    $hash = $parts[0].Trim().ToLowerInvariant()
    $name = $parts[1].Trim().TrimStart('*')
    if ($name.StartsWith('./')) { $name = $name.Substring(2) }
    if ($name -ceq $ArtifactName) {
      return $hash
    }
  }
  return ""
}

function Find-OpenSsl35 {
  param([string]$RequiredAlgo = "ML-DSA-65")
  $candidates = @()
  if (-not [string]::IsNullOrWhiteSpace($env:HEY_OPENSSL_BIN)) {
    $candidates += $env:HEY_OPENSSL_BIN
  }
  $candidates += @(
    "C:\Program Files\OpenSSL-Win64\bin\openssl.exe",
    "C:\Program Files\OpenSSL\bin\openssl.exe"
  )
  $pathCmd = Get-Command -Name "openssl" -ErrorAction SilentlyContinue | Select-Object -First 1
  if ($null -ne $pathCmd -and (-not [string]::IsNullOrWhiteSpace($pathCmd.Source))) {
    $candidates += $pathCmd.Source
  }
  foreach ($cand in $candidates) {
    if ([string]::IsNullOrWhiteSpace($cand) -or (-not (Test-Path -Path $cand -PathType Leaf))) { continue }
    try {
      $verOut = (& $cand version 2>$null) -join "`n"
      if ($verOut -cmatch '^OpenSSL (\d+)\.(\d+)\.') {
        $maj = [int]$Matches[1]
        $min = [int]$Matches[2]
        if (($maj -gt 3) -or (($maj -eq 3) -and ($min -ge 5))) {
          $algos = (& $cand list -signature-algorithms 2>$null) -join "`n"
          if ($algos.Contains($RequiredAlgo)) {
            return $cand
          }
        }
      }
    } catch {
      continue
    }
  }
  Fail-HeyonInstall "ML-DSA-65 verification requires OpenSSL >= 3.5.0 with $RequiredAlgo support (set HEY_OPENSSL_BIN)"
}

function Test-UtcIso8601 {
  param([string]$Value)
  if ([string]::IsNullOrWhiteSpace($Value)) { return $false }
  if ($Value -cnotmatch '^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}Z$') { return $false }
  try {
    $parsed = [DateTimeOffset]::ParseExact($Value, "yyyy-MM-ddTHH:mm:ssZ", [System.Globalization.CultureInfo]::InvariantCulture)
    return ($parsed.ToUniversalTime().ToString("yyyy-MM-ddTHH:mm:ssZ") -ceq $Value)
  } catch {
    return $false
  }
}

function Test-UtcFutureSkewExceeded {
  param(
    [string]$IssuedIso,
    [string]$NowIso,
    [int]$MaxSkewSeconds = 300
  )
  $issuedDt = [DateTimeOffset]::ParseExact($IssuedIso, "yyyy-MM-ddTHH:mm:ssZ", [System.Globalization.CultureInfo]::InvariantCulture)
  $nowDt = [DateTimeOffset]::ParseExact($NowIso, "yyyy-MM-ddTHH:mm:ssZ", [System.Globalization.CultureInfo]::InvariantCulture)
  return ($issuedDt -gt $nowDt.AddSeconds($MaxSkewSeconds))
}

function Assert-PqNoLineCtrl {
  param(
    [string]$Value,
    [string]$FieldName
  )
  if ($null -eq $Value) { return }
  if (($Value.IndexOf([char]0) -ge 0) -or ($Value.IndexOf("`n") -ge 0) -or ($Value.IndexOf("`r") -ge 0)) {
    Fail-HeyonInstall "PQ verification failed: forbidden control character (CR/LF/NUL) in $FieldName"
  }
}

function Assert-PqCsvArray {
  param(
    $Items,
    [string]$FieldName
  )
  if ($null -eq $Items) { return @() }
  if (($Items -is [string]) -or (-not ($Items -is [System.Collections.IEnumerable]))) {
    Fail-HeyonInstall "PQ verification failed: $FieldName must be an array of strings"
  }
  $out = @()
  foreach ($item in @($Items)) {
    if ($item -isnot [string]) {
      Fail-HeyonInstall "PQ verification failed: non-string element in $FieldName"
    }
    Assert-PqNoLineCtrl -Value $item -FieldName $FieldName
    if ($item.IndexOf(',') -ge 0) {
      Fail-HeyonInstall "PQ verification failed: forbidden comma in $FieldName element"
    }
    $out += $item
  }
  return $out
}

function Read-PqJsonStrict {
  param(
    [string]$Path,
    [string]$Label
  )
  $rawText = Get-Content -Path $Path -Raw -Encoding UTF8
  if ([string]::IsNullOrEmpty($rawText)) {
    Fail-HeyonInstall "PQ verification failed: empty JSON in $Label"
  }
  if ($rawText.IndexOf([char]0) -ge 0) {
    Fail-HeyonInstall "PQ verification failed: forbidden NUL byte in $Label"
  }
  try {
    return ($rawText | ConvertFrom-Json)
  } catch {
    Fail-HeyonInstall "PQ verification failed: invalid JSON in $Label"
  }
}

function Write-Utf8Lf {
  param([string]$Path, [string]$Text)
  $normalized = $Text.Replace("`r`n", "`n")
  $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
  [System.IO.File]::WriteAllBytes($Path, $utf8NoBom.GetBytes($normalized))
}

function Invoke-OpenSslPqVerify {
  param(
    [string]$OpenSslBin,
    [string]$PubPemPath,
    [string]$ExpectedAlgo,
    [string]$MsgPath,
    [string]$SigB64,
    [string]$WorkDir
  )
  $keyText = (& $OpenSslBin pkey -pubin -in $PubPemPath -text -noout 2>$null) -join "`n"
  if (-not $keyText.StartsWith("$ExpectedAlgo ", [System.StringComparison]::Ordinal)) {
    Fail-HeyonInstall "PQ verification failed: public key algorithm mismatch (expected $ExpectedAlgo)"
  }
  $sigBinPath = Join-Path $WorkDir "sig.bin"
  try {
    $rawSig = [Convert]::FromBase64String($SigB64)
  } catch {
    Fail-HeyonInstall "PQ verification failed: malformed base64 signature"
  }
  if ($rawSig.Length -eq 0) {
    Fail-HeyonInstall "PQ verification failed: empty decoded signature"
  }
  [System.IO.File]::WriteAllBytes($sigBinPath, $rawSig)
  & $OpenSslBin pkeyutl -verify -pubin -inkey $PubPemPath -sigfile $sigBinPath -in $MsgPath -rawin *> $null
  if ($LASTEXITCODE -ne 0) {
    Fail-HeyonInstall "PQ verification failed: $ExpectedAlgo signature invalid"
  }
}

function Verify-SumsPqSignature {
  param(
    [string]$SumsPath,
    [string]$SumsSigPath,
    [string]$TrustRootPath,
    [string]$RotationPath,
    [string]$ExpectedVersion,
    [string]$WorkDir
  )
  if ((-not (Test-Path -Path $SumsSigPath -PathType Leaf)) -or ((Get-Item -Path $SumsSigPath).Length -eq 0)) {
    Fail-HeyonInstall "unsigned-downgrade refused: SHA256SUMS.sig is missing or empty"
  }
  if (-not (Test-Path -Path $TrustRootPath -PathType Leaf)) {
    Fail-HeyonInstall "trust root not found: $TrustRootPath"
  }
  $nowIso = if (-not [string]::IsNullOrWhiteSpace($env:HEYON_PQ_NOW)) { $env:HEYON_PQ_NOW } else { [DateTime]::UtcNow.ToString("yyyy-MM-ddTHH:mm:ssZ") }
  if (-not (Test-UtcIso8601 -Value $nowIso)) {
    Fail-HeyonInstall "invalid UTC timestamp for HEYON_PQ_NOW: $nowIso"
  }
  $envDoc = Read-PqJsonStrict -Path $SumsSigPath -Label "SHA256SUMS.sig"
  $rootDoc = Read-PqJsonStrict -Path $TrustRootPath -Label "trust-root"
  Assert-PqNoLineCtrl -Value ([string]$envDoc.subject) -FieldName "subject"
  Assert-PqNoLineCtrl -Value ([string]$envDoc.key_id) -FieldName "key_id"
  Assert-PqNoLineCtrl -Value ([string]$envDoc.target_file) -FieldName "target_file"
  $envRelVer = if ($null -ne $envDoc.release_version) { [string]$envDoc.release_version } else { "" }
  Assert-PqNoLineCtrl -Value $envRelVer -FieldName "release_version"
  if ($envDoc.schema -cne "heyon-sig-v1") { Fail-HeyonInstall "PQ verification failed: unsupported envelope schema" }
  if ($envDoc.algorithm -cne "ML-DSA-65") { Fail-HeyonInstall "PQ verification failed: expected ML-DSA-65 algorithm" }
  if ($envDoc.subject -cne "heyon-sha256sums") { Fail-HeyonInstall "PQ wrong-identity refused: expected subject heyon-sha256sums" }
  if ($envDoc.target_file -cne "SHA256SUMS") { Fail-HeyonInstall "PQ wrong-identity refused: expected target_file SHA256SUMS" }
  if ([string]::IsNullOrWhiteSpace($envDoc.key_id)) { Fail-HeyonInstall "PQ verification failed: missing key_id" }
  if (($null -eq $envDoc.monotonic_version) -or ([int64]$envDoc.monotonic_version -lt 1)) { Fail-HeyonInstall "PQ verification failed: invalid monotonic_version" }
  if ([string]::IsNullOrWhiteSpace($envDoc.signature_b64)) { Fail-HeyonInstall "PQ verification failed: missing signature_b64" }
  if ((-not [string]::IsNullOrWhiteSpace($ExpectedVersion)) -and ($envRelVer -cne $ExpectedVersion)) {
    Fail-HeyonInstall "PQ wrong-identity refused: release_version mismatch (expected $ExpectedVersion, got $envRelVer)"
  }
  if ((-not (Test-UtcIso8601 -Value $envDoc.issued_at)) -or (-not (Test-UtcIso8601 -Value $envDoc.expires_at))) {
    Fail-HeyonInstall "PQ verification failed: invalid issued_at or expires_at"
  }
  if ([string]::CompareOrdinal($envDoc.expires_at, $envDoc.issued_at) -le 0) {
    Fail-HeyonInstall "PQ verification failed: expires_at must be after issued_at"
  }
  if (Test-UtcFutureSkewExceeded -IssuedIso $envDoc.issued_at -NowIso $nowIso -MaxSkewSeconds 300) {
    Fail-HeyonInstall "PQ signature not yet valid: issued_at $($envDoc.issued_at) is in the future (now=$nowIso)"
  }
  if ([string]::CompareOrdinal($nowIso, $envDoc.expires_at) -gt 0) {
    Fail-HeyonInstall "PQ signature expired at $($envDoc.expires_at) (now=$nowIso)"
  }
  $actualSumsSha = (Get-FileHash -Path $SumsPath -Algorithm SHA256).Hash.ToLowerInvariant()
  if (([string]$envDoc.payload_sha256).ToLowerInvariant() -cne $actualSumsSha) {
    Fail-HeyonInstall "PQ tamper refused: SHA256SUMS digest mismatch"
  }
  if ($rootDoc.schema -cne "heyon-trust-root-v1") { Fail-HeyonInstall "PQ verification failed: unsupported trust root schema" }
  $revoked = @(Assert-PqCsvArray -Items $rootDoc.revoked_key_ids -FieldName "revoked_key_ids")
  $openSsl = Find-OpenSsl35 -RequiredAlgo "ML-DSA-65"
  $signingPubPem = ""
  if (-not [string]::IsNullOrWhiteSpace($RotationPath)) {
    if (-not (Test-Path -Path $RotationPath -PathType Leaf)) { Fail-HeyonInstall "PQ verification failed: rotation file not found: $RotationPath" }
    $rotDoc = Read-PqJsonStrict -Path $RotationPath -Label "key-rotation"
    Assert-PqNoLineCtrl -Value ([string]$rootDoc.root_key_id) -FieldName "root_key_id"
    Assert-PqNoLineCtrl -Value ([string]$rotDoc.root_key_id) -FieldName "root_key_id"
    Assert-PqNoLineCtrl -Value ([string]$rotDoc.delegated_key_id) -FieldName "delegated_key_id"
    if (($rootDoc.root_algorithm -cne "SLH-DSA-SHA2-128s") -or [string]::IsNullOrWhiteSpace($rootDoc.root_public_key_pem) -or [string]::IsNullOrWhiteSpace($rootDoc.root_key_id)) {
      Fail-HeyonInstall "PQ verification failed: trust root lacks offline SLH-DSA-SHA2-128s root"
    }
    if (($rotDoc.schema -cne "heyon-key-rotation-v1") -or ($rotDoc.root_algorithm -cne "SLH-DSA-SHA2-128s") -or ($rotDoc.root_key_id -cne $rootDoc.root_key_id) -or ($rotDoc.delegated_algorithm -cne "ML-DSA-65") -or [string]::IsNullOrWhiteSpace($rotDoc.delegated_key_id) -or [string]::IsNullOrWhiteSpace($rotDoc.delegated_public_key_pem)) {
      Fail-HeyonInstall "PQ verification failed: invalid rotation certificate metadata"
    }
    if ((-not (Test-UtcIso8601 -Value $rotDoc.issued_at)) -or (-not (Test-UtcIso8601 -Value $rotDoc.expires_at)) -or ([string]::CompareOrdinal($rotDoc.expires_at, $rotDoc.issued_at) -le 0)) {
      Fail-HeyonInstall "PQ verification failed: invalid rotation validity window"
    }
    if (Test-UtcFutureSkewExceeded -IssuedIso $rotDoc.issued_at -NowIso $nowIso -MaxSkewSeconds 300) {
      Fail-HeyonInstall "PQ key rotation certificate not yet valid: issued_at $($rotDoc.issued_at) is in the future (now=$nowIso)"
    }
    if ([string]::CompareOrdinal($nowIso, $rotDoc.expires_at) -gt 0) {
      Fail-HeyonInstall "PQ key rotation certificate expired at $($rotDoc.expires_at)"
    }
    $rotRolesArr = @(Assert-PqCsvArray -Items $rotDoc.delegated_roles -FieldName "delegated_roles")
    $rotRevokedArr = @(Assert-PqCsvArray -Items $rotDoc.revoked_key_ids -FieldName "revoked_key_ids")
    $rootPubPath = Join-Path $WorkDir "root.pub.pem"
    $delPubPath = Join-Path $WorkDir "del.pub.pem"
    $rotMsgPath = Join-Path $WorkDir "rot.msg"
    Write-Utf8Lf -Path $rootPubPath -Text ([string]$rootDoc.root_public_key_pem)
    Write-Utf8Lf -Path $delPubPath -Text ([string]$rotDoc.delegated_public_key_pem)
    $delPubSha = (Get-FileHash -Path $delPubPath -Algorithm SHA256).Hash.ToLowerInvariant()
    $rotRoles = $rotRolesArr -join ","
    $rotRevoked = $rotRevokedArr -join ","
    $rotMsg = "HEYON-PQ-KEY-ROTATION-V1`n$($rotDoc.root_key_id)`n$($rotDoc.delegated_key_id)`n$($rotDoc.delegated_algorithm)`n$delPubSha`n$rotRoles`n$rotRevoked`n$($rotDoc.issued_at)`n$($rotDoc.expires_at)`n"
    Write-Utf8Lf -Path $rotMsgPath -Text $rotMsg
    $slhOpenSsl = Find-OpenSsl35 -RequiredAlgo "SLH-DSA-SHA2-128s"
    Invoke-OpenSslPqVerify -OpenSslBin $slhOpenSsl -PubPemPath $rootPubPath -ExpectedAlgo "SLH-DSA-SHA2-128s" -MsgPath $rotMsgPath -SigB64 ([string]$rotDoc.signature_b64) -WorkDir $WorkDir
    $revoked += $rotRevokedArr
    if ($envDoc.key_id -ceq $rotDoc.delegated_key_id) {
      if ($rotRolesArr -cnotcontains "release") { Fail-HeyonInstall "PQ wrong-identity refused: rotated key lacks release role" }
      $signingPubPem = [string]$rotDoc.delegated_public_key_pem
    }
  }
  if ($revoked -ccontains $envDoc.key_id) { Fail-HeyonInstall "PQ key revoked: $($envDoc.key_id)" }
  if ([string]::IsNullOrWhiteSpace($signingPubPem)) {
    Assert-PqNoLineCtrl -Value ([string]$rootDoc.key_id) -FieldName "key_id"
    if (($rootDoc.key_id -cne $envDoc.key_id) -or ($rootDoc.algorithm -cne "ML-DSA-65")) {
      Fail-HeyonInstall "PQ wrong-identity refused: untrusted key_id $($envDoc.key_id)"
    }
    $pinRoles = @(Assert-PqCsvArray -Items $rootDoc.roles -FieldName "roles")
    if ($pinRoles -cnotcontains "release") { Fail-HeyonInstall "PQ wrong-identity refused: pinned key lacks release role" }
    $pinNb = if ($null -ne $rootDoc.not_before) { [string]$rootDoc.not_before } else { "" }
    $pinNa = if ($null -ne $rootDoc.not_after) { [string]$rootDoc.not_after } else { "" }
    if (-not [string]::IsNullOrWhiteSpace($pinNb)) {
      if (-not (Test-UtcIso8601 -Value $pinNb)) { Fail-HeyonInstall "PQ trust root has invalid not_before" }
      if ([string]::CompareOrdinal($nowIso, $pinNb) -lt 0) {
        Fail-HeyonInstall "PQ trust root key not yet valid (not_before=$pinNb, now=$nowIso)"
      }
    }
    if (-not [string]::IsNullOrWhiteSpace($pinNa)) {
      if (-not (Test-UtcIso8601 -Value $pinNa)) { Fail-HeyonInstall "PQ trust root has invalid not_after" }
      if ([string]::CompareOrdinal($nowIso, $pinNa) -gt 0) {
        Fail-HeyonInstall "PQ trust root key expired (not_after=$pinNa, now=$nowIso)"
      }
    }
    if ((-not [string]::IsNullOrWhiteSpace($pinNb)) -and (-not [string]::IsNullOrWhiteSpace($pinNa))) {
      if ([string]::CompareOrdinal($pinNa, $pinNb) -le 0) {
        Fail-HeyonInstall "PQ trust root has invalid validity window (not_after must be after not_before)"
      }
    }
    $signingPubPem = [string]$rootDoc.public_key_pem
  }
  $pubPath = Join-Path $WorkDir "signing.pub.pem"
  $msgPath = Join-Path $WorkDir "env.msg"
  Write-Utf8Lf -Path $pubPath -Text $signingPubPem
  $canonical = "HEYON-PQ-SIG-V1`n$($envDoc.subject)`n$($envDoc.key_id)`n$($envDoc.target_file)`n$actualSumsSha`n$($envDoc.monotonic_version)`n$($envDoc.issued_at)`n$($envDoc.expires_at)`n$envRelVer`n"
  Write-Utf8Lf -Path $msgPath -Text $canonical
  Invoke-OpenSslPqVerify -OpenSslBin $openSsl -PubPemPath $pubPath -ExpectedAlgo "ML-DSA-65" -MsgPath $msgPath -SigB64 ([string]$envDoc.signature_b64) -WorkDir $WorkDir
  Write-HeyonLog "verified ML-DSA-65 signature on SHA256SUMS (key_id=$($envDoc.key_id), v$($envDoc.monotonic_version))"
}

function New-NativeBinaryAlias {
  param(
    [string]$TargetExe,
    [string]$AliasExe
  )
  if (Test-Path -Path $AliasExe) {
    Remove-Item -Path $AliasExe -Force
  }
  try {
    New-Item -ItemType HardLink -Path $AliasExe -Target $TargetExe -Force | Out-Null
  } catch {
    # Non-NTFS filesystems (e.g. exFAT/FAT32): copy the tiny native launcher binary directly (never .cmd/.bat).
    Copy-Item -Path $TargetExe -Destination $AliasExe -Force
  }
}

function Test-ForeignHeyOnPath {
  param([string]$OwnBinDir)
  $cmd = Get-Command -Name "hey" -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
  if ($null -eq $cmd) { return $null }
  $found = $cmd.Source
  if ([string]::IsNullOrWhiteSpace($found)) { return $null }
  $normOwn = $OwnBinDir.TrimEnd('\').ToLowerInvariant()
  $normDir = ([System.IO.Path]::GetDirectoryName($found)).TrimEnd('\').ToLowerInvariant()
  if ($normDir -eq $normOwn) { return $null }
  if ($found.ToLowerInvariant().Contains("\heyon\") -or $found.ToLowerInvariant().Contains("\.hey\")) { return $null }
  return $found
}

function Update-UserPathIdempotent {
  param([string]$BinDir)
  $currentPath = [Environment]::GetEnvironmentVariable("Path", "User")
  if ([string]::IsNullOrEmpty($currentPath)) {
    $currentPath = ""
  }
  $segments = @($currentPath -split ';' | Where-Object { -not [string]::IsNullOrWhiteSpace($_) })
  $normalizedTarget = $BinDir.TrimEnd('\').ToLowerInvariant()
  foreach ($seg in $segments) {
    if ($seg.TrimEnd('\').ToLowerInvariant() -eq $normalizedTarget) {
      Write-HeyonLog "User PATH already contains $BinDir"
      return
    }
  }
  $newPath = if ($segments.Count -gt 0) { "$BinDir;$($segments -join ';')" } else { $BinDir }
  [Environment]::SetEnvironmentVariable("Path", $newPath, "User")
  if ($env:PATH -notlike "*$BinDir*") {
    $env:PATH = "$BinDir;$env:PATH"
  }
  Write-HeyonLog "added $BinDir to User PATH"
}

function Install-HeyonWindows {
  if ([string]::IsNullOrWhiteSpace($Prefix)) {
    $baseLocal = if (-not [string]::IsNullOrWhiteSpace($env:LOCALAPPDATA)) { $env:LOCALAPPDATA } else { Join-Path $HOME "AppData\Local" }
    $Prefix = Join-Path $baseLocal "Heyon"
  }

  $target = "windows-x64"
  if ($RuntimeOnly -and (-not [string]::IsNullOrWhiteSpace($Targets))) {
    Fail-HeyonInstall "-Targets cannot be combined with -RuntimeOnly"
  }
  if ([string]::IsNullOrWhiteSpace($TrustRoot) -and (-not [string]::IsNullOrWhiteSpace($env:HEYON_TRUST_ROOT))) {
    $TrustRoot = $env:HEYON_TRUST_ROOT
  }
  if ([string]::IsNullOrWhiteSpace($Rotation) -and (-not [string]::IsNullOrWhiteSpace($env:HEYON_KEY_ROTATION))) {
    $Rotation = $env:HEYON_KEY_ROTATION
  }
  $requirePqSig = (-not [string]::IsNullOrWhiteSpace($TrustRoot)) -or ($env:HEYON_REQUIRE_PQ_SIG -eq "1")
  if ($requirePqSig -and $AllowUnsigned) {
    Fail-HeyonInstall "-AllowUnsigned cannot be combined with -TrustRoot or HEYON_REQUIRE_PQ_SIG=1"
  }
  if ($requirePqSig -and [string]::IsNullOrWhiteSpace($TrustRoot)) {
    Fail-HeyonInstall "HEYON_REQUIRE_PQ_SIG=1 requires -TrustRoot FILE or HEYON_TRUST_ROOT"
  }
  $archiveName = "heyon-$Version-$target.zip"
  if (-not [string]::IsNullOrWhiteSpace($FromDir)) {
    if (-not (Test-Path -Path (Join-Path $FromDir $archiveName) -PathType Leaf)) {
      $legacyArchive = "hey-$Version-$target.zip"
      if (Test-Path -Path (Join-Path $FromDir $legacyArchive) -PathType Leaf) {
        $archiveName = $legacyArchive
      }
    }
  }

  # Ensure TLS 1.2+ on Windows PowerShell 5.1
  try {
    [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
  } catch {
    # PowerShell 7+ handles TLS negotiation natively
  }

  $tempRoot = Join-Path ([System.IO.Path]::GetTempPath()) ("heyon-install-" + [Guid]::NewGuid().ToString("N"))
  New-Item -ItemType Directory -Path $tempRoot -Force | Out-Null

  try {
    $archivePath = Join-Path $tempRoot $archiveName
    $sumsPath = Join-Path $tempRoot "SHA256SUMS"
    $sumsSigPath = Join-Path $tempRoot "SHA256SUMS.sig"

    Write-HeyonLog "installing Heyon v$Version ($target) into $Prefix"

    if (-not [string]::IsNullOrWhiteSpace($FromDir)) {
      if (-not (Test-Path -Path $FromDir -PathType Container)) {
        Fail-HeyonInstall "-FromDir does not exist: $FromDir"
      }
      $localArchive = Join-Path $FromDir $archiveName
      $localSums = Join-Path $FromDir "SHA256SUMS"
      if (-not (Test-Path -Path $localArchive -PathType Leaf)) {
        Fail-HeyonInstall "archive not found in -FromDir: $localArchive"
      }
      if (-not (Test-Path -Path $localSums -PathType Leaf)) {
        Fail-HeyonInstall "SHA256SUMS not found in -FromDir: $localSums"
      }
      Copy-Item -Path $localArchive -Destination $archivePath -Force
      Copy-Item -Path $localSums -Destination $sumsPath -Force
      if ($requirePqSig) {
        $localSumsSig = Join-Path $FromDir "SHA256SUMS.sig"
        if ((-not (Test-Path -Path $localSumsSig -PathType Leaf)) -or ((Get-Item -Path $localSumsSig).Length -eq 0)) {
          Fail-HeyonInstall "unsigned-downgrade refused: SHA256SUMS.sig not found in -FromDir: $FromDir"
        }
        Copy-Item -Path $localSumsSig -Destination $sumsSigPath -Force
      }
    } else {
      $releaseUrl = "$BaseUrl/v$Version"
      Write-HeyonLog "downloading $releaseUrl/$archiveName"
      Invoke-HeyonDownload -Url "$releaseUrl/$archiveName" -OutFile $archivePath
      Invoke-HeyonDownload -Url "$releaseUrl/SHA256SUMS" -OutFile $sumsPath
      if ($requirePqSig) {
        try {
          Invoke-HeyonDownload -Url "$releaseUrl/SHA256SUMS.sig" -OutFile $sumsSigPath
        } catch {
          Fail-HeyonInstall "unsigned-downgrade refused: failed downloading $releaseUrl/SHA256SUMS.sig"
        }
      }
    }

    if ($requirePqSig) {
      $pqWorkDir = Join-Path $tempRoot "pq-verify"
      New-Item -ItemType Directory -Path $pqWorkDir -Force | Out-Null
      Verify-SumsPqSignature -SumsPath $sumsPath -SumsSigPath $sumsSigPath -TrustRootPath $TrustRoot -RotationPath $Rotation -ExpectedVersion $Version -WorkDir $pqWorkDir
    } elseif ($AllowUnsigned) {
      Write-HeyonLog "warning: -AllowUnsigned specified; skipping ML-DSA-65 signature verification (SHA-256 only)"
    } else {
      Write-HeyonLog "note: no -TrustRoot provided; verifying SHA-256 only (pass -TrustRoot FILE or set HEYON_REQUIRE_PQ_SIG=1 to enforce ML-DSA-65)"
    }

    $expectedSha = Get-ExpectedSha256 -SumsPath $sumsPath -ArtifactName $archiveName
    if ([string]::IsNullOrWhiteSpace($expectedSha)) {
      Fail-HeyonInstall "SHA256SUMS does not contain an entry for $archiveName"
    }

    $actualSha = (Get-FileHash -Path $archivePath -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($actualSha -cne $expectedSha) {
      Fail-HeyonInstall "SHA-256 checksum mismatch for $archiveName (expected $expectedSha, got $actualSha)"
    }
    Write-HeyonLog "verified SHA-256 ($actualSha)"

    $verifiedTargets = @{}
    if (-not [string]::IsNullOrWhiteSpace($Targets)) {
      $targetsStageDir = Join-Path $tempRoot "targets"
      New-Item -ItemType Directory -Path $targetsStageDir -Force | Out-Null
      foreach ($rawTarget in ($Targets -split ',')) {
        $extra = $rawTarget.Trim()
        if ([string]::IsNullOrWhiteSpace($extra)) { continue }
        if ($extra.Contains("/") -or $extra.Contains("\") -or $extra.Contains("..")) {
          Fail-HeyonInstall "invalid cross-compile target name: $extra"
        }
        $candidates = @(
          "heyon-target-$Version-$extra.tar.gz",
          "heyon-target-$Version-$extra.zip",
          "hey-target-$Version-$extra.tar.gz",
          "hey-target-$Version-$extra.zip"
        )
        $foundCand = ""
        $foundSha = ""
        if (-not [string]::IsNullOrWhiteSpace($FromDir)) {
          foreach ($cand in $candidates) {
            $localCand = Join-Path $FromDir $cand
            if (Test-Path -Path $localCand -PathType Leaf) {
              $foundCand = $cand
              break
            }
          }
          if (-not [string]::IsNullOrWhiteSpace($foundCand)) {
            $stagedPack = Join-Path $targetsStageDir $foundCand
            Copy-Item -Path (Join-Path $FromDir $foundCand) -Destination $stagedPack -Force
            $foundSha = Get-ExpectedSha256 -SumsPath $sumsPath -ArtifactName $foundCand
            if (-not [string]::IsNullOrWhiteSpace($foundSha)) {
              $actualTargetSha = (Get-FileHash -Path $stagedPack -Algorithm SHA256).Hash.ToLowerInvariant()
              if ($actualTargetSha -cne $foundSha) {
                Fail-HeyonInstall "SHA-256 checksum mismatch for target archive $foundCand (expected $foundSha, got $actualTargetSha)"
              }
              Write-HeyonLog "verified target SHA-256 ($foundCand`: $actualTargetSha)"
            } elseif ($requirePqSig) {
              Fail-HeyonInstall "PQ verification failed: SHA256SUMS does not contain an entry for target archive $foundCand"
            } else {
              Write-HeyonLog "warning: SHA256SUMS does not contain an entry for $foundCand; proceeding without PQ verification"
            }
            $verifiedTargets[$extra] = $stagedPack
          } elseif ($requirePqSig) {
            Fail-HeyonInstall "PQ verification failed: target archive for $extra not found in -FromDir: $FromDir"
          }
        } else {
          foreach ($cand in $candidates) {
            $candSha = Get-ExpectedSha256 -SumsPath $sumsPath -ArtifactName $cand
            if (-not [string]::IsNullOrWhiteSpace($candSha)) {
              $foundCand = $cand
              $foundSha = $candSha
              break
            }
          }
          if (-not [string]::IsNullOrWhiteSpace($foundCand)) {
            $stagedPack = Join-Path $targetsStageDir $foundCand
            $releaseUrl = "$BaseUrl/v$Version"
            Write-HeyonLog "downloading $releaseUrl/$foundCand"
            Invoke-HeyonDownload -Url "$releaseUrl/$foundCand" -OutFile $stagedPack
            $actualTargetSha = (Get-FileHash -Path $stagedPack -Algorithm SHA256).Hash.ToLowerInvariant()
            if ($actualTargetSha -cne $foundSha) {
              Fail-HeyonInstall "SHA-256 checksum mismatch for target archive $foundCand (expected $foundSha, got $actualTargetSha)"
            }
            Write-HeyonLog "verified target SHA-256 ($foundCand`: $actualTargetSha)"
            $verifiedTargets[$extra] = $stagedPack
          } elseif ($requirePqSig) {
            Fail-HeyonInstall "PQ verification failed: SHA256SUMS does not contain an entry for target $extra"
          }
        }
      }
    }

    $toolchainsDir = Join-Path $Prefix "toolchains"
    New-Item -ItemType Directory -Path $toolchainsDir -Force | Out-Null

    $stageDir = Join-Path $toolchainsDir (".stage-" + [Guid]::NewGuid().ToString("N"))
    Expand-Archive -Path $archivePath -DestinationPath $stageDir -Force

    $extractedRoot = ""
    foreach ($cand in @(
      (Join-Path $stageDir "heyon-$Version-$target"),
      (Join-Path $stageDir "heyon-$Version-$target-slim"),
      (Join-Path $stageDir "hey-$Version-$target"),
      $stageDir
    )) {
      if ((Test-Path -Path (Join-Path $cand "bin\heyon.exe") -PathType Leaf) -or (Test-Path -Path (Join-Path $cand "bin\hey.exe") -PathType Leaf)) {
        $extractedRoot = $cand
        break
      }
    }
    if ([string]::IsNullOrWhiteSpace($extractedRoot)) {
      Fail-HeyonInstall "unexpected archive layout: missing bin\heyon.exe"
    }

    $installDir = Join-Path $toolchainsDir $Version
    if (Test-Path -Path $installDir) {
      Remove-Item -Path $installDir -Recurse -Force
    }
    Move-Item -Path $extractedRoot -Destination $installDir
    if (Test-Path -Path $stageDir) {
      Remove-Item -Path $stageDir -Recurse -Force
    }

    $installBin = Join-Path $installDir "bin"
    $heyonExe = Join-Path $installBin "heyon.exe"
    $heyExe = Join-Path $installBin "hey.exe"
    if ((-not (Test-Path -Path $heyonExe -PathType Leaf)) -and (Test-Path -Path $heyExe -PathType Leaf)) {
      New-NativeBinaryAlias -TargetExe $heyExe -AliasExe $heyonExe
    } elseif ((Test-Path -Path $heyonExe -PathType Leaf) -and (-not (Test-Path -Path $heyExe -PathType Leaf))) {
      New-NativeBinaryAlias -TargetExe $heyonExe -AliasExe $heyExe
    }

    if ($RuntimeOnly) {
      Write-HeyonLog "pruning dev/IDE/cross-compile tools (-RuntimeOnly mode)"
      $pruneFiles = @(
        (Join-Path $installBin "hey-package.exe"),
        (Join-Path $installBin "hey-packager.exe"),
        (Join-Path $installBin "hey-install.exe"),
        (Join-Path $installBin "heyon-package.exe"),
        (Join-Path $installBin "heyon-packager.exe"),
        (Join-Path $installBin "heyon-install.exe"),
        (Join-Path $installBin "heyon-lsp.exe"),
        (Join-Path $installBin "heyon-fix.exe"),
        (Join-Path $installBin "heyon-audit.exe"),
        (Join-Path $installBin "heyon-explain.exe"),
        (Join-Path $installDir "libexec\hey\hey-lsp.exe"),
        (Join-Path $installDir "libexec\hey\hey-repl.exe"),
        (Join-Path $installDir "libexec\hey\hey-fix.exe"),
        (Join-Path $installDir "libexec\hey\hey-explain.exe"),
        (Join-Path $installDir "libexec\hey\hey-audit.exe"),
        (Join-Path $installDir "libexec\hey\hey-package.exe"),
        (Join-Path $installDir "libexec\hey\hey-packager.exe"),
        (Join-Path $installDir "libexec\hey\hey-install.exe")
      )
      foreach ($pf in $pruneFiles) {
        if (Test-Path -Path $pf) { Remove-Item -Path $pf -Force }
      }
      foreach ($subRoot in @((Join-Path $installDir "lib\hey\targets"), (Join-Path $installDir "libexec\hey\codegen\stubs"))) {
        if (Test-Path -Path $subRoot -PathType Container) {
          foreach ($child in (Get-ChildItem -Path $subRoot -Directory)) {
            if ($child.Name -ne $target) {
              Remove-Item -Path $child.FullName -Recurse -Force
            }
          }
        }
      }
      Set-Content -Path (Join-Path $installDir "INSTALL_MODE.txt") -Value "runtime-only" -Encoding ASCII
    } else {
      Set-Content -Path (Join-Path $installDir "INSTALL_MODE.txt") -Value "full-sdk" -Encoding ASCII
    }

    $heyExe = Join-Path $installBin "hey.exe"
    if (-not $NoAlias) {
      $foreignHey = Test-ForeignHeyOnPath -OwnBinDir $installBin
      if (-not [string]::IsNullOrWhiteSpace($foreignHey)) {
        Write-HeyonLog "skipping native 'hey.exe' hardlink because another 'hey' exists on PATH: $foreignHey"
        if (Test-Path -Path $heyExe) { Remove-Item -Path $heyExe -Force }
      } else {
        New-NativeBinaryAlias -TargetExe $heyonExe -AliasExe $heyExe
      }
    } elseif (Test-Path -Path $heyExe) {
      Remove-Item -Path $heyExe -Force
    }

    if (-not [string]::IsNullOrWhiteSpace($Targets)) {
      foreach ($rawTarget in ($Targets -split ',')) {
        $extra = $rawTarget.Trim()
        if ([string]::IsNullOrWhiteSpace($extra)) { continue }
        if ($verifiedTargets.ContainsKey($extra)) {
          & $heyonExe target add $extra --from-archive $verifiedTargets[$extra]
        } elseif ($requirePqSig) {
          Fail-HeyonInstall "PQ verification failed: missing verified archive for target $extra"
        } else {
          & $heyonExe target add $extra
        }
        if ($LASTEXITCODE -ne 0) {
          Fail-HeyonInstall "failed installing cross target $extra"
        }
      }
    }

    if (-not $NoModifyPath) {
      Update-UserPathIdempotent -BinDir $installBin
    }

    Write-HeyonLog "running heyon.exe doctor"
    & $heyonExe doctor
    if ($LASTEXITCODE -ne 0) {
      Fail-HeyonInstall "heyon.exe doctor reported an error (exit $LASTEXITCODE)"
    }

    Write-HeyonLog "installation complete: $heyonExe"
  } finally {
    if (Test-Path -Path $tempRoot) {
      Remove-Item -Path $tempRoot -Recurse -Force -ErrorAction SilentlyContinue
    }
  }
}

Install-HeyonWindows
