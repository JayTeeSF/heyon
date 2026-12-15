param(
  [Alias("Clang")]
  [string]$Compiler = "",
  [string]$Out = "build/windows-native-receipt",
  [string]$Log = "windows-test.log",
  [string]$Evidence = "windows-native-evidence.txt",
  [string]$BlockedEvidence = "windows-native-execution-blocked.txt",
  [string]$ExecutionRoot = "",
  [string]$CertificateThumbprint = "",
  [string]$TimestampUrl = "",
  [string]$SignTool = "",
  [bool]$ContinueAfterPolicyBlock = $true
)

$ErrorActionPreference = "Stop"
Set-StrictMode -Version Latest

$root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
Set-Location $root

$logPath = Join-Path $root $Log
$evidencePath = Join-Path $root $Evidence
$blockedEvidencePath = Join-Path $root $BlockedEvidence
$compileEvidencePath = Join-Path $root "windows-native-compilation-evidence.txt"
$componentEvidencePath = Join-Path $root "windows-native-component-evidence.txt"
$policyEvidencePath = Join-Path $root "windows-endpoint-policy-evidence.txt"
$signerPath = Join-Path $root "bin\hey-windows-authenticode-sign.ps1"

function Write-HeyLine {
  param([string]$Message)
  $line = "[$([DateTime]::Now.ToString('HH:mm:ss'))] $Message"
  Write-Host $line
  Add-Content -Encoding UTF8 -Path $logPath -Value $line
}

function Get-HeySha256 {
  param([string]$Path)
  try {
    return (Get-FileHash -Algorithm SHA256 -LiteralPath $Path).Hash.ToLowerInvariant()
  } catch {
    return "unavailable"
  }
}

function Get-HeyAuthenticodeStatus {
  param([string]$Path)
  try {
    return (Get-AuthenticodeSignature -FilePath $Path).Status.ToString()
  } catch {
    return "Unavailable"
  }
}

function Get-HeyZoneIdentifier {
  param([string]$Path)
  try {
    $zone = Get-Item -LiteralPath $Path -Stream Zone.Identifier -ErrorAction Stop
    if ($zone) { return "present" }
  } catch {
  }
  return "absent"
}

function Resolve-HeyExecutionRoot {
  param([string]$Requested)

  if ($Requested) {
    return [System.IO.Path]::GetFullPath($Requested)
  }

  $versionPath = Join-Path $root "VERSION.txt"
  $version = "unknown"
  if (Test-Path $versionPath) {
    $version = (Get-Content -LiteralPath $versionPath -TotalCount 1).Trim()
  }

  if ($env:LOCALAPPDATA) {
    return Join-Path $env:LOCALAPPDATA "Programs\Hey\PromotionTest\$version"
  }
  return Join-Path $env:TEMP "Hey\PromotionTest\$version"
}


function Write-HeyPolicyLine {
  param([string]$Message)
  Add-Content -Encoding UTF8 -Path $policyEvidencePath -Value $Message
}

function Add-HeyPolicyEvents {
  param(
    [string]$Stage,
    [DateTime]$StartedUtc
  )

  $logQueries = @(
    @{ Name = "Microsoft-Windows-CodeIntegrity/Operational"; CrowdStrikeOnly = $false },
    @{ Name = "Microsoft-Windows-AppLocker/EXE and DLL"; CrowdStrikeOnly = $false },
    @{ Name = "Microsoft-Windows-Windows Defender/Operational"; CrowdStrikeOnly = $false },
    @{ Name = "Application"; CrowdStrikeOnly = $true }
  )
  foreach ($query in $logQueries) {
    $eventLog = $query.Name
    try {
      $events = Get-WinEvent -FilterHashtable @{ LogName = $eventLog; StartTime = $StartedUtc.ToLocalTime() } -MaxEvents 50 -ErrorAction Stop
      $matched = 0
      foreach ($event in $events) {
        $rawMessage = [string]$event.Message
        $provider = [string]$event.ProviderName
        if ($query.CrowdStrikeOnly -and ($provider + " " + $rawMessage) -notmatch "CrowdStrike|Falcon|CSFalcon") {
          continue
        }
        $message = ($rawMessage -replace "[\r\n]+", " " -replace "\s+", " ").Trim()
        if ($message.Length -gt 600) { $message = $message.Substring(0, 600) }
        Write-HeyPolicyLine "event stage=$Stage log=$eventLog utc=$($event.TimeCreated.ToUniversalTime().ToString('o')) provider=$provider id=$($event.Id) message=$message"
        $matched += 1
      }
      if ($matched -eq 0) {
        Write-HeyPolicyLine "event_query stage=$Stage log=$eventLog status=no_matching_events"
      }
    } catch {
      Write-HeyPolicyLine "event_query stage=$Stage log=$eventLog status=unavailable error=$($_.Exception.Message -replace '[\r\n]+', ' ')"
    }
  }
}

