param (
    [string]$PluginVersion,
    [string[]]$EngineVersions,
    [switch]$SkipExisting
)

Set-StrictMode -Version 3

$ErrorActionPreference = 'Stop'

$Engines = @{}

if (Test-Path "HKLM:\SOFTWARE\EpicGames\Unreal Engine")
{
    foreach ($Key in Get-ChildItem "HKLM:\SOFTWARE\EpicGames\Unreal Engine")
    {
        if ($Key.PSChildName -match '^\d+\.\d+$')
        {
            $Dir = (Get-ItemProperty $Key.PSPath -Name InstalledDirectory -ErrorAction SilentlyContinue).InstalledDirectory
            if ($Dir -and (Test-Path (Join-Path $Dir "Engine\Build\BatchFiles\RunUAT.bat")))
            {
                $Engines[$Key.PSChildName] = $Dir
            }
        }
    }
}

if (Test-Path "HKCU:\Software\Epic Games\Unreal Engine\Builds")
{
    $Builds = Get-ItemProperty "HKCU:\Software\Epic Games\Unreal Engine\Builds"
    foreach ($Prop in $Builds.PSObject.Properties)
    {
        if ($Prop.Name -match '^\d+\.\d+$' -and -not $Engines.ContainsKey($Prop.Name))
        {
            $Dir = $Prop.Value
            if ($Dir -and (Test-Path (Join-Path $Dir "Engine\Build\BatchFiles\RunUAT.bat")))
            {
                $Engines[$Prop.Name] = $Dir
            }
        }
    }
}

foreach ($EngineVersion in ($Engines.Keys | Sort-Object { [version]$_ }))
{
    if ($EngineVersions -and $EngineVersions -notcontains $EngineVersion) { continue }
    if ($SkipExisting -and (Test-Path "*-v$PluginVersion-UE$EngineVersion.zip")) { Write-Output "=== Skipping UE $EngineVersion (archive exists)"; continue }
    Write-Output "=== $PluginVersion for UE $EngineVersion"

    $global:LASTEXITCODE = 0
    & "$PSScriptRoot\CreateArchive.ps1" -PluginVersion $PluginVersion -EngineVersion $EngineVersion -UEFolder $Engines[$EngineVersion]
    if ($LASTEXITCODE) { throw "CreateArchive failed for UE $EngineVersion" }
}
