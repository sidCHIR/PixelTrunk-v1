# Builds PixelTrunk.msix from the unzipped PixelTrunk folder, for upload to the Microsoft Store (Partner Center).
# Needs the Windows SDK (makeappx.exe). Usage, from this folder:
#   .\build_msix.ps1 -AppFolder .. -Name "12345Siddhesh.PixelTrunk" -Publisher "CN=ABCD-1234-..."
param(
  [Parameter(Mandatory=$true)][string]$AppFolder,
  [Parameter(Mandatory=$true)][string]$Name,
  [Parameter(Mandatory=$true)][string]$Publisher,
  [string]$Out = "PixelTrunk.msix"
)
$ErrorActionPreference = "Stop"
$layout = Join-Path $env:TEMP "pixeltrunk_msix_layout"
if (Test-Path $layout) { Remove-Item $layout -Recurse -Force }
Copy-Item $AppFolder $layout -Recurse
Remove-Item (Join-Path $layout "store") -Recurse -Force -ErrorAction SilentlyContinue
Copy-Item (Join-Path $PSScriptRoot "Assets") (Join-Path $layout "Assets") -Recurse -Force
$manifest = Get-Content (Join-Path $PSScriptRoot "AppxManifest.generated.xml") -Raw
$manifest = $manifest.Replace("REPLACE_WITH_PACKAGE_IDENTITY_NAME", $Name).Replace("REPLACE_WITH_PUBLISHER_CN", $Publisher)
Set-Content -Path (Join-Path $layout "AppxManifest.xml") -Value $manifest -Encoding UTF8
$makeappx = Get-ChildItem "${env:ProgramFiles(x86)}\Windows Kits\10\bin\*\x64\makeappx.exe" | Sort-Object FullName -Descending | Select-Object -First 1
if (-not $makeappx) { throw "makeappx.exe not found: install the Windows SDK (Visual Studio Installer > Individual components > Windows SDK)." }
& $makeappx.FullName pack /d $layout /p $Out /o
Write-Host "Built $Out. Upload it in Partner Center > your app > Packages. The Store signs it for you."
