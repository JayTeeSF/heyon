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
  .\install.ps1 -Version 0.1.7 -Prefix "$env:LOCALAPPDATA\Heyon" -Targets "linux-x64,darwin-arm64"
#>
[CmdletBinding()]
param(
  [string]$Version = "0.1.7",
  [string]$Prefix = "",
  [string]$FromDir = "",
  [string]$BaseUrl = "https://github.com/JayTeeSF/heyon/releases/download",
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
    if ($name -eq $ArtifactName) {
      return $hash
    }
  }
  return ""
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
    } else {
      $releaseUrl = "$BaseUrl/v$Version"
      Write-HeyonLog "downloading $releaseUrl/$archiveName"
      Invoke-WebRequest -Uri "$releaseUrl/$archiveName" -OutFile $archivePath -UseBasicParsing
      Invoke-WebRequest -Uri "$releaseUrl/SHA256SUMS" -OutFile $sumsPath -UseBasicParsing
    }

    $expectedSha = Get-ExpectedSha256 -SumsPath $sumsPath -ArtifactName $archiveName
    if ([string]::IsNullOrWhiteSpace($expectedSha)) {
      Fail-HeyonInstall "SHA256SUMS does not contain an entry for $archiveName"
    }

    $actualSha = (Get-FileHash -Path $archivePath -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($actualSha -ne $expectedSha) {
      Fail-HeyonInstall "SHA-256 checksum mismatch for $archiveName (expected $expectedSha, got $actualSha)"
    }
    Write-HeyonLog "verified SHA-256 ($actualSha)"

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
        $localPack = ""
        if (-not [string]::IsNullOrWhiteSpace($FromDir)) {
          $cand1 = Join-Path $FromDir "heyon-target-$Version-$extra.tar.gz"
          $cand2 = Join-Path $FromDir "hey-target-$Version-$extra.tar.gz"
          if (Test-Path -Path $cand1 -PathType Leaf) { $localPack = $cand1 }
          elseif (Test-Path -Path $cand2 -PathType Leaf) { $localPack = $cand2 }
        }
        if (-not [string]::IsNullOrWhiteSpace($localPack)) {
          & $heyonExe target add $extra --from-archive $localPack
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
