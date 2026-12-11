# SPDX-License-Identifier: MIT
<#
.SYNOPSIS
Runs the tests of a plugin built with the Skyrim Test Framework in the game through Mod Organizer 2 and prints the results.

.DESCRIPTION
MO2 and the game must be closed: an open MO2 refuses to run another profile. The tests run in a profile of their own, a copy of -BaseProfile with
-Mod enabled at the top of the mod list, only -Mods enabled besides it if given, and -Esp enabled. The selected profile, and the MO2 plugins turned off for the run, are put back once MO2
has closed (by the next run if MO2 stayed open). The exit code is 0 when every selected test passed.

.PARAMETER MO2
ModOrganizer.exe. A portable instance's ModOrganizer.ini is next to it; otherwise -Instance names a global instance.

.PARAMETER Plugin
The test plugin's DLL name without ".dll", which names its request, its results and its test save.

.PARAMETER Mod
The MO2 mod that holds the test plugin.

.PARAMETER Mods
The mods the test profile enables besides -Mod, by their names in MO2: each run turns the profile's other mods off, for a load order of known
mods. None: the mods that -BaseProfile enabled when the profile was made.

.PARAMETER Tests
Catch2's test specs, as on its command line: a test matches all of them, and one of the alternatives that a comma separates within one; "~" excludes,
"[tag]" matches a tag. None: every test that isn't hidden.

.PARAMETER Save
A save to start from instead of a new game in -Cell.

.PARAMETER Minutes
How long the run may take in the game; the plugin stops it then.

.PARAMETER MemoryLimitGB
The memory the game may commit, in GB. A game that commits more, such as one stuck in a loop that allocates, is stopped before the rest of the
machine runs out of memory.
#>
param(
	[Parameter(Mandatory)] [string]$MO2,
	[string]$Instance = "Skyrim Special Edition",
	[Parameter(Mandatory)] [string]$Plugin,
	[Parameter(Mandatory)] [string]$Mod,
	[string[]]$Mods = @(),
	[string]$Esp,
	[string]$TestProfile = "Skyrim Test Framework",
	[string]$BaseProfile = "Default",
	[string[]]$DisableMO2Plugins = @(),
	[string]$Executable = "skse64_loader",
	[string]$Game = "Skyrim Special Edition",
	[string[]]$Tests = @(),
	[string]$Save,
	[string]$Cell,
	[int]$Minutes = 30,
	[int]$MemoryLimitGB = 24,
	[switch]$Resync,
	[switch]$KeepOpen
)
$ErrorActionPreference = "Stop"

$PortableIni = Join-Path (Split-Path $MO2) "ModOrganizer.ini"
$Ini = if (Test-Path $PortableIni) { $PortableIni } else { Join-Path $env:LOCALAPPDATA "ModOrganizer\$Instance\ModOrganizer.ini" }
$IniText = Get-Content $Ini -Raw
function Get-IniValue([string]$Key) { $match = [regex]::Match($IniText, '(?m)^' + [regex]::Escape($Key) + '=([^\r\n]*)'); if ($match.Success) { $match.Groups[1].Value } }
$Base = Get-IniValue 'base_directory'
if (-not $Base) { $Base = Split-Path $Ini }
function Get-Directory([string]$Key, [string]$Default) {
	$value = Get-IniValue $Key
	if ($value) { return $value.Replace('%BASE_DIR%', $Base) }
	return Join-Path $Base $Default
}
$Profiles = Get-Directory 'profiles_directory' 'profiles'
$ModDirectory = Join-Path (Get-Directory 'mod_directory' 'mods') $Mod
$TestProfileDirectory = Join-Path $Profiles $TestProfile
$MyGames = Join-Path ([Environment]::GetFolderPath("MyDocuments")) "My Games\$Game"
$Logs = Join-Path $MyGames "SKSE"
$Results = Join-Path $Logs "$Plugin.results.json"
$Request = Join-Path $Logs "$Plugin.request.json"
$State = Join-Path $TestProfileDirectory "SkyrimTestFramework.state.json"
$PluginKeys = @($DisableMO2Plugins | ForEach-Object { ($_ -replace ' ', '%20') + '\enabled' })

# Sets the line of a key in MO2's settings, or adds it under [PluginPersistance]; with no line, removes it.
function Set-IniLine([string]$Text, [string]$Key, [string]$Line) {
	$existing = '(?m)^' + [regex]::Escape($Key) + '=[^\r\n]*'
	if ([regex]::IsMatch($Text, $existing)) {
		if ($Line) { return [regex]::Replace($Text, $existing, $Line.Replace('$', '$$')) }
		return [regex]::Replace($Text, $existing + '\r?\n', '')
	}
	if (-not $Line) { return $Text }
	$eol = if ($Text.Contains("`r`n")) { "`r`n" } else { "`n" }
	return $Text.Replace("[PluginPersistance]$eol", "[PluginPersistance]$eol$Line$eol")
}

function Write-Ini([string]$Text) { Set-Content -Path $Ini -Value $Text -NoNewline -Encoding utf8NoBOM }

