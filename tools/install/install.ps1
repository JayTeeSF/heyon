#Requires -Version 5.1
<#
.SYNOPSIS
  Jayotee Programming Language one-line installer for native Windows (PowerShell 5.1+ / 7+).
.DESCRIPTION
  Downloads jayotee-<Version>-windows-x64.zip and SHA256SUMS (or reads from -FromDir),
  verifies SHA-256 before extraction, installs atomically under %LOCALAPPDATA%\Jayotee,
  links native `jt.exe` as an NTFS hardlink to `jayotee.exe` (falling back to copying
  the native binary on non-NTFS filesystems; zero .cmd/.bat wrapper scripts),
  updates User PATH idempotently, and runs `jayotee.exe doctor`.
  Zero WSL, zero MSYS2, zero MSVC/Visual Studio required.
.EXAMPLE
  irm https://jayotee.org/install.ps1 | iex
.EXAMPLE
  .\install.ps1 -Version 0.1.4 -Prefix "$env:LOCALAPPDATA\Jayotee" -Targets "linux-x64,darwin-arm64"
#>
[CmdletBinding()]
param(
  [string]$Version = "0.1.4",
  [string]$Prefix = "",
  [string]$FromDir = "",
  [string]$BaseUrl = "https://github.com/JayTeeSF/jayotee/releases/download",
  [string]$Targets = "",
  [switch]$RuntimeOnly,
  [switch]$NoAlias,
  [switch]$NoModifyPath
)

$ErrorActionPreference = "Stop"

function Write-JayoteeLog {
  param([string]$Message)
  Write-Host "jayotee-install: $Message"
}

