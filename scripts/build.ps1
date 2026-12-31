[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
Set-Location (Split-Path -Parent $PSScriptRoot)

$sdkUrl = 'https://www.foobar2000.org/downloads/SDK-2026-12-03.7z'
$sdkSha = '76c028ca824ef3ffd8f1339ea98c9cceebfce7f47aa5416ae0cdee7277e26150'
$archive = Join-Path (Get-Location) '.sdk-download/SDK-2026-12-03.7z'
New-Item -ItemType Directory -Force (Split-Path -Parent $archive) | Out-Null
if (-not (Test-Path $archive)) {
    Invoke-WebRequest -UseBasicParsing -Uri $sdkUrl -OutFile $archive
}
if ((Get-FileHash -Algorithm SHA256 $archive).Hash -ne $sdkSha) {
    throw 'SDK archive SHA-256 mismatch. Remove the cached archive before retrying.'
}

$sevenZip = (Get-Command 7z.exe -ErrorAction SilentlyContinue).Source
if (-not $sevenZip) { $sevenZip = Join-Path $env:ProgramFiles '7-Zip/7z.exe' }
if (-not (Test-Path $sevenZip)) { throw '7-Zip is required.' }
& $sevenZip x $archive "-o$(Join-Path (Get-Location) 'sdk')" -y
if ($LASTEXITCODE -ne 0) { throw 'SDK extraction failed.' }
if (-not (Test-Path 'sdk/foobar2000/SDK/foobar2000_SDK.vcxproj')) {
    throw 'Unexpected SDK directory structure.'
}

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$msbuild = & $vswhere -latest -products '*' -version '[17.0,18.0)' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -find 'MSBuild/Current/Bin/amd64/MSBuild.exe' | Select-Object -First 1
if (-not $msbuild) { throw 'Visual Studio 2022 with C++ tools and MSBuild was not found.' }

foreach ($platform in @('Win32', 'x64')) {
    & $msbuild 'tests/reverse_pcm_tests.vcxproj' /m /t:Build /p:Configuration=Release "/p:Platform=$platform" /verbosity:minimal
    if ($LASTEXITCODE -ne 0) { throw "PCM tests failed to compile for $platform." }
    & (Join-Path (Get-Location) "build/tests/$platform/Release/reverse_pcm_tests.exe")
    if ($LASTEXITCODE -ne 0) { throw "PCM tests failed for $platform." }

    & $msbuild 'foo_reverser.vcxproj' /m /t:Build /p:Configuration=Release "/p:Platform=$platform" /verbosity:minimal
    if ($LASTEXITCODE -ne 0) { throw "MSBuild failed for $platform." }
}
& python -m unittest discover -s tests -p test_package.py
if ($LASTEXITCODE -ne 0) { throw 'Packaging tests failed.' }
& python 'scripts/package.py'
if ($LASTEXITCODE -ne 0) { throw 'Packaging failed.' }