function Write-HeyArtifactLine {
  param(
    [string]$Label,
    [string]$Path
  )
  Write-HeyLine "$Label=$Path"
  Write-HeyLine "$Label.sha256=$(Get-HeySha256 -Path $Path)"
  Write-HeyLine "$Label.authenticode=$(Get-HeyAuthenticodeStatus -Path $Path)"
  Write-HeyLine "$Label.zone_identifier=$(Get-HeyZoneIdentifier -Path $Path)"
}

function Write-HeyBlockedEvidence {
  param(
    [string]$AttemptId,
    [DateTime]$StartedUtc,
    [string]$Stage,
    [string]$Program,
    [string]$Message,
    [string]$ExecutionDirectory
  )

  $lines = @(
    "---",
    "windows native execution blocked",
    "attempt=$AttemptId",
    "started_utc=$($StartedUtc.ToString('o'))",
    "stage=$Stage",
    "program=$Program",
    "execution_root=$ExecutionDirectory",
    "sha256=$(Get-HeySha256 -Path $Program)",
    "authenticode_status=$(Get-HeyAuthenticodeStatus -Path $Program)",
    "zone_identifier=$(Get-HeyZoneIdentifier -Path $Program)",
    "error=$Message",
    "classification=endpoint_security_or_application_control",
    "native_execution=false",
    "windows_promoted=false",
    "security_action=do_not_disable_endpoint_protection",
    "next_action=return_complete_matrix_and_policy_evidence_or_use_an_approved_clean_windows_host",
    "policy_evidence=$policyEvidencePath"
  )
  if ($Stage -match '^execute-component-(.+)$') {
    $lines += "blocked_component=$($Matches[1])"
  } elseif ($Stage -eq 'execute-native-receipt') {
    $lines += "blocked_component=aggregate"
  }
  $lines | Add-Content -Encoding UTF8 -Path $blockedEvidencePath
  Write-HeyPolicyLine "blocked attempt=$AttemptId stage=$Stage program=$Program sha256=$(Get-HeySha256 -Path $Program) error=$Message"
  $lines | ForEach-Object { Write-HeyLine $_ }
}

