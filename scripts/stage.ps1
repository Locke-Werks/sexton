# Copies the installer payload out of a build tree: Sexton's own binaries and
# data files, the license texts, and the Qt runtime that sexton.exe needs.
param(
    [Parameter(Mandatory = $true)][string]$Build,
    [Parameter(Mandatory = $true)][string]$Stage,
    [Parameter(Mandatory = $true)][string]$QtRoot
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot

if (Test-Path -LiteralPath $Stage) { Remove-Item -LiteralPath $Stage -Recurse -Force }
New-Item -ItemType Directory -Path $Stage | Out-Null

$files = 'sexton.exe', 'sexton-shellhost.exe', 'sexton-elevate.exe', 'sexton-indexd.exe',
         'sexton-7z.dll', '7-Zip-License.txt', 'NanaZip-License.md', 'sexton-names.sxm'
foreach ($f in $files) { Copy-Item -LiteralPath (Join-Path $Build $f) -Destination $Stage }
Copy-Item -LiteralPath (Join-Path $repo 'LICENSE') -Destination $Stage

# Deployed against sexton.exe alone, so nothing a test executable pulled into
# the build tree rides along.
& (Join-Path $QtRoot 'bin\windeployqt.exe') --release --no-translations --no-system-d3d-compiler --no-opengl-sw `
    --qmldir (Join-Path $repo 'src') (Join-Path $Stage 'sexton.exe') | Out-Null
if ($LASTEXITCODE -ne 0) { throw "windeployqt failed: $LASTEXITCODE" }

$all = Get-ChildItem -LiteralPath $Stage -Recurse -File
"staged {0} files, {1:N1} MB" -f $all.Count, (($all | Measure-Object Length -Sum).Sum / 1MB)
