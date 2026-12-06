# External services

The services used by the repository and the in-app feedback relay, their
credentials, and fork setup requirements. The website and its Community API are
inventoried in the [snapmap-web](https://github.com/doom-snapmap/snapmap-web/blob/main/docs/services.md) repository,
among them the mod store the product uploads published maps' mods to and downloads them from
(`https://api.snapmapplus.com`, the `mods.store` setting). The store sets no size or count of its own on a
mod: a build larger than one request goes in parts, and its per-address hourly limits (429) only protect the
bucket and its bill from abuse. Each publishing key's total storage is capped; a claim over it is refused with
403 `{"error":"quota"}`, which the product reports and asks again a day later. Hosting charges depend on the account plan and usage;
release drafting makes a paid API call when its key is configured.

| Service | Purpose | Credentials or bindings | Without it |
|---|---|---|---|
| GitHub Actions | Builds, checks and releases | Per-run `GITHUB_TOKEN` | Automated checks and publishing stop. |
| Feedback Worker and GitHub App | Files reports as issues | Worker secrets `APP_ID`, `APP_PRIVATE_KEY`; optional `GITHUB_TOKEN` fallback | In-app reports cannot reach GitHub. |
| Gemini API | Drafts release notes for review | GitHub Environment `changelog`: `GEMINI_API_KEY` | The workflow proposes a commit-list skeleton. |

## Feedback relay

[Feedback setup](../feedback/README.md) covers the issue-writing App and its
private key. The App credentials live in Cloudflare as Worker secrets, separately
from GitHub Actions secrets. The Worker bounds request bodies while reading the
stream; the local runtime test files a synthetic report against a GitHub mock.

A fork must provision its own Worker and App, replace the repository constants in
`feedback/worker.js`, and update the endpoint in
`src/ui/webview/snapmap_plus_ui_webview.cpp`. Source comments and
`wrangler.toml` describe the checked-in configuration, not current account billing
or deployed permissions.

## Release drafting API

Used by [`prepare-release.yml`](../.github/workflows/prepare-release.yml), **once per release**, to draft the
`CHANGELOG.md` entry a maintainer then reviews and merges. If it is unavailable the workflow still opens its
pull request, carrying a raw commit list marked `NEEDS WRITING` for hand-rewriting. A drafting failure never
blocks a release.

### Blast radius

The drafting key authorizes billable requests. Keep its spending controls
separate from the repository's write permissions. The intended deployment uses:

1. **A spend limit or budget cap on a dedicated Google Cloud project**, set in Google AI Studio / Cloud Billing. This is the only control
   that bounds the financial exposure, and it is deliberately outside GitHub.
2. **The `changelog` environment's deployment branch policy, restricted to the release branch**
   (`main`). A GitHub Environment
   defaults to "All branches", and `workflow_dispatch` lets the caller pick the ref — the workflow file that
   *runs* is the one on the chosen ref. Without this policy the key is scoped to a declared job, not to
   reviewed code.
3. **Job splitting.** The job holding the key declares `permissions: {}`; the job with `contents: write`
   declares no environment and so cannot read the key. They never share a process.
4. The key is set as step-level `env:`, not job-wide, so no other step in that job sees it.
5. `persist-credentials: false` on that job's checkout.
6. Zero third-party Python dependencies: `tools/draft_changelog.py` calls the REST API with Python's standard library only.
7. A ruleset on `main` requiring code-owner review, so a drafted entry cannot merge itself.

### Setting it up

1. In Google AI Studio / Google Cloud, create a dedicated project for release drafting and set a **monthly budget or spend cap** on it.
2. Create an API key scoped to that project.
3. In GitHub: **Settings → Environments → New environment**, named `changelog`.
4. Under **Deployment branches and tags**, choose **Selected branches and tags** and add `main`. This step is
   load-bearing — see control 2 above.
5. Add the environment secret `GEMINI_API_KEY`.
6. **Settings → Actions → General → Workflow permissions**: enable **Allow GitHub Actions to create and
   approve pull requests**, or the workflow cannot open its pull request.

### Rotation

Revoke the key in Google AI Studio / Google Cloud, create a replacement in the same project, and update the
`changelog` environment secret. No code change.

### Removal

Delete the environment secret. `prepare-release.yml` then produces skeleton entries for hand-writing, and
nothing else changes. Deleting the workflow removes the dependency entirely; `CHANGELOG.md` is then written
by hand and every consumer still works.

## Code signing (not set up)

Release binaries are unsigned, so Windows SmartScreen shows "Windows protected your PC" (unknown
publisher) until a download has built reputation; the player guide and the README tell players how to
check the file and run it.