# Makes sure a plugin list of the profile has $Line: an existing $Disabled line becomes it, or it is added at the end. Read and written as
# Latin-1, which maps every byte to itself, so the file keeps its encoding and line endings.
function Set-PluginLine([string]$File, [string]$Line, [string]$Disabled) {
	$latin1 = [Text.Encoding]::Latin1
	$text = if (Test-Path $File) { $latin1.GetString([IO.File]::ReadAllBytes($File)) } else { "" }
	if (($text -split '\r?\n') -contains $Line) { return }
	$disabledLine = '(?im)^' + [regex]::Escape($Disabled) + '(?=\r?$)'
	if ($Disabled -and [regex]::IsMatch($text, $disabledLine)) {
		$text = [regex]::Replace($text, $disabledLine, $Line.Replace('$', '$$'))
	} else {
		$eol = if ($text.Contains("`n") -and -not $text.Contains("`r`n")) { "`n" } else { "`r`n" }
		if ($text -and -not $text.EndsWith("`n")) { $text += $eol }
		$text += $Line + $eol
	}
	[IO.File]::WriteAllBytes($File, $latin1.GetBytes($text))
}

# Puts MO2's settings back as they were before the last run, once MO2 is closed.
function Restore-Settings {
	if (-not (Test-Path $State) -or (Get-Process -Name ModOrganizer -ErrorAction SilentlyContinue)) { return }
	$saved = Get-Content $State -Raw | ConvertFrom-Json
	$text = Get-Content $Ini -Raw
	$restored = Set-IniLine $text 'selected_profile' $saved.selected
	foreach ($setting in $saved.plugins) { $restored = Set-IniLine $restored $setting.key $setting.line }
	if ($restored -ne $text) { Write-Ini $restored }
	Remove-Item $State
}

if (Get-Process -Name ModOrganizer, SkyrimSE -ErrorAction SilentlyContinue) {
	Write-Output "MO2 or the game is running: close them first."
	exit 2
}
Restore-Settings
if (-not (Test-Path (Join-Path $ModDirectory "SKSE\Plugins\$Plugin.dll"))) {
	Write-Output "$Plugin.dll isn't in the mod '$Mod': build and deploy it first."
	exit 2
}

if ($Resync -and (Test-Path $TestProfileDirectory)) {
	Remove-Item -Recurse -Force $TestProfileDirectory
}
if (-not (Test-Path $TestProfileDirectory)) {
	Copy-Item -Recurse (Join-Path $Profiles $BaseProfile) $TestProfileDirectory
	Write-Output "Made the profile '$TestProfile' from '$BaseProfile'."
}
$ModList = Join-Path $TestProfileDirectory "modlist.txt"
$lines = @(Get-Content $ModList | Where-Object { $_ -ne "+$Mod" -and $_ -ne "-$Mod" })
$comments = @($lines | Where-Object { $_ -match '^#' })
$entries = @($lines | Where-Object { $_ -notmatch '^#' })
if ($Mods) {
	# A line is "+name" or "-name"; separators keep their state, and the game's own files ("*name") are always on.
	$names = @($entries | Where-Object { $_ -match '^[+-](.+)$' } | ForEach-Object { $Matches[1] })
	$missing = @($Mods | Where-Object { $names -notcontains $_ })
	if ($missing.Count) {
		Write-Output "The profile '$TestProfile' has no mod $($missing -join ', ')."
		exit 2
	}
	$entries = @($entries | ForEach-Object {
		if ($_ -notmatch '^[+-](.+)$' -or $Matches[1].EndsWith('_separator')) { $_ }
		elseif ($Mods -contains $Matches[1]) { "+" + $Matches[1] }
		else { "-" + $Matches[1] }
	})
}
Set-Content -Path $ModList -Value ($comments + "+$Mod" + $entries) -Encoding utf8NoBOM
if ($Esp) {
	Set-PluginLine (Join-Path $TestProfileDirectory "plugins.txt") "*$Esp" $Esp
	Set-PluginLine (Join-Path $TestProfileDirectory "loadorder.txt") $Esp ""
}

# MO2's settings for the run, the ones before it kept.
$text = Get-Content $Ini -Raw
@{
	selected = [regex]::Match($text, '(?m)^selected_profile=[^\r\n]*').Value
	plugins = @($PluginKeys | ForEach-Object { @{ key = $_; line = [regex]::Match($text, '(?m)^' + [regex]::Escape($_) + '=[^\r\n]*').Value } })
} | ConvertTo-Json -Depth 3 | Set-Content -Path $State -Encoding utf8NoBOM
foreach ($key in $PluginKeys) { $text = Set-IniLine $text $key "$key=false" }
Write-Ini $text

Remove-Item $Results, "$Results.tmp" -ErrorAction SilentlyContinue
$requested = [ordered]@{ quit = -not $KeepOpen; minutes = $Minutes; tests = @($Tests | Where-Object { $_ }) }
if ($Save) { $requested.save = $Save -replace '\.ess$', '' }
if ($Cell) { $requested.cell = $Cell }
$requested | ConvertTo-Json | Set-Content -Path $Request -Encoding utf8NoBOM