function Invoke-HeyLoggedNative {
  param(
    [string]$Stage,
    [string]$Program,
    [string[]]$Arguments,
    [string]$WorkingDirectory = "",
    [switch]$ClassifyExecutionBlock,
    [switch]$AllowPolicyBlock
  )

  $attemptStartedUtc = [DateTime]::UtcNow
  $attemptId = "$Stage-$($attemptStartedUtc.ToString('yyyyMMddTHHmmss.fffffffZ'))"
  Write-HeyLine "BEGIN $Stage attempt=$attemptId"
  Write-HeyLine ("COMMAND " + $Program + " " + ($Arguments -join " "))
  if ($ClassifyExecutionBlock) {
    Write-HeyPolicyLine "attempt id=$attemptId stage=$Stage utc=$($attemptStartedUtc.ToString('o')) program=$Program sha256=$(Get-HeySha256 -Path $Program) authenticode=$(Get-HeyAuthenticodeStatus -Path $Program) zone=$(Get-HeyZoneIdentifier -Path $Program)"
  }
  $previous = Get-Location
  try {
    if ($WorkingDirectory) {
      Set-Location -LiteralPath $WorkingDirectory
    }
    & $Program @Arguments 2>&1 | ForEach-Object {
      $text = $_.ToString()
      Write-Host $text
      Add-Content -Encoding UTF8 -Path $logPath -Value $text
    }
    $code = $LASTEXITCODE
  } catch {
    $message = $_.Exception.Message
    Write-HeyLine "END $Stage invocation_error=$message"
    if ($ClassifyExecutionBlock -and ($message -match "Access is denied|UnauthorizedAccess|0x80070005")) {
      Write-HeyBlockedEvidence -AttemptId $attemptId -StartedUtc $attemptStartedUtc -Stage $Stage -Program $Program -Message $message -ExecutionDirectory $WorkingDirectory
      Start-Sleep -Milliseconds 750
      Add-HeyPolicyEvents -Stage $Stage -StartedUtc $attemptStartedUtc
      if ($AllowPolicyBlock -and $ContinueAfterPolicyBlock) {
        Write-HeyPolicyLine "attempt_result id=$attemptId stage=$Stage status=blocked"
        return $false
      }
      throw "Native executable launch was blocked by endpoint security or application control. Do not disable security software. Send $blockedEvidencePath, $policyEvidencePath, and $logPath, or rerun on the temporary clean Azure Windows host."
    }
    throw
  } finally {
    Set-Location $previous
  }

  Write-HeyLine "END $Stage exit=$code"
  if ($ClassifyExecutionBlock) {
    Add-HeyPolicyEvents -Stage $Stage -StartedUtc $attemptStartedUtc
    Write-HeyPolicyLine "attempt_result id=$attemptId stage=$Stage status=exited exit=$code"
  }
  if ($code -ne 0) {
    throw "$Stage failed with exit code $code"
  }
  if ($AllowPolicyBlock) { return $true }
}

function Find-HeyWindowsCompiler {
  param([string]$Requested)

  if ($Requested) {
    if (-not (Test-Path $Requested)) {
      throw "Requested Windows compiler does not exist: $Requested"
    }
    return (Resolve-Path $Requested).Path
  }

  foreach ($name in @("clang-cl.exe", "cl.exe", "clang.exe")) {
    $candidate = Get-Command $name -ErrorAction SilentlyContinue
    if ($candidate) {
      return $candidate.Source
    }
  }

  throw "Windows native verification requires clang-cl.exe, cl.exe, or clang.exe in the active x64 build environment"
}

function Get-HeyCompileArguments {
  param(
    [string]$CompilerPath,
    [string[]]$Sources,
    [string]$Output,
    [string[]]$Libraries,
    [string[]]$Defines = @()
  )

  $compilerName = [System.IO.Path]::GetFileName($CompilerPath).ToLowerInvariant()
  if ($compilerName -eq "clang.exe") {
    $libraryArguments = $Libraries | ForEach-Object { "-l$_" }
    $defineArguments = $Defines | ForEach-Object { "-D$_" }
    return @("-std=c11", "-Wall", "-Wextra", "-Werror", "-O2", "-D_WIN32", "-Iruntime") + $defineArguments + $Sources + @("-o", $Output) + $libraryArguments
  }

  # Libraries must come after /link: cl treats a bare .lib before it as a compiler input and fails C1083.
  $linkLibraries = $Libraries | ForEach-Object { "$_.lib" }
  $defineArguments = $Defines | ForEach-Object { "/D$_" }
  return @("/nologo", "/TC", "/W4", "/WX", "/O2", "/D_WIN32", "/I", "runtime") + $defineArguments + $Sources + @("/Fe:$Output", "/link") + $linkLibraries
}


