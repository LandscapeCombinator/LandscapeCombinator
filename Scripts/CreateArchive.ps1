param (
    [string]$PluginVersion,
    [string]$EngineVersion,
    [string]$UEFolder
)

Set-StrictMode -Version 3

$ErrorActionPreference = 'Stop'

function New-Archive {
    param(
        [string]$Plugin
    )

    Write-Output "Preparing archive for $Plugin plugin"

    $TempFolder = "TEMP_$Plugin"

    if (Test-Path $TempFolder)
    {
        Remove-Item -Force -Recurse $TempFolder
    }

    New-Item -ItemType Directory -Path $TempFolder -Force | Out-Null

    Copy-Item -Path Config -Destination $TempFolder -Force -Recurse
    Copy-Item -Path Content -Destination $TempFolder -Force -Recurse
    if (Test-Path "Resources")
    {
        Copy-Item -Path Resources -Destination $TempFolder -Force -Recurse
    }
    Copy-Item -Path LandscapeCombinator.uplugin -Destination $TempFolder/$Plugin.uplugin -Force

    foreach ($Dependency in $Dependencies[$Plugin])
    {
        Copy-Item -Path "Source/$Dependency" -Destination "$TempFolder/Source/$Dependency" -Force -Recurse
    }
    if (($Dependencies[$Plugin] -contains "LCShaders") -and (Test-Path "Shaders"))
    {
        Copy-Item -Path Shaders -Destination $TempFolder -Force -Recurse
    }

    # Modify uplugin file

    $FullEngineVersion = if ($EngineVersion -match '^\d+\.\d+$') { "$EngineVersion.0" } else { $EngineVersion }
    $PluginDependencies = @($Dependencies[$Plugin])

    $UPluginJson = Get-Content "$TempFolder/$Plugin.uplugin" -Raw | ConvertFrom-Json
    $OrderedUPlugin = [ordered]@{}
    foreach ($Prop in $UPluginJson.PSObject.Properties)
    {
        switch ($Prop.Name)
        {
            "VersionName"
            {
                $OrderedUPlugin["VersionName"] = $PluginVersion
                $OrderedUPlugin["EngineVersion"] = $FullEngineVersion
            }
            "EngineVersion" { }
            "FriendlyName" { $OrderedUPlugin["FriendlyName"] = $Plugin }
            "MarketplaceURL" { $OrderedUPlugin["MarketplaceURL"] = "com.epicgames.launcher://ue/marketplace/product/$($MarketplaceURLs[$Plugin])" }
            "Modules"
            {
                $OrderedUPlugin["Modules"] = if ($Plugin -eq "LandscapeCombinator")
                {
                    [object[]]@($Prop.Value)
                }
                else
                {
                    [object[]]@($Prop.Value | Where-Object { $PluginDependencies -contains $_.Name -or (($PluginDependencies -contains "StraightSkeletonWrapper") -and $_.Name -eq "StraightSkeleton") })
                }
            }
            "Plugins"
            {
                $OrderedUPlugin["Plugins"] = [object[]]@(
                    $Prop.Value | Where-Object {
                        $PluginName = $_.Name
                        if (-not $UEPluginUsers.ContainsKey($PluginName)) { return $true }
                        return @($PluginDependencies | Where-Object { $UEPluginUsers[$PluginName] -contains $_ }).Count -gt 0
                    }
                )
            }
            default { $OrderedUPlugin[$Prop.Name] = $Prop.Value }
        }
    }
    if (-not $OrderedUPlugin.Contains("EngineVersion"))
    {
        $OrderedUPlugin["EngineVersion"] = $FullEngineVersion
    }

    $NewUPlugin = $OrderedUPlugin | ConvertTo-Json -Depth 10
    [IO.File]::WriteAllText((Join-Path (Resolve-Path $TempFolder).Path "$Plugin.uplugin"), $NewUPlugin + "`r`n", [Text.UTF8Encoding]::new($false))


    # GDAL

    if (!$PluginDependencies.Contains("GDALInterface"))
    {
        # Remove GDAL from FilterPlugin.ini for plugins that do not depend on GDAL
        $FilterPlugin = Get-Content "$TempFolder/Config/FilterPlugin.ini" -Raw
        $FilterPlugin = $FilterPlugin -replace ".*ThirdParty.*\n.*\n", ""
        Set-Content "$TempFolder/Config/FilterPlugin.ini" $FilterPlugin
    }
    else
    {
        # Copy ThirdParty/GDAL for plugins that depend on it
        Copy-Item -Path "Source/ThirdParty" -Destination "$TempFolder/Source/ThirdParty" -Force -Recurse
        Get-ChildItem -Path "$TempFolder/Source/ThirdParty/StraightSkeleton" -Directory -Recurse -Force -ErrorAction SilentlyContinue |
            Where-Object { $_.Name -in @("x64", "Tests", ".vs") } |
            ForEach-Object { if (Test-Path -LiteralPath $_.FullName) { Remove-Item -LiteralPath $_.FullName -Recurse -Force } }
    }


    # Remove Examples folder for all plugins except LandscapeCombinator and ImageDownloader

    if ($Plugin -ne "LandscapeCombinator" -and $Plugin -ne "ImageDownloader")
    {
        $FilterPlugin = Get-Content "$TempFolder/Config/FilterPlugin.ini" -Raw
        $FilterPlugin = $FilterPlugin -replace ".*Examples.*\n.*\n", ""
        Set-Content "$TempFolder/Config/FilterPlugin.ini" $FilterPlugin
    }


    # Remove Landscape Combinator UI from Content folder for all plugins except LandscapeCombinator

    if ($Plugin -ne "LandscapeCombinator")
    {
        Remove-Item -Recurse -Force "$TempFolder/Content/UI"
    }

    if ($UEFolder)
    {
        $UPluginPath = Resolve-Path("$TempFolder/$Plugin.uplugin")
        New-Item -ItemType Directory -Path "Package_$Plugin" -Force | Out-Null
        $PackagePath = Resolve-Path("Package_$Plugin")
        Write-Output "UPlugin Path: $UPluginPath"
        Write-Output "Package Path: $PackagePath"
        $SdkFile = Join-Path $UEFolder "Engine\Config\Linux\Linux_SDK.json"
        $SdkMatch = if (Test-Path $SdkFile) { Select-String -Path $SdkFile -Pattern '"MainVersion"\s*:\s*"([^"]+)"' | Select-Object -First 1 }
        $ToolchainsFolder = if ($env:LINUX_MULTIARCH_ROOT) { [IO.Path]::GetDirectoryName($env:LINUX_MULTIARCH_ROOT.TrimEnd('\')) } else { "C:\UnrealToolchains" }
        $SdkVersion = if ($SdkMatch) { $SdkMatch.Matches[0].Groups[1].Value } elseif ($EngineVersion -like "5.3*") { "v22_clang-16.0.6-centos7" }
        $Toolchain = if ($SdkVersion) { Join-Path $ToolchainsFolder $SdkVersion }
        if ($Toolchain -and (Test-Path $Toolchain))
        {
            Write-Output "LINUX_MULTIARCH_ROOT: $Toolchain"
            $env:LINUX_MULTIARCH_ROOT = $Toolchain
        }
        else
        {
            Write-Output "Linux toolchain not found for $UEFolder (expected: $Toolchain), keeping LINUX_MULTIARCH_ROOT=$env:LINUX_MULTIARCH_ROOT"
        }
        # StrictIncludes does not work with UE 5.3
        $StrictIncludes = @(if ($EngineVersion -notlike "5.3*") { "-StrictIncludes" })
        & (Join-Path $UEFolder "Engine\Build\BatchFiles\RunUAT.bat") BuildPlugin -TargetPlatforms=Win64+Linux -Plugin="$UPluginPath" -Package="$PackagePath" -Rocket @StrictIncludes
        if ($LASTEXITCODE -ne 0) { throw "BuildPlugin failed with exit code $LASTEXITCODE" }
        $Attempts = 0
        while ($Attempts -lt 6)
        {
            try
            {
                Remove-Item -Force -Recurse "Package_$Plugin"
                break
            }
            catch
            {
                $Attempts++
                Write-Output "Attempt ${Attempts}: Could not remove Package_$Plugin, waiting 1 second and retrying..."
                Start-Sleep -Seconds 1
            }
        }
        if ($Attempts -ge 5)
        {
            Write-Output "Failed to remove Package_$Plugin"
        }
    }

    Write-Output "Running: 7z -snl a $plugin-v$PluginVersion-UE$EngineVersion.zip $(Resolve-Path "$TempFolder/*" | Select-Object -ExpandProperty Path)"
    & 7z -snl a "$plugin-v$PluginVersion-UE$EngineVersion.zip" (Resolve-Path "$TempFolder/*" | Select-Object -ExpandProperty Path)
    if ($LASTEXITCODE -ne 0) { throw "7z failed with exit code $LASTEXITCODE" }

    Remove-Item -Force -Recurse $TempFolder
}

function Get-Direct-Dependencies {
    param(
        [string]$Module
    )

    $Build = Get-Content Source/$Module/$Module.Build.cs -Raw

    $Dependencies = [regex]::Matches($Build, '"([^"]*)"') | ForEach-Object { $_.Groups[1].Value }
    $Dependencies += $Module;

    return $Dependencies | Where-Object { $Modules -contains $_ }
}

function Update-Transitive {
    param(
        [HashTable]$Graph
    )

    $Changed = $true

    while ($Changed) {
        $Changed = $false
        $UpdatedGraph = @{}

        foreach ($Node in $Graph.Keys) {
            $ReachableNodes = @($Graph[$Node])

            foreach ($Node1 in $Graph[$Node]) {
                foreach ($Node2 in $Graph[$Node1]) {
                    if (!$ReachableNodes.Contains($Node2)) {
                        $Changed = $true;
                        $ReachableNodes += $Node2
                    }
                }
            }

            $UpdatedGraph[$Node] = $ReachableNodes
        }

        $Graph = $UpdatedGraph
    }

    $Graph
}

function Write-Graph {
    param(
        [HashTable]$Graph
    )

    foreach ($Key in $Graph.Keys)
    {
        Write-Output $Key":"

        foreach ($Value in $Graph[$Key])
        {
            Write-Output $Value
        }

        Write-Output "`n"
    }

}


$Modules = Get-ChildItem Source | Select-Object -ExpandProperty Name
$Modules = $Modules | Where-Object { $_ -ne "ThirdParty" }

$DirectDependencies = @{}

foreach($Module in $Modules)
{
    $DirectDependencies.Add($Module, $(Get-Direct-Dependencies($Module)))
}

$Dependencies = Update-Transitive $DirectDependencies
$Dependencies["LandscapeCombinator"] = @($Modules)

$MarketPlaceURLs = @{}
$MarketPlaceURLs.Add("LandscapeCombinator", "675e54fcb72f42db82125d5573d0667e")
$MarketPlaceURLs.Add("ImageDownloader",     "")
$MarketPlaceURLs.Add("BuildingFromSpline",  "64c9fedf0ff44d9ba0137db8721f47b6")
$MarketPlaceURLs.Add("Coordinates",         "11fabe5dcee545338cc6818f5e465bf6")
$MarketPlaceURLs.Add("SplineImporter",      "855af21d9cb040eab2a7810662baae3d")
$MarketPlaceURLs.Add("HeightmapModifier",   "")

$UEPluginUsers = @{}
$UEPluginUsers.Add("EnhancedInput", @("Coordinates"))
$UEPluginUsers.Add("PCG", @("SplineImporter"))
$UEPluginUsers.Add("GeometryScripting", @("BuildingsFromSplines", "LandscapeUtils", "LCWater"))
$UEPluginUsers.Add("Water", @("LCWater"))

Remove-Item -Force -Recurse "*UE$EngineVersion*.zip"

foreach($Plugin in
    @(
        "LandscapeCombinator"
        # "ImageDownloader",
        # "BuildingFromSpline",
        # "SplineImporter",
        # "Coordinates",
        # "HeightmapModifier"
    ))
{
    New-Archive -Plugin $Plugin;
}
