# SPDX-License-Identifier: GPL-3.0-or-later
<#
.SYNOPSIS
Refuses what must never get into this public repository: game files, mods, large files, paths of somebody's PC, account ids.
.DESCRIPTION
Without a switch it checks the files of the working folder that git does not ignore.
-Staged checks what the next commit would add, -History everything that was ever committed.
It names file and line, but never prints what it found: the output can be public.
#>
param(
	[switch]$Staged,
	[switch]$History,
	[string]$Repository
)

$ErrorActionPreference = 'Stop'
if (-not $Repository) { $Repository = Split-Path $PSScriptRoot }
$Repository = (Resolve-Path -LiteralPath $Repository).ProviderPath.TrimEnd('\')

# a list of what is allowed: game files and mods come in too many types to name them all
$text_types = '.c', '.cmake', '.cpp', '.h', '.json', '.manifest', '.md', '.ps1', '.py', '.rc', '.txt', '.yml'
$text_names = '.gitattributes', '.gitignore', '.gitmodules', 'LICENSE', 'pre-commit'
$binary_files = 'assets/rt_meshtool.ico', 'assets/rt_meshtool.png', 'assets/preview_shenhe.png', 'assets/preview_aether.png'
$largest = 200KB
$larger_files = @{ 'external/miniz/miniz_zip.c' = 210KB }

$text_rules = [ordered]@{
	'a path with a drive letter' = [regex]'(?<![A-Za-z0-9%])[A-Za-z]:[\\/]+[A-Za-z0-9_.%$(-]'
	'a path of a user folder'    = [regex]'(?i)\\[u]sers\\|(?<![\w.])(/[a-z])?/[u]sers/' # [u]: this line has to pass itself
	'a long number'              = [regex]'[0-9]{9}'
}
$harmless_numbers = [regex]'(?i)\b(0x[0-9a-f'']+[ul]*|[0-9a-f]{40}|[0-9a-f]{64})\b' # constants and hashes

$problems = New-Object System.Collections.Generic.List[string]

function Start-Git([string]$arguments, [bool]$with_input) {
	$start = New-Object System.Diagnostics.ProcessStartInfo 'git', "-C `"$Repository`" $arguments"
	$start.UseShellExecute = $false
	$start.RedirectStandardOutput = $true
	$start.RedirectStandardInput = $with_input
	$start.StandardOutputEncoding = [Text.Encoding]::UTF8
	[System.Diagnostics.Process]::Start($start)
}

function Read-Git([string]$arguments) {
	$git = Start-Git $arguments $false
	$text = $git.StandardOutput.ReadToEnd()
	$git.WaitForExit()
	if ($git.ExitCode) { throw "git $arguments failed" }
	$text
}

function Test-Text([string]$name, [string]$text) {
	$line = 0
	foreach ($content in $text.Split("`n")) {
		++$line
		foreach ($rule in $text_rules.GetEnumerator()) {
			$tested = if ($rule.Key -eq 'a long number') { $harmless_numbers.Replace($content, ' ') } else { $content }
			if ($rule.Value.IsMatch($tested)) { $problems.Add("${name}:${line}: $($rule.Key)") }
		}
	}
}

function Test-File([string]$name, [byte[]]$bytes, [string]$blob) {
	$leaf = $name.Substring($name.LastIndexOf('/') + 1)
	$type = [IO.Path]::GetExtension($leaf).ToLowerInvariant()
	$most = if ($larger_files.ContainsKey($name)) { $larger_files[$name] } else { $largest }
	if ($bytes.Length -gt $most) { $problems.Add("${name}: larger than $($most / 1KB) KB") }
	if ($binary_files -ccontains $name) { return }
	# only the original beach preview from 4a74788
	if ($History -and $name -ceq 'assets/preview_beach.png' -and $blob -ceq '88c2d1c7b5f6fd4272fbd086806d04b66f5f4193') { return }
	if ($text_types -notcontains $type -and $text_names -cnotcontains $leaf) {
		$problems.Add("${name}: this type of file is not on the list in tools/guard.ps1")
		return
	}
	# a game file with a harmless name
	if ([Array]::IndexOf($bytes, [byte]0) -ge 0) {
		$problems.Add("${name}: not a text file")
		return
	}
	Test-Text $name ([Text.Encoding]::UTF8.GetString($bytes))
}

