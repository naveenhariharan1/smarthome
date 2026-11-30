# Requires Flutter, Python, JDK and Android SDK installed; no secrets needed.
$ErrorActionPreference = 'Stop'
function Invoke-Checked($program, $arguments) {
    & $program @arguments
    if ($LASTEXITCODE -ne 0) { throw "$program failed (exit $LASTEXITCODE)" }
}
Push-Location $PSScriptRoot
try {
    Invoke-Checked flutter @('doctor','-v')
    Invoke-Checked python @('mobile/bootstrap.py','--android-only')
    Push-Location mobile
    try {
        Invoke-Checked flutter @('analyze','--no-fatal-infos','--no-fatal-warnings')
        Invoke-Checked flutter @('test')
        Invoke-Checked flutter @('build','apk','--debug')
        $apk = 'build/app/outputs/flutter-apk/app-debug.apk'
        if (!(Test-Path $apk)) { throw 'APK missing' }
        New-Item -ItemType Directory -Force ../dist | Out-Null
        Copy-Item $apk ../dist/SmartHome-test.apk -Force
    } finally { Pop-Location }
    Write-Host "APK: $PSScriptRoot\dist\SmartHome-test.apk"
} finally { Pop-Location }
