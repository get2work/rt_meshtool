# SPDX-License-Identifier: GPL-3.0-or-later
# runs tools/guard.ps1 on repositories made up here. the bad samples are put together from pieces, or the guard would refuse this file
param([Parameter(Mandatory)][string]$Work)

$ErrorActionPreference = 'Stop'
$guard = Join-Path (Split-Path $PSScriptRoot) 'tools\guard.ps1'
$failures = 0

function New-Repository([string]$name) {
	$path = Join-Path $Work $name
	if (Test-Path -LiteralPath $path) { Remove-Item -LiteralPath $path -Recurse -Force }
	[void](New-Item -ItemType Directory -Path $path)
	git -c init.defaultBranch=main init -q $path
	if (-not (Test-Path -LiteralPath "$path\.git")) { throw 'git init failed' }
	git -C $path config user.name test
	git -C $path config user.email 'test@users.noreply.github.com'
	git -C $path config commit.gpgsign false
	git -C $path config core.autocrlf false
	git -C $path config core.hooksPath "$path\no-hooks"
	$path
}

function Write-Sample([string]$repository, [string]$name, $content) {
	$path = Join-Path $repository $name
	[void](New-Item -ItemType Directory -Force -Path (Split-Path $path))
	if ($content -is [string]) { $content = [Text.Encoding]::UTF8.GetBytes($content) }
	[IO.File]::WriteAllBytes($path, $content)
}

# expected: one pattern for each line the guard has to print, none if it has to accept
function Test-Guard([string]$title, [string]$repository, [string]$mode, [string[]]$expected) {
	$arguments = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $guard, '-Repository', $repository)
	if ($mode) { $arguments += $mode }
	$lines = @(powershell @arguments)
	$code = $LASTEXITCODE
	$found = @($lines | Where-Object { $_ -notlike 'guard:*' })
	$missing = @($expected | Where-Object { $pattern = $_; -not ($found | Where-Object { $_ -match $pattern }) })
	$right_code = if ($expected) { 1 } else { 0 }
	if ($code -eq $right_code -and -not $missing -and $found.Count -eq @($expected).Count) { return }
	++$script:failures
	Write-Output "failed: $title $mode, exit code $code"
	$missing | ForEach-Object { Write-Output "  not reported: $_" }
	$lines | ForEach-Object { Write-Output "  printed: $_" }
}

$slash = '\'
$number = '8' * 9
$good = New-Repository 'good'
Write-Sample $good 'src/a.cpp' "// https://example.com/a/b`nauto a = 0x${number}ull;`nprintf(`"%s:\n`", 12345678);`n"
Write-Sample $good 'vcpkg.json' ('{ "baseline": "' + ('1' * 40) + '" }')
Write-Sample $good 'LICENSE' ('x' * 200KB)
Write-Sample $good 'assets/rt_meshtool.ico' ([byte[]](0, 0, 1, 0))
Write-Sample $good 'assets/rt_meshtool.png' ([byte[]](0x89, 0x50, 0, 0))
Write-Sample $good 'assets/preview_shenhe.png' ([byte[]](0x89, 0x50, 0, 0))
Write-Sample $good 'assets/preview_aether.png' (New-Object byte[] 200KB)
Write-Sample $good '.gitignore' "/build/`n"
Write-Sample $good 'build/game.blk' 'ignored by git'
Test-Guard 'accepts' $good '' @()
git -C $good add -A
Test-Guard 'accepts' $good '-Staged' @()
git -C $good commit -q -m 'first'
Test-Guard 'accepts' $good '-History' @()

$bad = New-Repository 'bad'
Write-Sample $bad 'a/game.blk' 'x'
Write-Sample $bad 'mod.ini' 'x'
Write-Sample $bad 'picture.PNG' 'x'
Write-Sample $bad 'app.ico' ([byte[]](0, 0, 1, 0))
Write-Sample $bad 'assets/other.png' 'x'
Write-Sample $bad 'assets/preview_beach.png' ([byte[]](0x89, 0x50, 0, 0))
Write-Sample $bad 'assets/preview_aether.png' (New-Object byte[] (200KB + 1))
Write-Sample $bad 'renamed.txt' ([byte[]](0x55, 0x6e, 0x69, 0))
Write-Sample $bad 'large.txt' ('x' * (200KB + 1))
Write-Sample $bad 'drive.md' "fine`nD:${slash}games"
Write-Sample $bad 'drive2.cpp' "`"C:${slash}${slash}games`""
Write-Sample $bad 'user.md' "%x%${slash}Users${slash}somebody"
Write-Sample $bad 'id.txt' "id=$number."
Write-Sample $bad ([string][char]0x6a21 + '.txt') "id $number"
$expected = '^a/game\.blk: this type', '^mod\.ini: this type', '^picture\.PNG: this type', '^app\.ico: this type', '^assets/other\.png: this type', '^renamed\.txt: not a text',
	'^assets/preview_beach\.png: this type', '^assets/preview_aether\.png: larger than 200 KB',
	'^large\.txt: larger', '^drive\.md:2: a path with a drive', '^drive2\.cpp:1: a path with a drive', '^user\.md:1: a path of a user',
	'^id\.txt:1: a long number', '^[^a-z].*\.txt:1: a long number'
Test-Guard 'refuses' $bad '' $expected
git -C $bad add -A
Test-Guard 'refuses' $bad '-Staged' $expected
git -C $bad commit -q -m 'bad'

# a deleted file is still in the history, and commits have texts and addresses of their own
git -C $bad rm -q -r .
Write-Sample $bad 'fine.txt' 'x'
git -C $bad add -A
git -C $bad config user.email 'somebody@example.com'
git -C $bad commit -q -m "id $number"
Test-Guard 'forgets deleted files' $bad '' @()
Test-Guard 'remembers deleted files' $bad '-History' ($expected + '^commit \w+: the mail' + '^commit \w+, message:1: a long number')
Write-Sample $bad 'fine.txt' 'y'
git -C $bad add -A
Test-Guard 'refuses the mail address' $bad '-Staged' @('^GIT_AUTHOR_IDENT: the mail', '^GIT_COMMITTER_IDENT: the mail')

Write-Output "$failures failed"
exit [int]($failures -gt 0)