function Read-Results { try { Get-Content $Results -Raw -ErrorAction Stop | ConvertFrom-Json } catch { $null } }

$started = Get-Date
Start-Process -FilePath $MO2 -WorkingDirectory (Split-Path $MO2) -ArgumentList "-p `"$TestProfile`" run -e $Executable" | Out-Null
Write-Output "Started the game in '$TestProfile' at $($started.ToString('HH:mm:ss')); waiting for the results."

$deadline = $started.AddMinutes($Minutes + 5)
$seenGame = $false
$peakMemory = [long]0
while ((Get-Date) -lt $deadline) {
	Start-Sleep -Seconds 2
	if ((Read-Results).finished) { break }
	$running = Get-Process -Name SkyrimSE -ErrorAction SilentlyContinue
	if ($running) {
		$seenGame = $true
		$committed = ($running | Measure-Object -Property PrivateMemorySize64 -Sum).Sum
		$peakMemory = [Math]::Max($peakMemory, $committed)
		if ($committed -gt $MemoryLimitGB * 1GB) {
			$running | Stop-Process -Force
			Write-Output ("The game committed {0:N1} GB, more than -MemoryLimitGB {1}: stopped it." -f ($committed / 1GB), $MemoryLimitGB)
			break
		}
	}
	elseif ($seenGame) { Start-Sleep -Seconds 5; break }  # the game ended before the run
	elseif ((Get-Date) -gt $started.AddMinutes(3)) { Write-Output "The game didn't start within 3 minutes."; break }
}
if ($peakMemory) { Write-Output ("The game committed at most {0:N1} GB." -f ($peakMemory / 1GB)) }

if (-not $KeepOpen) {
	$end = (Get-Date).AddMinutes(2)
	while ((Get-Process -Name SkyrimSE -ErrorAction SilentlyContinue) -and (Get-Date) -lt $end) { Start-Sleep -Seconds 2 }
	Get-Process -Name SkyrimSE -ErrorAction SilentlyContinue | Stop-Process -Force
	$end = (Get-Date).AddMinutes(2)
	while ((Get-Process -Name ModOrganizer -ErrorAction SilentlyContinue) -and (Get-Date) -lt $end) { Start-Sleep -Seconds 2 }
	Restore-Settings
}
if (Test-Path $State) { Write-Output "MO2 is still open: its settings are put back by the next run of this script, or by closing MO2 and running it." }
# The plugin deletes its test save once loaded; one is left only if the game ended in between.
$leftovers = @("ess", "skse" | ForEach-Object { Join-Path $MyGames "Saves\$Plugin.$_" } | Where-Object { Test-Path $_ })
if ($leftovers.Count -and -not (Get-Process -Name SkyrimSE -ErrorAction SilentlyContinue)) {
	Remove-Item $leftovers
	Write-Output "Deleted the test save the run left: $($leftovers -join ', ')"
}

$results = Read-Results
if (-not $results -or -not $results.finished) {
	Write-Output "The run didn't finish."
	$crash = Get-ChildItem $Logs -Filter "crash-*.log" | Where-Object { $_.LastWriteTime -gt $started } | Sort-Object LastWriteTime | Select-Object -Last 1
	if ($crash) { Write-Output "The game crashed: $($crash.FullName)" }
	$log = Join-Path $Logs "$Plugin.log"
	if (Test-Path $log) { Write-Output "--- $Plugin.log"; Get-Content $log -Tail 30 }
}
if ($results) {
	$stopped = if ($results.stopped) { " (stopped: $($results.stopped))" } else { "" }
	Write-Output ("{0} tests passed, {1} failed, {2} skipped, {3} not run; {4} checks passed, {5} failed{6}; in {7:N1} minutes" -f $results.passed,
		$results.failed, $results.skipped, $results.notRun, $results.checksPassed, $results.checksFailed, $stopped, ((Get-Date) - $started).TotalMinutes)
	foreach ($test in $results.tests) {
		$tags = ($test.tags | ForEach-Object { "[$_]" }) -join ''
		Write-Output ("{0} {1} {2} ({3})" -f $test.status.ToUpper(), $test.name, $tags, $test.source)
		foreach ($check in $test.checks) {
			$mark = if ($check.passed) { "PASS" } else { "FAIL" }
			$value = if ($check.value) { " = " + ($check.value -replace '\s*\r?\n\s*', ' ') } else { "" }
			$about = @($check.context) + @($check.message) | Where-Object { $_ } | ForEach-Object { $_.Trim() }
			$detail = if ($about) { " ($($about -join '; '))" } else { "" }
			Write-Output "    $mark $($check.check)$value$detail $($check.source)"
		}
	}
}
$ran = $results -and $results.finished -and -not $results.stopped -and $results.failed -eq 0 -and
	-not ($results.tests | Where-Object { $_.status -in "pending", "running" })
exit ($(if ($ran) { 0 } else { 1 }))
