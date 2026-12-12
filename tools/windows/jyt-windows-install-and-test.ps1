param(
  [switch]$InstallPrerequisites,
  [string]$Receipt = "windows-native-promotion-receipt.txt",
  [string]$Log = "windows-test.log"
)

$ErrorActionPreference = "Stop"
Set-StrictMode -Version Latest

$scriptDirectory = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = Split-Path -Parent $scriptDirectory
$manifestPath = Join-Path $root "manifest.json"
$verifierPath = Join-Path $root "bin\hey-windows-native-verify.ps1"
if (-not (Test-Path $manifestPath) -or -not (Test-Path $verifierPath)) {
  throw "The complete Hey Windows test ZIP was not extracted together. Expected $manifestPath and $verifierPath"
}
Set-Location $root
$logPath = Join-Path $root $Log
$evidencePath = Join-Path $root "windows-native-evidence.txt"
$blockedEvidencePath = Join-Path $root "windows-native-execution-blocked.txt"
$compileEvidencePath = Join-Path $root "windows-native-compilation-evidence.txt"
$componentEvidencePath = Join-Path $root "windows-native-component-evidence.txt"
$policyEvidencePath = Join-Path $root "windows-endpoint-policy-evidence.txt"

Remove-Item -Force -ErrorAction SilentlyContinue $logPath
Remove-Item -Force -ErrorAction SilentlyContinue $evidencePath
Remove-Item -Force -ErrorAction SilentlyContinue $blockedEvidencePath
Remove-Item -Force -ErrorAction SilentlyContinue $compileEvidencePath
Remove-Item -Force -ErrorAction SilentlyContinue $componentEvidencePath
Remove-Item -Force -ErrorAction SilentlyContinue $policyEvidencePath

function Write-HeyLine {
  param([string]$Message)
  $line = "[$([DateTime]::Now.ToString('HH:mm:ss'))] $Message"
  Write-Host $line
  Add-Content -Encoding UTF8 -Path $logPath -Value $line
}


function New-HeySupportArchive {
  param([string]$Status)
  $supportZip = Join-Path $root "hey-windows-results.zip"
  $summaryPath = Join-Path $root "windows-result-summary.txt"
  $summary = @(
    "Hey Windows test support bundle",
    "generated_utc=$([DateTime]::UtcNow.ToString('o'))",
    "status=$Status",
    "computer=$env:COMPUTERNAME",
    "windows=$([Environment]::OSVersion.VersionString)",
    "architecture=$env:PROCESSOR_ARCHITECTURE",
    "administrator_required_for_test=false",
    "endpoint_security_disable_required=false"
  )
  $summary | Set-Content -Encoding UTF8 $summaryPath

  $paths = @($summaryPath)
  foreach ($name in @(
    "windows-test.log",
    "windows-native-evidence.txt",
    "windows-native-compilation-evidence.txt",
    "windows-native-component-evidence.txt",
    "windows-endpoint-policy-evidence.txt",
    "windows-native-execution-blocked.txt",
    "windows-native-promotion-receipt.txt",
    "manifest.json",
    "VERSION.txt",
    "README-FIRST.txt"
  )) {
    $candidate = Join-Path $root $name
    if (Test-Path $candidate) {
      $paths += $candidate
    }
  }

  try {
    Remove-Item -Force -ErrorAction SilentlyContinue $supportZip
    Compress-Archive -LiteralPath $paths -DestinationPath $supportZip -Force
    Write-HeyLine "support_archive=$supportZip"
    return $supportZip
  } catch {
    Write-HeyLine "support_archive_failed=$($_.Exception.Message)"
    return $null
  }
}

function Test-HeyAdministrator {
  $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
  $principal = New-Object Security.Principal.WindowsPrincipal($identity)
  return $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

function Import-HeyVisualStudioEnvironment {
  Write-HeyLine "STAGE discover-visual-studio"
  $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
  if (-not (Test-Path $vswhere)) {
    Write-HeyLine "vswhere not found"
    return $false
  }

  $installation = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
  if (-not $installation) {
    Write-HeyLine "Visual Studio C++ workload not found"
    return $false
  }

  $devcmd = Join-Path $installation "Common7\Tools\VsDevCmd.bat"
  if (-not (Test-Path $devcmd)) {
    Write-HeyLine "VsDevCmd.bat not found: $devcmd"
    return $false
  }

  Write-HeyLine "initializing x64 compiler environment from $devcmd"
  $environment = & cmd.exe /s /c "`"$devcmd`" -arch=x64 -host_arch=x64 >nul && set"
  if ($LASTEXITCODE -ne 0) {
    throw "Visual Studio x64 environment initialization failed: $devcmd"
  }

  foreach ($line in $environment) {
    $separator = $line.IndexOf("=")
    if ($separator -gt 0) {
      $name = $line.Substring(0, $separator)
      $value = $line.Substring($separator + 1)
      Set-Item -Path "Env:$name" -Value $value
    }
  }
  Write-HeyLine "x64 compiler environment ready"
  return $true
}

function Find-HeyCompiler {
  Write-HeyLine "STAGE locate-compiler"
  foreach ($name in @("clang-cl.exe", "cl.exe", "clang.exe")) {
    $candidate = Get-Command $name -ErrorAction SilentlyContinue
    if ($candidate) {
      Write-HeyLine "found $name at $($candidate.Source)"
      return $candidate.Source
    }
  }
  Write-HeyLine "no compiler found"
  return $null
}

function Install-HeyBuildTools {
  Write-HeyLine "STAGE install-build-tools"
  if (-not (Get-Command winget.exe -ErrorAction SilentlyContinue)) {
    throw "WinGet is unavailable. Install Microsoft App Installer, then rerun START-HERE.cmd"
  }

  if (-not (Test-HeyAdministrator)) {
    Write-HeyLine "administrator_required_for_test=false"
    Write-HeyLine "requesting Administrator permission only to install Microsoft C++ Build Tools"
    $arguments = @(
      "-NoProfile",
      "-ExecutionPolicy", "Bypass",
      "-File", "`"$PSCommandPath`"",
      "-InstallPrerequisites",
      "-Receipt", "`"$Receipt`"",
      "-Log", "`"$Log`""
    )
    $elevated = Start-Process powershell.exe -Verb RunAs -Wait -PassThru -ArgumentList $arguments
    Write-HeyLine "elevated installer exited code=$($elevated.ExitCode)"
    exit $elevated.ExitCode
  }

  Write-HeyLine "installing Microsoft C++ Build Tools and Windows SDK"
  $override = "--wait --passive --norestart --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended"
  & winget.exe install --id Microsoft.VisualStudio.2022.BuildTools -e --source winget --accept-source-agreements --accept-package-agreements --override $override 2>&1 | ForEach-Object {
    $text = $_.ToString()
    Write-Host $text
    Add-Content -Encoding UTF8 -Path $logPath -Value $text
  }
  $code = $LASTEXITCODE
  Write-HeyLine "Build Tools installer exit=$code"
  if ($code -ne 0) {
    throw "Visual Studio Build Tools installation failed with exit code $code"
  }
}

