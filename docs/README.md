# Contributor documentation

## Purpose

Explains how to develop and ship Snapmap+, and how its major components work together.

## Contents

| Guide | Purpose |
|---|---|
| [contributing.md](contributing.md) | Setup, builds, tests, review and releases. |
| [authoring.md](authoring.md) | The mod folder, how a mod names its files, and a worked example. |
| [editor.md](editor.md) | Customizing the SnapMap editor: Toybox tiles, shared tabs, property sheets, settings and translations. |
| [engine-api.md](engine-api.md) | The script API reference (generated from `src/sdk/api/`), Archetype Compilers and Lua Domain Kits. |
| [graphics-sdk.md](graphics-sdk.md) | Material types and effects a mod describes in plain terms. |
| [architecture.md](architecture.md) | Component boundaries, threading, ownership and the DLL interface. |
| [webview-ui.md](webview-ui.md) | Frontend modules, messages, embedding and preview. |
| [packaging.md](packaging.md) | Shipped files, runtime dependencies and player-data ownership. |
| [capabilities.md](capabilities.md) | Supported commands, settings and editor workflows. |
| [vt-baker.md](vt-baker.md) | What a tool must write for a mod's private virtual-texture family. |
| [fidelity.md](fidelity.md) | Compatibility choices and unsupported original features. |
| [feedback.md](feedback.md) | Reporting across the frontend, relay and issue tracker. |
| [services.md](services.md) | External services and credential ownership. |

## Working here

Retain contributor instructions and cross-component contracts here. Explain narrow backend algorithms in source and concise comments; keep their detailed investigations in snaphak-re's findings system. Navigation and weapon HUD implementation references were moved there with their source revisions preserved.

Player instructions live in the [website guide](https://www.snapmapplus.com/snapmap-plus-guide.html), maintained in the [snapmap-web](https://github.com/doom-snapmap/snapmap-web) repository; release history lives in [CHANGELOG.md](../CHANGELOG.md). External contributors can supply investigation evidence in their pull request without needing a research checkout.
