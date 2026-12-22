param(
    [string]$Version,
    [string]$Arch,
    [string]$SrcDir,
    [string]$BinDir
)

$ErrorActionPreference = 'Stop'

if (!$Version -or !$Arch -or !$SrcDir -or !$BinDir) {
    Write-Host "Usage: build.ps1 [version] [arch] [aspia_src_dir] [aspia_bin_dir]"
    Write-Host "[version] examples: 2.6.0, 2.6.1, etc"
    Write-Host "[arch] examples: x86, x86_64, arm64, etc"
    Write-Host "[aspia_src_dir] examples: D:\aspia"
    Write-Host "[aspia_bin_dir] examples: D:\aspia_bin\Release"
    exit 1
}

$installerDir = Join-Path ([IO.Path]::GetFullPath($SrcDir)) 'installer\windows'
$BinDir = [IO.Path]::GetFullPath($BinDir).TrimEnd('\')
$candleArch = if ($Arch -eq 'x86_64') { 'x64' } else { $Arch }
$maxProcesses = [Math]::Min([Environment]::ProcessorCount, 16)

# version.wxi reads these variables.
$env:ASPIA_VERSION = $Version
$env:ASPIA_BIN_DIR = $BinDir

$locales = [ordered]@{
    'bg-bg' = 1026; 'cs-cz' = 1029; 'da-dk' = 1030; 'de-de' = 1031; 'el-gr' = 1032; 'es-es' = 1034
    'fr-fr' = 1036; 'he-il' = 1037; 'hu-hu' = 1038; 'it-it' = 1040; 'ja-jp' = 1041; 'ko-kr' = 1042
    'nl-nl' = 1043; 'nb-no' = 1044; 'pl-pl' = 1045; 'pt-br' = 1046; 'pt-pt' = 2070; 'ru-ru' = 1049
    'sv-se' = 1053; 'tr-tr' = 1055; 'uk-ua' = 1058; 'zh-cn' = 2052; 'zh-tw' = 1028
}

# Only the host is supported on 32-bit Windows.
$multilingual = @('host')
$englishOnly = @()
if ($Arch -ne 'x86') {
    $multilingual += 'client'
    $englishOnly += 'router', 'relay'
}
$products = $multilingual + $englishOnly

function Get-PackagePath([string]$Product) {
    "$BinDir\aspia-$Product-$Version-$Arch.msi"
}

function Get-Extensions([string]$Product) {
    '-ext', 'WixUtilExtension', '-ext', 'WixUIExtension'
    if ($multilingual -contains $Product) { '-ext', 'WixFirewallExtension' }
}

function New-Command([string]$Tool, [string[]]$Arguments) {
    $quoted = foreach ($argument in $Arguments) { '"' + ($argument -replace '(\\+)$', '$1$1') + '"' }
    [PSCustomObject]@{ Tool = $Tool; Arguments = $quoted -join ' ' }
}

function New-LightCommand([string]$Product, [string]$Output, [string[]]$Cultures, [string]$Option) {
    $arguments = @('-nologo', '-sval', $Option, '-out', $Output, "-cultures:$($Cultures -join ';')")
    $arguments += Get-Extensions $Product
    foreach ($culture in $Cultures) { $arguments += '-loc', "translations\$Product.$culture.wxl" }
    New-Command 'light' ($arguments + "$BinDir\$Product.wixobj")
}

function Invoke-Parallel([string]$Title, [object[]]$Commands) {
    Write-Host $Title

    $running = @()
    $failed = $false
    $next = 0

    while ($running -or (!$failed -and $next -lt $Commands.Count)) {
        while (!$failed -and $next -lt $Commands.Count -and $running.Count -lt $maxProcesses) {
            $command = $Commands[$next++]
            $info = New-Object Diagnostics.ProcessStartInfo
            $info.FileName = Join-Path $env:WIX "bin\$($command.Tool).exe"
            $info.Arguments = $command.Arguments
            $info.WorkingDirectory = $installerDir
            $info.UseShellExecute = $false
            $info.RedirectStandardOutput = $true
            $info.RedirectStandardError = $true

            $process = [Diagnostics.Process]::Start($info)
            $running += [PSCustomObject]@{
                Process = $process
                Command = $command
                Output = $process.StandardOutput.ReadToEndAsync()
                Errors = $process.StandardError.ReadToEndAsync()
            }
        }

        Start-Sleep -Milliseconds 20

        $finished = @($running | Where-Object { $_.Process.HasExited })
        $running = @($running | Where-Object { $finished -notcontains $_ })
        foreach ($job in $finished) {
            $text = ($job.Output.Result + $job.Errors.Result).Trim()
            if ($text) { Write-Host $text }
            if ($job.Process.ExitCode -ne 0) {
                Write-Host "FAILED ($($job.Process.ExitCode)): $($job.Command.Tool) $($job.Command.Arguments)"
                $failed = $true
            }
        }
    }

    if ($failed) { throw "$Title failed" }
}

function Invoke-Member($Object, [string]$Kind, [string]$Name, [object[]]$Arguments) {
    $Object.GetType().InvokeMember($Name, $Kind, $null, $Object, $Arguments)
}

function Add-Transforms([string]$Product) {
    $msiOpenDatabaseModeTransact = 1
    $msiViewModifyAssign = 3
    $propertyTemplate = 7

    $installer = New-Object -ComObject WindowsInstaller.Installer
    $database = Invoke-Member $installer InvokeMethod OpenDatabase `
        (Get-PackagePath $Product), $msiOpenDatabaseModeTransact
    $view = Invoke-Member $database InvokeMethod OpenView 'SELECT `Name`, `Data` FROM `_Storages`'

    try {
        foreach ($locale in $locales.GetEnumerator()) {
            $record = Invoke-Member $installer InvokeMethod CreateRecord 2
            Invoke-Member $record SetProperty StringData 1, ([string]$locale.Value) | Out-Null
            Invoke-Member $record InvokeMethod SetStream 2, "$BinDir\$Product-$($locale.Key).mst" | Out-Null
            Invoke-Member $view InvokeMethod Execute $record | Out-Null
            Invoke-Member $view InvokeMethod Modify $msiViewModifyAssign, $record | Out-Null
        }

        # Windows Installer uses the transform of a language only if the template contains its LCID.
        $platform = @{ 'x86' = 'Intel'; 'x64' = 'x64'; 'arm64' = 'Arm64' }[$candleArch]
        $languages = (@(1033) + @($locales.Values) + @(0)) -join ','
        $summary = Invoke-Member $database GetProperty SummaryInformation 1
        Invoke-Member $summary SetProperty Property $propertyTemplate, "$platform;$languages" | Out-Null
        Invoke-Member $summary InvokeMethod Persist | Out-Null
        Invoke-Member $database InvokeMethod Commit | Out-Null
    } finally {
        $view, $database | ForEach-Object { [Runtime.InteropServices.Marshal]::ReleaseComObject($_) | Out-Null }
    }
}

function Remove-Packages {
    $packages | Where-Object { Test-Path $_ } | Remove-Item -Force
}

$packages = @($products | ForEach-Object { Get-PackagePath $_ })

try {
    if (!$env:WIX) { throw 'The WIX variable is not set' }
    Remove-Packages

    Invoke-Parallel "Compiling: $($products -join ', ')" @(foreach ($product in $products) {
        $arguments = @('-nologo', '-out', "$BinDir\", '-arch', $candleArch) + (Get-Extensions $product)
        New-Command 'candle' ($arguments + "$product.wxs")
    })

    Invoke-Parallel 'Creating MSI packages' @(foreach ($product in $products) {
        New-LightCommand $product (Get-PackagePath $product) 'en-us' '-dcl:high'
    })

    # torch does not read the cabinets. Thus, the -sl option removes the cabinets from these packages.
    Invoke-Parallel 'Creating MSI packages for the other languages' @(foreach ($product in $multilingual) {
        foreach ($culture in $locales.Keys) {
            New-LightCommand $product "$BinDir\aspia-$product-$culture.msi" $culture, 'en-us' '-sl'
        }
    })

    Invoke-Parallel 'Creating MSI transforms' @(foreach ($product in $multilingual) {
        foreach ($culture in $locales.Keys) {
            New-Command 'torch' '-nologo', '-p', '-t', 'language', (Get-PackagePath $product),
                "$BinDir\aspia-$product-$culture.msi", '-out', "$BinDir\$product-$culture.mst"
        }
    })

    Write-Host 'Integration of transforms'
    $multilingual | ForEach-Object { Add-Transforms $_ }
} catch {
    Write-Host "error: $_"
    Remove-Packages
    exit 1
}

$packages | ForEach-Object { Write-Host "  $_" }
exit 0