try {
  Write-HeyLine "HEY WINDOWS TEST START"
  Write-HeyLine "root=$root"
  Write-HeyLine "manual_powershell_required=false"
  Write-HeyLine "administrator_required_for_test=false"
  Write-HeyLine "administrator_current=$(Test-HeyAdministrator)"
  Write-HeyLine "windows=$([Environment]::OSVersion.VersionString) architecture=$env:PROCESSOR_ARCHITECTURE"

  if (-not [Environment]::Is64BitOperatingSystem) {
    throw "Hey Windows promotion currently requires Windows x64"
  }

  $imported = Import-HeyVisualStudioEnvironment
  $compiler = Find-HeyCompiler

  if (-not $compiler) {
    if (-not $InstallPrerequisites) {
      throw "Microsoft C++ Build Tools are missing. Run START-HERE.cmd, which installs them automatically."
    }
    Install-HeyBuildTools
    $imported = Import-HeyVisualStudioEnvironment
    $compiler = Find-HeyCompiler
  }

  if (-not $compiler) {
    throw "The C++ Build Tools installation completed, but no x64 compiler was found. Reboot Windows once and run START-HERE.cmd again."
  }

  Write-HeyLine "STAGE compile-and-run"
  $verify = $verifierPath
  $verifyArguments = @{
    Compiler = $compiler
    Log = $Log
    Evidence = "windows-native-evidence.txt"
    BlockedEvidence = "windows-native-execution-blocked.txt"
  }
  if ($env:JYT_WINDOWS_CERTIFICATE_THUMBPRINT) {
    $verifyArguments.CertificateThumbprint = $env:JYT_WINDOWS_CERTIFICATE_THUMBPRINT
    $verifyArguments.TimestampUrl = $env:JYT_WINDOWS_TIMESTAMP_URL
    if ($env:JYT_WINDOWS_SIGNTOOL) {
      $verifyArguments.SignTool = $env:JYT_WINDOWS_SIGNTOOL
    }
  }
  & $verify @verifyArguments
  if ($LASTEXITCODE -ne 0) {
    throw "Hey Windows native verification failed with exit code $LASTEXITCODE"
  }

  if (-not (Test-Path $evidencePath)) {
    throw "Native verifier did not create $evidencePath"
  }

  $evidence = Get-Content -Path $evidencePath
  $receiptPath = Join-Path $root $Receipt
  $header = @(
    "Hey Windows native promotion receipt",
    "generated_utc=$([DateTime]::UtcNow.ToString('o'))",
    "computer=$env:COMPUTERNAME",
    "windows=$([Environment]::OSVersion.VersionString)",
    "architecture=$env:PROCESSOR_ARCHITECTURE",
    "compiler=$compiler",
    "log=$logPath"
  )
  ($header + $evidence) | Set-Content -Encoding UTF8 $receiptPath

  Write-HeyLine "HEY WINDOWS TEST PASSED"
  Write-HeyLine "receipt=$receiptPath"
  Write-HeyLine "log=$logPath"
  $supportArchive = New-HeySupportArchive -Status "passed"
  Write-Host ""
  if ($supportArchive) {
    Write-Host "Send back this one file:"
    Write-Host "  $supportArchive"
  } else {
    Write-Host "Support ZIP creation failed. Send the receipt and windows-test.log."
  }
  exit 0
} catch {
  Write-HeyLine "HEY WINDOWS TEST FAILED"
  Write-HeyLine "error=$($_.Exception.Message)"
  Write-HeyLine "last_stage_output_is_above"
  $supportArchive = New-HeySupportArchive -Status "failed"
  Write-Host ""
  if ($supportArchive) {
    Write-Host "Send back this one file:"
    Write-Host "  $supportArchive"
  } else {
    Write-Host "Support ZIP creation failed. Send windows-test.log and any evidence files."
  }
  Write-Host "Do not disable CrowdStrike, Defender, or application-control policy."
  exit 1
}
