# Only a nonempty, known base-to-checkout diff can take the fast path. On
# pull_request the checkout is the proposed merge, including both parents.
$ErrorActionPreference = 'Stop'
$base = $env:BASE_SHA
if ($base -notmatch '^[0-9a-f]{40}$' -or $base -match '^0+$') { return }
$null = git rev-parse --verify --quiet "$base^{commit}"
if ($LASTEXITCODE -ne 0) {
    Write-Host 'Base unavailable. Running full CI.'
    exit 0
}
git diff --quiet --no-renames $base HEAD --
if ($LASTEXITCODE -ne 1) { exit 0 }
# Inspect both halves of renames. Git pathspecs also handle embedded newlines.
git diff --quiet --no-renames $base HEAD -- . ':(exclude,top)CHANGELOG.md' ':(exclude,top)README.md' ':(exclude,top,glob)LICENSE*' ':(exclude,top,glob)docs/**'
if ($LASTEXITCODE -eq 0) {
    Write-Host 'Documentation only. The security guard still runs.'
    'docs=true' >> $env:GITHUB_OUTPUT
}
exit 0
