param(
    [string]$Output = 'docs\relatorios\dados\f0-4-wasapi.json',
    [int]$SecondsPerMode = 5,
    [switch]$WithInput
)

$ErrorActionPreference = 'Stop'

if ($SecondsPerMode -lt 2 -or $SecondsPerMode -gt 15) {
    throw "SecondsPerMode deve ficar entre 2 e 15 (limite total de 2 minutos)."
}

$repoRoot = Split-Path -Parent $PSScriptRoot
$minimalExe = Join-Path $repoRoot 'out\wr\probes\audio_probe.exe'
$tracktionExe = Join-Path $repoRoot 'out\te\probes\tracktion_probe.exe'
$outPath = if ([System.IO.Path]::IsPathRooted($Output)) { $Output } else { Join-Path $repoRoot $Output }

if (-not (Test-Path $minimalExe)) {
    throw "Executável não encontrado: $minimalExe. Rode .\build.cmd release antes."
}
if (-not (Test-Path $tracktionExe)) {
    throw "Executável não encontrado: $tracktionExe. Compile o alvo tracktion_probe em out\te antes."
}

$deadline = [DateTime]::UtcNow.AddSeconds(120)

function Invoke-Probe {
    param(
        [string]$ExePath,
        [int]$Seconds
    )
    $remainingMs = [int]($deadline - [DateTime]::UtcNow).TotalMilliseconds
    if ($remainingMs -le 1000) {
        throw "Tempo limite total de 120 s atingido antes de concluir as medições."
    }

    $psi = [System.Diagnostics.ProcessStartInfo]::new()
    $psi.FileName = $ExePath
    $psi.Arguments = if ($WithInput) { "--wasapi $Seconds --with-input" } else { "--wasapi $Seconds" }
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.CreateNoWindow = $true

    $proc = [System.Diagnostics.Process]::Start($psi)
    $stdoutTask = $proc.StandardOutput.ReadToEndAsync()
    $stderrTask = $proc.StandardError.ReadToEndAsync()

    if (-not $proc.WaitForExit($remainingMs)) {
        try { $proc.Kill() } catch {}
        throw "Execução excedeu o tempo limite total de 120 s: $ExePath"
    }

    $stdout = $stdoutTask.GetAwaiter().GetResult().Trim()
    $stderr = $stderrTask.GetAwaiter().GetResult().Trim()
    if (-not $stdout) {
        throw "Saída vazia de $ExePath (exit $($proc.ExitCode)). Stderr: $stderr"
    }
    return @{
        exitCode = $proc.ExitCode
        json     = ($stdout | ConvertFrom-Json)
    }
}

$startedUtc = [DateTime]::UtcNow.ToString('o')
$minimal = Invoke-Probe -ExePath $minimalExe -Seconds $SecondsPerMode
$tracktion = Invoke-Probe -ExePath $tracktionExe -Seconds $SecondsPerMode
$finishedUtc = [DateTime]::UtcNow.ToString('o')

$combined = [ordered]@{
    schema                  = 'deejai.f0-4.wasapi.v1'
    started_utc             = $startedUtc
    finished_utc            = $finishedUtc
    requested_rate_hz       = 48000
    requested_buffer_frames = 256
    seconds_per_mode        = $SecondsPerMode
    max_total_seconds       = 120
    signal_ceiling_dbfs     = -40.91515
    captured_in_ram_only    = $true
    device_names_recorded   = $false
    input_opened            = [bool]$WithInput
    engines                 = [ordered]@{
        minimal   = [ordered]@{
            exit_code = $minimal.exitCode
            result    = $minimal.json
        }
        tracktion = [ordered]@{
            exit_code = $tracktion.exitCode
            result    = $tracktion.json
        }
    }
}

$jsonText = $combined | ConvertTo-Json -Depth 12
if ($jsonText -match '([A-Za-z]:\\Users\\|/home/)') {
    throw "Caminho pessoal detectado no JSON gerado; abortando gravação."
}

$outDir = Split-Path -Parent $outPath
if (-not (Test-Path $outDir)) {
    New-Item -ItemType Directory -Path $outDir -Force | Out-Null
}
[System.IO.File]::WriteAllText($outPath, $jsonText + "`n", [System.Text.UTF8Encoding]::new($false))
Write-Host "Medição WASAPI salva em $Output"
Write-Host "Exit codes: minimal=$($minimal.exitCode) tracktion=$($tracktion.exitCode)"
