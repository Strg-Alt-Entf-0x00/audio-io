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
$logName = '{0}_build.log' -f $timestamp
$script:LogPath = Join-Path $logDirectory $logName
$collisionNumber = 1
while (Test-Path -LiteralPath $script:LogPath) {
    $logName = '{0}_build_{1:D2}.log' -f $timestamp, $collisionNumber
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
    '',
    $script:Utf8NoBom
)

function Write-BuildLog {
    param(
        [string]$Message,
        [string]$Level = 'INFO ',
        [string]$Stage = $script:BuildStage
    )
    $now = [DateTimeOffset]::Now
    $line = '[' + $now.ToString('yyyy-MM-dd') + '] [' +
        $now.ToString('HH:mm:ss.fffzzz') + "] [$Level] [$Stage] $Message"
    Write-Host $Message
    [System.IO.File]::AppendAllText(
        $script:LogPath,
        $line + [Environment]::NewLine,
        $script:Utf8NoBom
    )
}

function Get-NormalizedCMakePath {
    param([string]$Path)

    return [System.IO.Path]::GetFullPath($Path).TrimEnd([char[]]@('\', '/'))
}

function Repair-StaleCMakeBuildDirectory {
    param(
        [string[]]$Arguments,
        [string]$Stage
    )

    $buildDirectoryArgument = $null
    $sourceDirectoryArgument = $PSScriptRoot
    for ($index = 0; $index -lt ($Arguments.Count - 1); $index++) {
        if ($Arguments[$index] -ieq '-B') {
            $buildDirectoryArgument = $Arguments[$index + 1]
        }
        elseif ($Arguments[$index] -ieq '-S') {
            $sourceDirectoryArgument = $Arguments[$index + 1]
        }
    }
    if (-not $buildDirectoryArgument) {
        return
    }

    $buildDirectoryPath = Get-NormalizedCMakePath $buildDirectoryArgument
    $sourceDirectoryPath = Get-NormalizedCMakePath $sourceDirectoryArgument
    $projectRootPath = Get-NormalizedCMakePath $PSScriptRoot
    $projectPrefix = $projectRootPath + [System.IO.Path]::DirectorySeparatorChar
    if (-not $buildDirectoryPath.StartsWith($projectPrefix, [StringComparison]::OrdinalIgnoreCase)) {
        throw "Refusing to repair CMake cache outside the project: $buildDirectoryPath"
    }

    $cachePath = Join-Path $buildDirectoryPath 'CMakeCache.txt'
    if (-not (Test-Path -LiteralPath $cachePath -PathType Leaf)) {
        return
    }

    $cacheLines = Get-Content -LiteralPath $cachePath -ErrorAction Stop
    $sourceEntry = $cacheLines | Where-Object { $_ -match '^CMAKE_HOME_DIRECTORY:INTERNAL=' } | Select-Object -First 1
    $buildEntry = $cacheLines | Where-Object { $_ -match '^CMAKE_CACHEFILE_DIR:INTERNAL=' } | Select-Object -First 1
    $cachedSource = if ($sourceEntry) { $sourceEntry -replace '^CMAKE_HOME_DIRECTORY:INTERNAL=', '' } else { '' }
    $cachedBuild = if ($buildEntry) { $buildEntry -replace '^CMAKE_CACHEFILE_DIR:INTERNAL=', '' } else { '' }
    $sourceMismatch = $cachedSource -and ((Get-NormalizedCMakePath $cachedSource) -ne $sourceDirectoryPath)
    $buildMismatch = $cachedBuild -and ((Get-NormalizedCMakePath $cachedBuild) -ne $buildDirectoryPath)

    if ($sourceMismatch -or $buildMismatch) {
        Write-BuildLog -Message "Stale CMake cache detected (source='$cachedSource', build='$cachedBuild'); recreating generated build directory '$buildDirectoryPath'." -Level 'WARN ' -Stage $Stage
        Remove-Item -LiteralPath $buildDirectoryPath -Recurse -Force -ErrorAction Stop
    }
}

function Invoke-LoggedCommand {
    param(
        [string]$FilePath,
        [string[]]$Arguments,
        [string]$Stage
    )

    if (-not $Stage) {
        $Stage = if ($FilePath -match 'ctest') { 'test' }
            elseif ($FilePath -match 'cpack') { 'package' }
            elseif ($Arguments -contains '--install') { 'install' }
            elseif ($Arguments -contains '--build') { 'compile' }
            else { 'cmake' }
    }
    $script:BuildStage = $Stage
    if ([System.IO.Path]::GetFileNameWithoutExtension($FilePath) -ieq 'cmake' -and $Arguments -contains '-B') {
        Repair-StaleCMakeBuildDirectory -Arguments $Arguments -Stage $Stage
    }
    Write-BuildLog -Message ('> {0} {1}' -f $FilePath, ($Arguments -join ' ')) -Stage $Stage
    $previousErrorActionPreference = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        & $FilePath @Arguments 2>&1 | ForEach-Object {
            $line = [string]$_
            $level = 'INFO '
            if ($line -match '(?i)(CMake Error|fatal error|errors while running CTest|error [A-Z]+\d+)') {
                $level = 'ERROR'
            }
            elseif ($line -match '(?i)(CMake Warning|warning [A-Z]+\d+)') {
                $level = 'WARN '
            }
            Write-BuildLog -Message $line -Level $level -Stage $Stage
        }
        $exitCode = $LASTEXITCODE
    }
    finally {
        $ErrorActionPreference = $previousErrorActionPreference
    }

    if ($exitCode -ne 0) {
        throw "$FilePath exited with code $exitCode."
    }
    Write-BuildLog -Message "Command completed successfully [exit=0]" -Level 'SUCCESS' -Stage $Stage
}

$exitCode = 0
$script:BuildStage = 'build'
Write-BuildLog -Message "audio-io build started; configuration=$Configuration; log=$script:LogPath" -Level 'START' -Stage 'build'
try {
    $configureArguments = @()
    $useNinjaMingw = $false
    $targetArch = if ($env:PROCESSOR_ARCHITECTURE -eq 'ARM64' -or $env:PROCESSOR_ARCHITEW6432 -eq 'ARM64') { 'ARM64' } else { 'x64' }

    if (-not $Generator) {
        $vsWhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
        $vsInstalled = $false
        if (Test-Path -LiteralPath $vsWhere) {
            $requiredVcTools = if ($targetArch -eq 'ARM64') {
                'Microsoft.VisualStudio.Component.VC.Tools.ARM64'
            } else {
                'Microsoft.VisualStudio.Component.VC.Tools.x86.x64'
            }
            $vsPath = & $vsWhere -latest -products * -requires $requiredVcTools -property installationPath 2>$null
            if (-not $vsPath) {
                $vsPath = & $vsWhere -latest -products * -requiresAny -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 Microsoft.VisualStudio.Component.VC.Tools.ARM64 -property installationPath 2>$null
            }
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

    Write-BuildLog -Message 'Build, tests, installation, package validation, and ZIP packaging completed successfully.' -Level 'SUCCESS' -Stage 'build'
}
catch {
    Write-BuildLog -Message $_.Exception.Message -Level 'ERROR' -Stage $script:BuildStage
    Write-BuildLog -Message 'Build finished with failure [exit=1]' -Level 'FAILED' -Stage 'build'
    $exitCode = 1
}

exit $exitCode
