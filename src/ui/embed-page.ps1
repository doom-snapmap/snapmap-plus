# Assemble the page and its local assets into the one document NavigateToString loads.
param(
    [string]$PageDirectory = (Join-Path $PSScriptRoot 'webview'),
    [string]$Output = ''
)
$ErrorActionPreference = 'Stop'
function Read-PageAsset([string]$Name) {
    $path = Join-Path $PageDirectory $Name
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { throw "Required interface asset missing: $Name" }
    $text = [IO.File]::ReadAllText($path)
    if ($text -match '[^\x00-\x7F]') { throw "Interface asset must use ASCII or escapes: $Name" }
    if ($text.Contains(')SNAPMAPPLUS')) { throw "Reserved raw-literal delimiter in $Name" }
    return $text
}
function Replace-Asset([string]$Page, [string]$Tag, [string]$Replacement) {
    if ([regex]::Matches($Page, [regex]::Escape($Tag)).Count -ne 1) {
        throw "Expected exactly one interface asset tag: $Tag"
    }
    return $Page.Replace($Tag, $Replacement)
}
$html = Read-PageAsset 'mockup.html'
# The browser preview's stand-in host never ships: the DLL's page has a real one.
$html = Replace-Asset $html '<script src="preview_standin.js" data-preview-only></script>' ''
$css = Read-PageAsset 'studio.css'
$explorerCss = Read-PageAsset 'asset_explorer.css'
if ($explorerCss -match '</style') { throw 'Closing style tag in Explorer stylesheet' }
$html = Replace-Asset $html '<link rel="stylesheet" href="asset_explorer.css">' "<style>`n$explorerCss`n</style>"
if ($css -match '</style') { throw 'studio.css contains a closing style tag' }
$html = Replace-Asset $html '<link rel="stylesheet" href="studio.css">' "<style>`n$css</style>"
foreach ($name in @('schema_slice.js', 'decl_language.js', 'typed_inspector.js', 'prefab_transform.js', 'prefab_viewport.js', 'prefab_budget.js', 'mods_workshop.js', 'mods_tab.js', 'publishing_key.js', 'page_keys.js', 'tree_drag.js', 'assets_workbench.js', 'asset_stage_material.js', 'asset_explorer.js', 'asset_explorer_stream.js', 'asset_stage_model.js', 'asset_stage_audio.js', 'asset_stage_fx.js', 'asset_stage_env.js', 'asset_stage_media.js', 'asset_stage_gameplay.js', 'mod_file_preview.js', 'entities_editor.js', 'settings_modal.js', 'timelines_editor.js', 'prefabs_tab.js', 'assets_browser.js', 'timeline_canvas.js')) {
    $script = Read-PageAsset $name
    if ($script -match '</script') { throw "$name contains a closing script tag" }
    $tag = '<script src="' + $name + '"></script>'
    $html = Replace-Asset $html $tag "<script>`n$script</script>"
}
if ($html -match '<script\b[^>]*\bsrc\s*=' -or $html -match '<link\b[^>]*\brel=["'']stylesheet') {
    throw 'Unbundled script or stylesheet in embedded interface'
}
if ($Output) { [IO.File]::WriteAllText($Output, $html, [Text.Encoding]::ASCII) }
else { $html }
