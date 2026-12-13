[CmdletBinding()]
param(
    [ValidateSet('Release', 'Debug')]
    [string]$Configuration = 'Release',
    [string]$Generator,
    [string]$CorpusDirectory
)

$ErrorActionPreference = 'Stop'
$projectRoot = $PSScriptRoot
$buildFolderName = $Configuration.ToLowerInvariant()
$buildDirectory = Join-Path $projectRoot (Join-Path '.builds' $buildFolderName)
$logDirectory = Join-Path $projectRoot '.logs'
$installDirectory = Join-Path $projectRoot '.dist\install'
$packageDirectory = Join-Path $projectRoot '.dist\packages'
if ($Configuration -eq 'Debug') {
    $installDirectory = Join-Path $installDirectory 'debug'
    $packageDirectory = Join-Path $packageDirectory 'debug'
}

$timestamp = Get-Date -Format 'yyyy-MM-dd_HH-mm-ss'
$logName = '{0}_build_CPU.log' -f $timestamp
$script:LogPath = Join-Path $logDirectory $logName
$collisionNumber = 1
while (Test-Path -LiteralPath $script:LogPath) {
    $logName = '{0}_build_CPU_{1:D2}.log' -f $timestamp, $collisionNumber
    $script:LogPath = Join-Path $logDirectory $logName
    $collisionNumber++
}
$script:Utf8NoBom = New-Object System.Text.UTF8Encoding($false)

New-Item -ItemType Directory -Force -Path @(
    $buildDirectory,
    $logDirectory,
    $installDirectory,
    $packageDirectory
) | Out-Null
[System.IO.File]::WriteAllText(
    $script:LogPath,
    "audio-io build: configuration=$Configuration`r`n",
    $script:Utf8NoBom
)

function Write-BuildLog {
    param([string]$Message)

    Write-Host $Message
    [System.IO.File]::AppendAllText(
        $script:LogPath,
        $Message + [Environment]::NewLine,
        $script:Utf8NoBom
    )
}

function Invoke-LoggedCommand {
    param(
        [string]$FilePath,
        [string[]]$Arguments
    )

    Write-BuildLog ('> {0} {1}' -f $FilePath, ($Arguments -join ' '))
    $previousErrorActionPreference = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        & $FilePath @Arguments 2>&1 | ForEach-Object {
            $line = [string]$_
            Write-Host $line
            [System.IO.File]::AppendAllText(
                $script:LogPath,
                $line + [Environment]::NewLine,
                $script:Utf8NoBom
            )
        }
        $exitCode = $LASTEXITCODE
    }
    finally {
        $ErrorActionPreference = $previousErrorActionPreference
    }

    if ($exitCode -ne 0) {
        throw "$FilePath exited with code $exitCode."
    }
}

$exitCode = 0
try {
    $configureArguments = @()
    if ($Generator) {
        $configureArguments += @('-G', $Generator)
    }
    $configureArguments += @(
        '-S', $projectRoot,
        '-B', $buildDirectory,
        "-DCMAKE_INSTALL_PREFIX=$installDirectory",
        '-DAUDIO_IO_BUILD_SHARED=ON',
        '-DAUDIO_IO_BUILD_TESTS=ON',
        '-DAUDIO_IO_BUILD_TOOLS=ON',
        '-DAUDIO_IO_BUILD_EXAMPLES=ON'
    )
    if ($CorpusDirectory) {
        if (-not (Test-Path -LiteralPath $CorpusDirectory -PathType Container)) {
            throw "Corpus directory does not exist: $CorpusDirectory"
        }
        $resolvedCorpusDirectory = (Resolve-Path -LiteralPath $CorpusDirectory).Path
        $configureArguments += "-DAUDIO_IO_CORPUS_DIR=$resolvedCorpusDirectory"
    }

    Invoke-LoggedCommand -FilePath 'cmake' -Arguments $configureArguments
    Invoke-LoggedCommand -FilePath 'cmake' -Arguments @(
        '--build', $buildDirectory,
        '--config', $Configuration,
        '--parallel'
    )
    Invoke-LoggedCommand -FilePath 'ctest' -Arguments @(
        '--test-dir', $buildDirectory,
        '-C', $Configuration,
        '--output-on-failure'
    )
    Invoke-LoggedCommand -FilePath 'cmake' -Arguments @(
        '--install', $buildDirectory,
        '--config', $Configuration,
        '--prefix', $installDirectory
    )
    Invoke-LoggedCommand -FilePath 'cmake' -Arguments @(
        "-DAUDIO_IO_SOURCE_DIR=$projectRoot",
        "-DAUDIO_IO_BUILD_DIR=$buildDirectory",
        "-DAUDIO_IO_CONFIG=$Configuration",
        '-P', (Join-Path $projectRoot 'tests\package_consumer\validate.cmake')
    )
    Invoke-LoggedCommand -FilePath 'cpack' -Arguments @(
        '--config', (Join-Path $buildDirectory 'CPackConfig.cmake'),
        '-C', $Configuration,
        '-B', $packageDirectory
    )

    Write-BuildLog 'Build, tests, installation, package validation, and ZIP packaging completed successfully.'
}
catch {
    Write-BuildLog "ERROR: $_"
    $exitCode = 1
}

exit $exitCode
