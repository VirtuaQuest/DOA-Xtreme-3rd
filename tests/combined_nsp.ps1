# Run with powershell -NoProfile -File tests\combined_nsp.ps1. No game files or keys needed.
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\..\setup\SetupCore.ps1"
$Root = Join-Path ([IO.Path]::GetTempPath()) ([guid]::NewGuid().ToString())
$keys = Join-Path $Root 'placeholder'
$base = "a.nca program id $GameId s1:romfs"
$patch = "b.nca program id $GameId version 393216 s1:romfs(patch)"
$dlc = 1..55 | ForEach-Object { 'd.nca publicdata id 01009cc00c97d{0:x3} s0:romfs' -f $_ }
$bundle = 'single [v1] (combined).nsp'
$listing = @{}
$calls = [ordered]@{}
$details = New-Object Collections.ArrayList

function Send-Message($Kind, $Text) {
    if ($Kind -eq 'DETAIL') { [void]$details.Add($Text) }
}
function Invoke-Tool($Exe, $Arguments, $Environment, $OnLine) {
    $name = [IO.Path]::GetFileName($Arguments[3])
    if ($Arguments -contains '--list') {
        foreach ($entry in $listing[$name]) { & $OnLine $entry }
    } else {
        $calls.Add($name, $Arguments[6..($Arguments.Count - 1)])
        foreach ($id in $Arguments) {
            if ($id -match $DlcIdPattern) { & $OnLine "d.nca publicdata id $id" }
        }
    }
    return 0
}
function Check-Setup($inputPath) {
    $calls.Clear()
    $details.Clear()
    foreach ($name in $listing.Keys) { [IO.File]::WriteAllText((Join-Path $Root $name), '') }
    # Same serialization boundary as the setup window's background thread.
    $scan = Get-GameFiles $inputPath $keys | ConvertTo-Json -Depth 4 | ConvertFrom-Json
    Invoke-Extract $scan $keys
    if (-not (Test-ExtractedFrom $scan)) { throw 'Extraction stamp mismatch' }
    return $scan
}

try {
    [void][IO.Directory]::CreateDirectory((Join-Path $Root 'extracted\exefs'))
    [IO.File]::WriteAllText((Join-Path $Root 'extracted\exefs\main'), '')
    [IO.File]::WriteAllText($keys, 'header_key =')
    $listing[$bundle] = $dlc + @($patch, $base)
    $scan = Check-Setup (Join-Path $Root $bundle)
    if ($scan.Base -ne $scan.Update -or $scan.UpdateVersion -ne 393216 -or $scan.Dlc.Count -ne 55 -or
        $calls.Count -ne 1 -or $calls[$bundle].Count -ne 57 -or $calls[$bundle][1] -ne $GameId -or
        $details[-1] -ne 'DLC 55 of 55' -or (Get-FilesStamp $scan) -ne "$bundle|0") { throw 'Combined NSP' }

    $listing['newer.nsp'] = @($patch.Replace('393216', '400000'))
    $listing['duplicate.nsp'] = @($dlc[0])
    $listing['other.nsp'] = @('x.nca program id 01009cc00c97c001 s1:romfs')
    $scan = Check-Setup $Root
    if ($scan.Duplicates -ne 2 -or $scan.Other.Count -ne 1 -or $calls.Count -ne 3 -or
        $calls['newer.nsp'][-1] -ne $scan.Base -or $calls[$bundle] -contains $GameId -or
        $details.Count -ne 55) { throw 'Mixed folder' }

    $listing.Clear()
    Get-ChildItem -LiteralPath $Root -Filter '*.nsp' | Remove-Item
    $listing['base.nsp'] = @($base)
    $listing['patch.nsp'] = @($patch)
    $listing['dlc.nsp'] = @($dlc[0])
    $scan = Check-Setup $Root
    if ($calls.Count -ne 2 -or $calls['patch.nsp'][-2] -ne '--base' -or $calls['patch.nsp'][-1] -ne $scan.Base -or
        $calls['dlc.nsp'][1] -ne '01009cc00c97d001') { throw 'Separate NSPs' }
    'Setup tests passed'
} finally {
    if ((Split-Path -Parent $Root) -eq [IO.Path]::GetTempPath().TrimEnd('\') -and
        (Split-Path -Leaf $Root) -match '^[0-9a-f-]{36}$') { Remove-Item -LiteralPath $Root -Recurse -Force }
}
