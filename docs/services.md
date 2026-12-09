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
| Microsoft Artifact Signing | Authenticode-signs the release DLLs and installer | GitHub Environment `release-signing`, Entra OIDC federation, one Azure certificate profile | An unconfigured fork can release unsigned. Required signing blocks publication. |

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
   defaults to "All branches", and `workflow_dispatch` lets the caller pick the ref &mdash; the workflow file that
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
3. In GitHub: **Settings &rarr; Environments &rarr; New environment**, named `changelog`.
4. Under **Deployment branches and tags**, choose **Selected branches and tags** and add `main`. This step is
   load-bearing &mdash; see control 2 above.
5. Add the environment secret `GEMINI_API_KEY`.
6. **Settings &rarr; Actions &rarr; General &rarr; Workflow permissions**: enable **Allow GitHub Actions to create and
   approve pull requests**, or the workflow cannot open its pull request.

### Rotation

Revoke the key in Google AI Studio / Google Cloud, create a replacement in the same project, and update the
`changelog` environment secret. No code change.

### Removal

Delete the environment secret. `prepare-release.yml` then produces skeleton entries for hand-writing, and
nothing else changes. Deleting the workflow removes the dependency entirely; `CHANGELOG.md` is then written
by hand and every consumer still works.

## Code signing (Microsoft Artifact Signing)

On a release tag, the signing job signs `XINPUT1_4.dll`, `snapmap-plus-ui.dll` and `snapmap-plus.exe`
with SHA-256 and an RFC 3161 timestamp. It verifies all three signatures before packaging.
`MANIFEST.sha256` covers the signed DLLs, including the frontend under its installed name
`snapmap-plus-ui-13954591.dll`. GitHub attests the finished bundle ZIP and the standalone installer.
[Release workflow](../.github/workflows/release.yml)

### Blast radius

1. **Protect the release tags.** Limit creation, updates and deletion of `v*` tags to release maintainers
   with a GitHub tag ruleset. The workflow on the tag runs with that tag's code. The release also checks
   tag syntax, ancestry on `main` and the reviewed changelog, then runs CI.
2. **Limit environment deployments to `v*` tags.** The Entra credential trusts the repository and
   environment. GitHub enforces which refs can enter that environment.
3. **Grant the signing identity access to one certificate profile.** The runner exchanges a GitHub OIDC
   token for a short-lived Azure CLI session. Microsoft holds the signing key.
4. **Separate build, signing and publishing.** The build job has read-only repository access. Only the
   signing job declares `release-signing`. The job that can publish the release runs on a separate
   runner, with its own OIDC identity for GitHub attestations.

### Setting it up

1. Register the `Microsoft.CodeSigning` provider in the Azure subscription. Create an Artifact Signing
   account, complete public identity validation for the publisher and create a **Public Trust**
   certificate profile. Record the profile name, account name and regional signing endpoint.
   [Microsoft setup guide](https://learn.microsoft.com/en-us/azure/artifact-signing/quickstart)
2. Create a dedicated Microsoft Entra app registration and its service principal. Grant the principal
   **Artifact Signing Certificate Profile Signer** at the certificate profile's resource ID. Use the
   enterprise application's object ID for the role assignment. The scope ends in
   `/providers/Microsoft.CodeSigning/codeSigningAccounts/<account>/certificateProfiles/<profile>`.
   [Profile-level role assignment](https://learn.microsoft.com/en-us/azure/artifact-signing/tutorial-assign-roles)
3. Under repository **Settings > Environments**, create `release-signing`. Under **Deployment branches
   and tags**, choose **Selected branches and tags**. Add a **Tag** rule for `v*` and leave the list of
   branch rules empty. Configure the release tag ruleset before enabling Azure access.
4. In the app registration, open **Certificates & secrets > Federated credentials > Add credential**.
   Choose **Other issuer** to enter the exact subject. Set issuer `https://token.actions.githubusercontent.com`,
   audience `api://AzureADTokenExchange` and the exact environment subject. This repository uses
   `repo:doom-snapmap@297930912/snapmap-plus@1284253406:environment:release-signing`.
   For a fork using GitHub's default claims, look up `sub_claim_prefix` with
   `gh api repos/OWNER/REPO/actions/oidc/customization/sub` and append `:environment:release-signing`.
   A fork with customized claims must match its own environment subject.
   [GitHub OIDC claims](https://docs.github.com/en/actions/reference/security/oidc)
5. Set the following values **in the environment** and keep their names out of repository and
   organization secrets and variables. With all six required inputs, signing runs
   automatically. With one to five, the release fails. With zero, it warns and continues unsigned
   unless `AZURE_SIGNING_REQUIRED=true`. Set that switch when provisioning is complete so losing
   all six inputs also stops publication.

   | Type | Name | Value |
   |---|---|---|
   | Secret | `AZURE_CLIENT_ID` | Application (client) ID of the signing app |
   | Secret | `AZURE_TENANT_ID` | Entra directory (tenant) ID |
   | Secret | `AZURE_SUBSCRIPTION_ID` | Subscription ID for the signing account |
   | Variable | `AZURE_SIGNING_ENDPOINT` | Account's regional endpoint, e.g. `https://eus.codesigning.azure.net/` for East US |
   | Variable | `AZURE_SIGNING_ACCOUNT` | Artifact Signing account name |
   | Variable | `AZURE_SIGNING_PROFILE` | Public Trust certificate profile name |
   | Optional variable | `AZURE_SIGNING_SUBJECT` | Expected text in the signer subject, e.g. the publisher's `CN=...` |
   | Optional variable | `AZURE_SIGNING_REQUIRED` | `true` to require signing on every release |

### Rotation

Microsoft renews the short-lived signing certificates automatically. Keep the publisher identity
validation current. To replace the app or profile, configure the replacement's federation and
profile-scoped role, update the environment values and check the next signed release. Then remove
the old role assignment and any superseded federated credential.
[Certificate lifecycle](https://learn.microsoft.com/en-us/azure/artifact-signing/concept-certificate-management)

### Removal

To suspend signing and block releases, keep `release-signing` with `AZURE_SIGNING_REQUIRED=true`
and remove the profile role assignment and federated credential. To resume unsigned releases
deliberately, clear all six required inputs and the two optional variables. Retire the Azure account
if it was dedicated to this repository and is no longer needed.
