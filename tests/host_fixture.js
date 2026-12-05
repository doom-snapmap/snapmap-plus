/* Helper for JS contract tests that inspect the C++ WebView2 host sources under src/ui/webview/. Pure ASCII. */
'use strict';
const fs = require('fs');
const path = require('path');

const WEB = path.join(__dirname, '..', 'src', 'ui', 'webview');
const HOST_FILES = [
  'snapmap_plus_ui_webview.cpp',
  'webview_commands.cpp',
  'webview_dialogs.cpp',
  'webview_mods.cpp',
  'webview_prefabs.cpp',
  'webview_assets.cpp',
  'webview_reports.cpp',
  'webview_queue.h',
  'webview_state.h'
];

function readHostSources() {
  return HOST_FILES.map(function (f) {
    return fs.readFileSync(path.join(WEB, f), 'utf8').replace(/\r\n/g, '\n');
  }).join('\n');
}

function hasRoute(host, cmdName) {
  const escaped = cmdName.replace(/[.*+?^${}()|[\]\\]/g, '\\$&');
  return new RegExp('\\{\\s*L"' + escaped + '",\\s*cmd_[a-z0-9_]+\\s*\\}').test(host);
}

module.exports = { HOST_FILES, readHostSources, hasRoute };