function Invoke-HeyOptionalSigning {
  param([string]$Path)

  if (-not $CertificateThumbprint) {
    Write-HeyLine "authenticode_signing=not_requested path=$Path"
    return
  }
  if (-not $TimestampUrl) {
    throw "CertificateThumbprint requires TimestampUrl"
  }
  if (-not (Test-Path -LiteralPath $signerPath)) {
    throw "Authenticode signer is missing: $signerPath"
  }

  Write-HeyLine "STAGE authenticode-sign path=$Path"
  & $signerPath -Path $Path -CertificateThumbprint $CertificateThumbprint -TimestampUrl $TimestampUrl -SignTool $SignTool 2>&1 | ForEach-Object {
    $text = $_.ToString()
    Write-Host $text
    Add-Content -Encoding UTF8 -Path $logPath -Value $text
  }
}

function Stage-HeyExecutable {
  param(
    [string]$Source,
    [string]$DestinationDirectory
  )

  New-Item -ItemType Directory -Force -Path $DestinationDirectory | Out-Null
  $destination = Join-Path $DestinationDirectory ([System.IO.Path]::GetFileName($Source))
  Copy-Item -LiteralPath $Source -Destination $destination -Force
  return $destination
}

Remove-Item -Force -ErrorAction SilentlyContinue $blockedEvidencePath
Remove-Item -Force -ErrorAction SilentlyContinue $compileEvidencePath
Remove-Item -Force -ErrorAction SilentlyContinue $componentEvidencePath
Remove-Item -Force -ErrorAction SilentlyContinue $policyEvidencePath
@("windows endpoint policy evidence", "generated_utc=$([DateTime]::UtcNow.ToString('o'))", "security_action=observe_only_do_not_disable") | Set-Content -Encoding UTF8 -Path $policyEvidencePath

Write-HeyLine "STAGE verifier-start"
$Compiler = Find-HeyWindowsCompiler -Requested $Compiler
Write-HeyLine "compiler=$Compiler"
New-Item -ItemType Directory -Force -Path $Out | Out-Null
$executionDirectory = Resolve-HeyExecutionRoot -Requested $ExecutionRoot
New-Item -ItemType Directory -Force -Path $executionDirectory | Out-Null
Write-HeyLine "execution_root=$executionDirectory"
Write-HeyLine "endpoint_security_policy=preserved"

$probeBuild = Join-Path $Out "hey-windows-launch-probe.exe"
$probeSources = @(
  "runtime/hey_windows_launch_probe.c"
)
$probeArguments = Get-HeyCompileArguments -CompilerPath $Compiler -Sources $probeSources -Output $probeBuild -Libraries @("kernel32")
Invoke-HeyLoggedNative -Stage "compile-launch-probe" -Program $Compiler -Arguments $probeArguments
Invoke-HeyOptionalSigning -Path $probeBuild
$probe = Stage-HeyExecutable -Source $probeBuild -DestinationDirectory $executionDirectory
Write-HeyArtifactLine -Label "launch_probe" -Path $probe
Invoke-HeyLoggedNative -Stage "execute-launch-probe" -Program $probe -Arguments @() -WorkingDirectory $executionDirectory -ClassifyExecutionBlock

$processChildBuild = Join-Path $Out "hey-process-exit-zero.exe"
$processChildSources = @(
  "test/fixtures/process/exit_zero_child.c"
)
$processChildArguments = Get-HeyCompileArguments -CompilerPath $Compiler -Sources $processChildSources -Output $processChildBuild -Libraries @("kernel32")
Invoke-HeyLoggedNative -Stage "compile-process-child" -Program $Compiler -Arguments $processChildArguments
Invoke-HeyOptionalSigning -Path $processChildBuild
$processChild = Stage-HeyExecutable -Source $processChildBuild -DestinationDirectory $executionDirectory
Write-HeyArtifactLine -Label "process_child" -Path $processChild
Invoke-HeyLoggedNative -Stage "execute-process-child" -Program $processChild -Arguments @() -WorkingDirectory $executionDirectory -ClassifyExecutionBlock

