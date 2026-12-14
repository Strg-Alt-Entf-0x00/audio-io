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
    $useNinjaMingw = $false
    $targetArch = if ($env:PROCESSOR_ARCHITECTURE -eq 'ARM64' -or $env:PROCESSOR_ARCHITEW6432 -eq 'ARM64') { 'ARM64' } else { 'x64' }

    if (-not $Generator) {
        $vsWhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
        $vsInstalled = $false
        if (Test-Path -LiteralPath $vsWhere) {
            $vsPath = & $vsWhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 Microsoft.VisualStudio.Component.VC.Tools.ARM64 -property installationPath 2>$null
            if ($vsPath) { $vsInstalled = $true }
        }
        if (-not $vsInstalled -and (Get-Command ninja -ErrorAction SilentlyContinue)) {
            $clangPrefix = if ($targetArch -eq 'ARM64') { 'aarch64-w64-mingw32' } else { 'x86_64-w64-mingw32' }
            $ccExe = "$clangPrefix-clang.exe"
            $cxxExe = "$clangPrefix-clang++.exe"
            if (-not (Get-Command $cxxExe -ErrorAction SilentlyContinue)) {
                $pkgDir = Get-ChildItem (Join-Path $env:LOCALAPPDATA 'Microsoft\WinGet\Packages\MartinStorsjo.LLVM-MinGW*') -ErrorAction SilentlyContinue |
                    Select-Object -First 1
                if ($pkgDir) {
                    $binDir = Get-ChildItem (Join-Path $pkgDir.FullName '*\bin') -ErrorAction SilentlyContinue |
                        Select-Object -First 1
                    if ($binDir -and (Test-Path (Join-Path $binDir.FullName $cxxExe))) {
                        $env:Path = "$($binDir.FullName);$env:Path"
                    }
                }
            }
            if ((Get-Command $ccExe -ErrorAction SilentlyContinue) -and (Get-Command $cxxExe -ErrorAction SilentlyContinue)) {
                $Generator = 'Ninja'
                $useNinjaMingw = $true
                $configureArguments += @(
                    "-DCMAKE_BUILD_TYPE=$Configuration",
                    "-DCMAKE_C_COMPILER=$ccExe",
                    "-DCMAKE_CXX_COMPILER=$cxxExe"
                )
            }
        }
    }

    if ($Generator) {
        $configureArguments = @('-G', $Generator) + $configureArguments
        if ($Generator -eq 'Ninja' -and -not ($configureArguments -contains "-DCMAKE_BUILD_TYPE=$Configuration")) {
            $configureArguments += "-DCMAKE_BUILD_TYPE=$Configuration"
        }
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

    $parallelJobs = 4
    try {
        $totalRamGb = (Get-CimInstance Win32_ComputerSystem -ErrorAction Stop).TotalPhysicalMemory / 1GB
        if ($totalRamGb -ge 8) {
            $parallelJobs = [Environment]::ProcessorCount
        }
    }
    catch {
        $parallelJobs = 4
    }

    Invoke-LoggedCommand -FilePath 'cmake' -Arguments $configureArguments
    Invoke-LoggedCommand -FilePath 'cmake' -Arguments @(
        '--build', $buildDirectory,
        '--config', $Configuration,
        '--parallel', "$parallelJobs"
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