function Fail-JayoteeInstall {
  param([string]$Message)
  Write-Error "jayotee-install: error: $Message"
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

function Test-ForeignJtOnPath {
  param([string]$OwnBinDir)
  $cmd = Get-Command -Name "jt" -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
  if ($null -eq $cmd) { return $null }
  $found = $cmd.Source
  if ([string]::IsNullOrWhiteSpace($found)) { return $null }
  $normOwn = $OwnBinDir.TrimEnd('\').ToLowerInvariant()
  $normDir = ([System.IO.Path]::GetDirectoryName($found)).TrimEnd('\').ToLowerInvariant()
  if ($normDir -eq $normOwn) { return $null }
  if ($found.ToLowerInvariant().Contains("\jayotee\")) { return $null }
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
      Write-JayoteeLog "User PATH already contains $BinDir"
      return
    }
  }
  $newPath = if ($segments.Count -gt 0) { "$BinDir;$($segments -join ';')" } else { $BinDir }
  [Environment]::SetEnvironmentVariable("Path", $newPath, "User")
  if ($env:PATH -notlike "*$BinDir*") {
    $env:PATH = "$BinDir;$env:PATH"
  }
  Write-JayoteeLog "added $BinDir to User PATH"
}

function Install-JayoteeWindows {
  if ([string]::IsNullOrWhiteSpace($Prefix)) {
    $baseLocal = if (-not [string]::IsNullOrWhiteSpace($env:LOCALAPPDATA)) { $env:LOCALAPPDATA } else { Join-Path $HOME "AppData\Local" }
    $Prefix = Join-Path $baseLocal "Jayotee"
  }

  $target = "windows-x64"
  if ($RuntimeOnly -and (-not [string]::IsNullOrWhiteSpace($Targets))) {
    Fail-JayoteeInstall "-Targets cannot be combined with -RuntimeOnly"
  }
  $archiveName = "jayotee-$Version-$target.zip"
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

  $tempRoot = Join-Path ([System.IO.Path]::GetTempPath()) ("jayotee-install-" + [Guid]::NewGuid().ToString("N"))
  New-Item -ItemType Directory -Path $tempRoot -Force | Out-Null

  try {
    $archivePath = Join-Path $tempRoot $archiveName
    $sumsPath = Join-Path $tempRoot "SHA256SUMS"

    Write-JayoteeLog "installing Jayotee v$Version ($target) into $Prefix"

    if (-not [string]::IsNullOrWhiteSpace($FromDir)) {
      if (-not (Test-Path -Path $FromDir -PathType Container)) {
        Fail-JayoteeInstall "-FromDir does not exist: $FromDir"
      }
      $localArchive = Join-Path $FromDir $archiveName
      $localSums = Join-Path $FromDir "SHA256SUMS"
      if (-not (Test-Path -Path $localArchive -PathType Leaf)) {
        Fail-JayoteeInstall "archive not found in -FromDir: $localArchive"
      }
      if (-not (Test-Path -Path $localSums -PathType Leaf)) {
        Fail-JayoteeInstall "SHA256SUMS not found in -FromDir: $localSums"
      }
      Copy-Item -Path $localArchive -Destination $archivePath -Force
      Copy-Item -Path $localSums -Destination $sumsPath -Force
    } else {
      $releaseUrl = "$BaseUrl/v$Version"
      Write-JayoteeLog "downloading $releaseUrl/$archiveName"
      Invoke-WebRequest -Uri "$releaseUrl/$archiveName" -OutFile $archivePath -UseBasicParsing
      Invoke-WebRequest -Uri "$releaseUrl/SHA256SUMS" -OutFile $sumsPath -UseBasicParsing
    }

    $expectedSha = Get-ExpectedSha256 -SumsPath $sumsPath -ArtifactName $archiveName
    if ([string]::IsNullOrWhiteSpace($expectedSha)) {
      Fail-JayoteeInstall "SHA256SUMS does not contain an entry for $archiveName"
    }

    $actualSha = (Get-FileHash -Path $archivePath -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($actualSha -ne $expectedSha) {
      Fail-JayoteeInstall "SHA-256 checksum mismatch for $archiveName (expected $expectedSha, got $actualSha)"
    }
    Write-JayoteeLog "verified SHA-256 ($actualSha)"

    $toolchainsDir = Join-Path $Prefix "toolchains"
    New-Item -ItemType Directory -Path $toolchainsDir -Force | Out-Null

    $stageDir = Join-Path $toolchainsDir (".stage-" + [Guid]::NewGuid().ToString("N"))
    Expand-Archive -Path $archivePath -DestinationPath $stageDir -Force

    $extractedRoot = ""
    foreach ($cand in @(
      (Join-Path $stageDir "jayotee-$Version-$target"),
      (Join-Path $stageDir "jayotee-$Version-$target-slim"),
      (Join-Path $stageDir "hey-$Version-$target"),
      $stageDir
    )) {
      if ((Test-Path -Path (Join-Path $cand "bin\jayotee.exe") -PathType Leaf) -or (Test-Path -Path (Join-Path $cand "bin\hey.exe") -PathType Leaf)) {
        $extractedRoot = $cand
        break
      }
    }
    if ([string]::IsNullOrWhiteSpace($extractedRoot)) {
      Fail-JayoteeInstall "unexpected archive layout: missing bin\jayotee.exe"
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
    $jayoteeExe = Join-Path $installBin "jayotee.exe"
    $heyExe = Join-Path $installBin "hey.exe"
    if ((-not (Test-Path -Path $jayoteeExe -PathType Leaf)) -and (Test-Path -Path $heyExe -PathType Leaf)) {
      New-NativeBinaryAlias -TargetExe $heyExe -AliasExe $jayoteeExe
    } elseif ((Test-Path -Path $jayoteeExe -PathType Leaf) -and (-not (Test-Path -Path $heyExe -PathType Leaf))) {
      New-NativeBinaryAlias -TargetExe $jayoteeExe -AliasExe $heyExe
    }

    if ($RuntimeOnly) {
      Write-JayoteeLog "pruning dev/IDE/cross-compile tools (-RuntimeOnly mode)"
      $pruneFiles = @(
        (Join-Path $installBin "jyt-package.exe"),
        (Join-Path $installBin "jyt-packager.exe"),
        (Join-Path $installBin "jyt-install.exe"),
        (Join-Path $installBin "jayotee-package.exe"),
        (Join-Path $installBin "jayotee-packager.exe"),
        (Join-Path $installBin "jayotee-install.exe"),
        (Join-Path $installBin "jayotee-lsp.exe"),
        (Join-Path $installBin "jayotee-fix.exe"),
        (Join-Path $installBin "jayotee-audit.exe"),
        (Join-Path $installBin "jayotee-explain.exe"),
        (Join-Path $installDir "libexec\hey\jyt-lsp.exe"),
        (Join-Path $installDir "libexec\hey\jyt-repl.exe"),
        (Join-Path $installDir "libexec\hey\jyt-fix.exe"),
        (Join-Path $installDir "libexec\hey\jyt-explain.exe"),
        (Join-Path $installDir "libexec\hey\jyt-audit.exe"),
        (Join-Path $installDir "libexec\hey\jyt-package.exe"),
        (Join-Path $installDir "libexec\hey\jyt-packager.exe"),
        (Join-Path $installDir "libexec\hey\jyt-install.exe")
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

    $jtExe = Join-Path $installBin "jt.exe"
    if (-not $NoAlias) {
      $foreignJt = Test-ForeignJtOnPath -OwnBinDir $installBin
      if (-not [string]::IsNullOrWhiteSpace($foreignJt)) {
        Write-JayoteeLog "skipping native 'jt.exe' hardlink because another 'jt' exists on PATH: $foreignJt"
        if (Test-Path -Path $jtExe) { Remove-Item -Path $jtExe -Force }
      } else {
        New-NativeBinaryAlias -TargetExe $jayoteeExe -AliasExe $jtExe
      }
    } elseif (Test-Path -Path $jtExe) {
      Remove-Item -Path $jtExe -Force
    }

    if (-not [string]::IsNullOrWhiteSpace($Targets)) {
      foreach ($rawTarget in ($Targets -split ',')) {
        $extra = $rawTarget.Trim()
        if ([string]::IsNullOrWhiteSpace($extra)) { continue }
        $localPack = ""
        if (-not [string]::IsNullOrWhiteSpace($FromDir)) {
          $cand1 = Join-Path $FromDir "jayotee-target-$Version-$extra.tar.gz"
          $cand2 = Join-Path $FromDir "hey-target-$Version-$extra.tar.gz"
          if (Test-Path -Path $cand1 -PathType Leaf) { $localPack = $cand1 }
          elseif (Test-Path -Path $cand2 -PathType Leaf) { $localPack = $cand2 }
        }
        if (-not [string]::IsNullOrWhiteSpace($localPack)) {
          & $jayoteeExe target add $extra --from-archive $localPack
        } else {
          & $jayoteeExe target add $extra
        }
        if ($LASTEXITCODE -ne 0) {
          Fail-JayoteeInstall "failed installing cross target $extra"
        }
      }
    }

    if (-not $NoModifyPath) {
      Update-UserPathIdempotent -BinDir $installBin
    }

    Write-JayoteeLog "running jayotee.exe doctor"
    & $jayoteeExe doctor
    if ($LASTEXITCODE -ne 0) {
      Fail-JayoteeInstall "jayotee.exe doctor reported an error (exit $LASTEXITCODE)"
    }

    Write-JayoteeLog "installation complete: $jayoteeExe"
  } finally {
    if (Test-Path -Path $tempRoot) {
      Remove-Item -Path $tempRoot -Recurse -Force -ErrorAction SilentlyContinue
    }
  }
}

Install-JayoteeWindows