$componentEvidence = @(
  "windows native component evidence",
  "execution_root=$executionDirectory",
  "launch_probe=passed",
  "process_child=passed"
)
$componentEvidence | Set-Content -Encoding UTF8 -Path $componentEvidencePath

$blockedComponents = @()
$components = @(
  @{
    Name = "control"
    Define = "HEY_WINDOWS_COMPONENT_CONTROL=1"
    Sources = @("runtime/hey_windows_component_receipt.c")
    Libraries = @("kernel32")
  },
  @{
    Name = "platform"
    Define = "HEY_WINDOWS_COMPONENT_PLATFORM=1"
    Sources = @("runtime/hey_windows_component_receipt.c", "runtime/hey_windows_platform.c")
    Libraries = @("kernel32")
  },
  @{
    Name = "process"
    Define = "HEY_WINDOWS_COMPONENT_PROCESS=1"
    Sources = @("runtime/hey_windows_component_receipt.c", "runtime/hey_windows_process.c")
    Libraries = @("kernel32")
  },
  @{
    Name = "iocp"
    Define = "HEY_WINDOWS_COMPONENT_IOCP=1"
    Sources = @("runtime/hey_windows_component_receipt.c", "runtime/hey_windows_iocp.c")
    Libraries = @("kernel32", "ws2_32")
  },
  @{
    Name = "http"
    Define = "HEY_WINDOWS_COMPONENT_HTTP=1"
    Sources = @("runtime/hey_windows_component_receipt.c", "runtime/hey_windows_process.c", "runtime/hey_windows_http.c")
    Libraries = @("kernel32")
  },
  @{
    Name = "managed"
    Define = "HEY_WINDOWS_COMPONENT_MANAGED=1"
    Sources = @("runtime/hey_windows_component_receipt.c", "runtime/hey_windows_process.c", "runtime/hey_windows_iocp.c", "runtime/hey_windows_http.c", "runtime/hey_windows_managed.c")
    Libraries = @("kernel32", "ws2_32")
  }
)

foreach ($component in $components) {
  $name = $component.Name
  $componentBuild = Join-Path $Out "hey-windows-component-$name.exe"
  $componentArguments = Get-HeyCompileArguments -CompilerPath $Compiler -Sources $component.Sources -Output $componentBuild -Libraries $component.Libraries -Defines @($component.Define)
  Invoke-HeyLoggedNative -Stage "compile-component-$name" -Program $Compiler -Arguments $componentArguments
  Invoke-HeyOptionalSigning -Path $componentBuild
  $componentProgram = Stage-HeyExecutable -Source $componentBuild -DestinationDirectory $executionDirectory
  Write-HeyArtifactLine -Label "component_$name" -Path $componentProgram
  Add-Content -Encoding UTF8 -Path $componentEvidencePath -Value "component=$name status=compiled sha256=$(Get-HeySha256 -Path $componentProgram)"
  $componentRunArguments = @()
  if ($name -eq "process") {
    $componentRunArguments = @($processChild)
  }
  $componentPassed = Invoke-HeyLoggedNative -Stage "execute-component-$name" -Program $componentProgram -Arguments $componentRunArguments -WorkingDirectory $executionDirectory -ClassifyExecutionBlock -AllowPolicyBlock
  if ($componentPassed) {
    Add-Content -Encoding UTF8 -Path $componentEvidencePath -Value "component=$name status=passed"
  } else {
    Add-Content -Encoding UTF8 -Path $componentEvidencePath -Value "component=$name status=blocked"
    $blockedComponents += $name
  }
}
Write-HeyLine "component_evidence=$componentEvidencePath"