function Test-Mail([string]$name, [string]$mail) {
	if ($mail -notmatch '@users\.noreply\.github\.com$' -and $mail -ne 'noreply@github.com') {
		$problems.Add("${name}: the mail address is not a noreply address of GitHub")
	}
}

# the files in the output of a git command with --raw --no-abbrev -z
function Test-Changes([string]$arguments) {
	$changes = [regex]::Matches((Read-Git $arguments), ':[0-7]+ ([0-7]+) [0-9a-f]+ ([0-9a-f]+) [A-Z]\0([^\0]+)\0')
	$seen = New-Object System.Collections.Generic.HashSet[string]
	$git = Start-Git 'cat-file --batch' $true
	$requests = $git.StandardInput.BaseStream
	$answers = $git.StandardOutput.BaseStream

	function Read-Answer([string]$id) {
		$request = [Text.Encoding]::ASCII.GetBytes("$id`n")
		$requests.Write($request, 0, $request.Length)
		$requests.Flush()
		$header = New-Object Text.StringBuilder
		while (($next = $answers.ReadByte()) -ne 10) {
			if ($next -lt 0) { throw 'git cat-file ended too early' }
			[void]$header.Append([char]$next)
		}
		$header.ToString()
	}

	[void](Read-Answer '') # windows powershell can put a byte order mark before the first request
	foreach ($change in $changes) {
		$mode, $id, $name = $change.Groups[1].Value, $change.Groups[2].Value, $change.Groups[3].Value
		if ($mode -eq '000000' -or $mode -eq '160000' -or -not $seen.Add("$id $name")) { continue } # deleted, submodule
		$header = Read-Answer $id
		if ($header -notmatch ' blob (\d+)$') { throw "git cat-file has no file for $name" }
		$bytes = New-Object byte[] ([int]$Matches[1] + 1) # and a line feed
		for ($done = 0; $done -lt $bytes.Length; $done += $count) {
			$count = $answers.Read($bytes, $done, $bytes.Length - $done)
			if ($count -le 0) { throw 'git cat-file ended too early' }
		}
		[Array]::Resize([ref]$bytes, $bytes.Length - 1)
		Test-File $name $bytes $id
	}
	$git.StandardInput.Close()
	$git.WaitForExit()
	$seen.Count
}

if ($History) {
	if ((Read-Git 'rev-parse --is-shallow-repository').Trim() -ne 'false') { throw 'this clone has no full history' }
	$checked = Test-Changes 'log --all -m --root --no-renames --raw --no-abbrev -z --format='
	foreach ($commit in (Read-Git 'log --all --format=%h%x00%ae%x00%ce%x00%B%x1e').Split([char]0x1e)) {
		$fields = $commit.Trim("`n").Split([char]0)
		if ($fields.Length -lt 4) { continue }
		$name = "commit $($fields[0])"
		Test-Mail $name $fields[1]
		Test-Mail $name $fields[2]
		Test-Text "$name, message" $fields[3]
	}
} elseif ($Staged) {
	$checked = Test-Changes 'diff --cached --no-renames --no-ext-diff --raw --no-abbrev -z'
	foreach ($who in 'GIT_AUTHOR_IDENT', 'GIT_COMMITTER_IDENT') {
		if ((Read-Git "var $who") -match '<([^>]*)>') { Test-Mail $who $Matches[1] }
	}
} else {
	$checked = 0
	foreach ($name in (Read-Git 'ls-files --cached --others --exclude-standard -z').Split([char]0)) {
		$path = Join-Path $Repository $name
		if (-not $name -or -not (Test-Path -LiteralPath $path -PathType Leaf)) { continue } # submodule, deleted
		Test-File $name ([IO.File]::ReadAllBytes($path))
		++$checked
	}
}

if ($problems.Count) {
	$problems | Select-Object -Unique | ForEach-Object { Write-Output $_ }
	Write-Output 'guard: refused'
	exit 1
}
Write-Output "guard: $checked files are fine"
exit 0
