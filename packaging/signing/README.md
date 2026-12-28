# Release signing (minisign)

devmgr release assets are signed two independent ways (beta-06 task 5.2):

1. **minisign** detached signatures (`*.minisig`) — a tester verifies each asset
   against the committed public key `packaging/signing/devmgr.pub` with a single
   command, no accounts or keyservers.
2. **GitHub build provenance attestation** — binds each asset to the workflow run
   and source commit, verifiable with `gh attestation verify`. Independent of the
   minisign key, so a lost/rotated key never invalidates provenance.

Tester-facing verification commands live in `README.md` (§Verifying a download)
and `BETA-TESTING.md`. This file is the **owner/maintainer** side.

## Committed release key & secret setup (owner)

The release public key is already committed at `packaging/signing/devmgr.pub`
(key ID `8AFE327527D603BC`). The release workflow's signing step still **fails
on purpose** if the corresponding repository secrets are absent or do not match
the committed public key, so a release can never ship unsigned or mismatched.

To provision a fresh key pair (or reproduce the initial setup from scratch):

1. Generate a key pair (pick a strong password; store it in a password manager):
   ```sh
   minisign -G -p devmgr.pub -s devmgr.key
   ```
2. Commit the **public** key to `packaging/signing/devmgr.pub`:
   ```sh
   cp devmgr.pub packaging/signing/devmgr.pub
   git add packaging/signing/devmgr.pub && git commit -m "chore(signing): update release public key"
   ```
   The committed file must never contain a `REPLACE_ME` sentinel — the workflow
   checks for it and refuses to sign otherwise.
3. Ensure the matching **secret** key and its password are set as GitHub Actions
   secrets on the repo:
   - `MINISIGN_SECRET_KEY` — the entire contents of `devmgr.key` (two lines).
   - `MINISIGN_PASSWORD` — the password chosen in step 1. Leave unset only if the
     key was generated passwordless (`minisign -G -W`).

   ```sh
   gh secret set MINISIGN_SECRET_KEY < devmgr.key
   gh secret set MINISIGN_PASSWORD    # paste the password
   ```
4. Keep `devmgr.key` **out of the repo** (it is git-ignored under this dir as a
   safety net). The only copies should be your password manager and the GH secret.

## What the workflow signs

Every file in `dist/` that a tester downloads — `.deb`, `.rpm`, `.tar.gz`,
`SHA256SUMS`, and `SBOM.spdx.json` — gets a detached `<file>.minisig`. The
workflow then self-verifies every signature against `packaging/signing/devmgr.pub`
(`8AFE327527D603BC`), so a mismatched key or corrupt signature blocks the release.

## Key rotation

1. Generate a new pair; commit the new `devmgr.pub`; update the two secrets.
2. Note the rotation date and the retired key id in this file's history (git).
3. Past releases keep verifying against the public key committed *at their tag*;
   the provenance attestation path verifies independently of any key, so
   downloaders of old assets are never stranded by a rotation.