$exeBuild = Join-Path $Out "hey-windows-native-receipt.exe"
$sources = @(
  "runtime/hey_windows_native_receipt.c",
  "runtime/hey_windows_platform.c",
  "runtime/hey_windows_process.c",
  "runtime/hey_windows_iocp.c",
  "runtime/hey_windows_http.c"
)
$compileArguments = Get-HeyCompileArguments -CompilerPath $Compiler -Sources $sources -Output $exeBuild -Libraries @("kernel32", "ws2_32")
Invoke-HeyLoggedNative -Stage "compile-native-receipt" -Program $Compiler -Arguments $compileArguments
Invoke-HeyOptionalSigning -Path $exeBuild
$exe = Stage-HeyExecutable -Source $exeBuild -DestinationDirectory $executionDirectory
Write-HeyArtifactLine -Label "native_receipt" -Path $exe

$compileEvidence = @(
  "windows native compilation evidence ok",
  "compiler=$Compiler",
  "launch_probe=$probe",
  "launch_probe_sha256=$(Get-HeySha256 -Path $probe)",
  "process_child=$processChild",
  "process_child_sha256=$(Get-HeySha256 -Path $processChild)",
  "native_receipt=$exe",
  "native_receipt_sha256=$(Get-HeySha256 -Path $exe)",
  "execution_root=$executionDirectory",
  "component_evidence=$componentEvidencePath",
  "components=control,platform,process,iocp,http,managed",
  "native_execution=pending",
  "windows_promoted=false"
)
$compileEvidence | Set-Content -Encoding UTF8 -Path $compileEvidencePath
Write-HeyLine "compilation_evidence=$compileEvidencePath"

$aggregatePassed = Invoke-HeyLoggedNative -Stage "execute-native-receipt" -Program $exe -Arguments @($processChild) -WorkingDirectory $executionDirectory -ClassifyExecutionBlock -AllowPolicyBlock
if (-not $aggregatePassed) {
  Add-Content -Encoding UTF8 -Path $componentEvidencePath -Value "component=aggregate status=blocked"
  $blockedComponents += "aggregate"
} else {
  Add-Content -Encoding UTF8 -Path $componentEvidencePath -Value "component=aggregate status=passed"
}

if ($blockedComponents.Count -gt 0) {
  $blockedList = $blockedComponents -join ","
  $pattern = if ($blockedComponents -contains "control") { "common_component_image_policy" } else { "component_or_aggregate_specific_policy" }
  $firstBlocked = $blockedComponents[0]
  Write-HeyPolicyLine "summary blocked=$blockedList first_blocked=$firstBlocked pattern=$pattern launch_probe=passed distinct_hashes=true"
  Add-Content -Encoding UTF8 -Path $componentEvidencePath -Value "policy_summary blocked=$blockedList first_blocked=$firstBlocked pattern=$pattern"
  Add-Content -Encoding UTF8 -Path $blockedEvidencePath -Value "matrix_blocked=$blockedList`nfirst_blocked=$firstBlocked`npolicy_pattern=$pattern"
  throw "Endpoint policy matrix completed with blocked executables: $blockedList. The repeated popup is correlated in $policyEvidencePath; do not disable endpoint protection."
}

$expectedProbe = "windows native launch probe ok"
$expected = "windows native runtime receipt ok platform=true process_child=true files=true mappings=true threads=true iocp=true winhttp=true system_trust=true"
$logText = Get-Content -Raw -Path $logPath
if ($logText -notmatch [regex]::Escape($expectedProbe)) {
  throw "Missing launch probe receipt in $logPath"
}
if ($logText -notmatch [regex]::Escape($expected)) {
  throw "Missing native receipt in $logPath"
}

$evidence = @(
  $expectedProbe,
  $expected,
  "windows native promotion evidence ok compiler=$Compiler executable=$exe",
  "execution_root=$executionDirectory",
  "executable_sha256=$(Get-HeySha256 -Path $exe)",
  "authenticode_status=$(Get-HeyAuthenticodeStatus -Path $exe)",
  "component_matrix=true",
  "components=control,platform,process,iocp,http,managed",
  "native_execution=true",
  "windows_promoted=true"
)
$evidence | Set-Content -Encoding UTF8 $evidencePath
$evidence | ForEach-Object { Write-HeyLine $_ }
Write-HeyLine "STAGE verifier-complete"
