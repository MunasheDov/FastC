# FastC Auto-Updater & Self-Hosted Update Server Guide

This guide covers the full workflow for signing, publishing, serving updates (HTTPS via free Dynamic DNS + automatic HTTP fallback + GitHub Releases fallback), and managing per-user revocable access keys & telemetry for FastC apps (`bin/musicplayer.exe`, `bin/musicplayer`, and `bin/fastc`).

For architectural background, see [AUTO_UPDATER_RESEARCH.md](AUTO_UPDATER_RESEARCH.md).

---

## 1. How the Multi-Source Fallback Chain Works

Every FastC app supports an ordered fallback chain so you can choose **HTTPS first**, **HTTP fallback**, and **GitHub Releases fallback** (or public GitHub-only builds without sharing your IP or port at all):

1. **Primary (`UPDATE_URL`):** e.g. `https://<host>:<port>/musicplayer/manifest.txt`, or pasted in-app as `<ip>:<port>` or `<hostname>`
   - Tries **HTTPS** first.
   - For any self-hosted (non-GitHub) `https://` URL, if TLS fails (for example if Caddy isn't running and `fc_update_server` is listening in plain HTTP on your chosen port), the client **automatically falls back to `http://`** on the same host/port.
2. **Secondary Fallback (`UPDATE_FALLBACK_URL`):** e.g. `https://github.com/<owner>/<repo>/releases/latest/download/musicplayer-manifest.txt`
   - If your home server is offline/asleep — or if you ship a public build with *only* a GitHub Releases URL and never give out your IP — the client seamlessly fetches the **exact same Ed25519-signed manifest and `.zst`/`.zpatch` files** from GitHub Releases (no 60 req/hr GitHub API limit!).
   - **Privacy rule:** Per-user access keys (`X-FC-Token`) and version check-in headers are **only** sent to your self-hosted server — **never** to `github.com` / `githubusercontent.com`.

**Security invariant:** Every source in the chain (HTTPS DDNS, HTTP, or GitHub Releases) must pass mandatory **Ed25519 signature verification**, **SHA-256** checks, monotonic **`seq`** rollback protection, and **`expires_unix`** freeze protection.

---

## 2. Step-by-Step Setup

### Step 1: Build the Tools
```bash
make fastc fc-release fc-update-server
```

### Step 2: Generate Your Offline Ed25519 Signing Keypair (One-Time)
```bash
./bin/fc_release keygen
```
Outputs:
- `KEY_PATH=~/.config/fastc/update_signing.key` (private — keep safe, never commit to git)
- `PUBKEY=<64-hex>` (public — compiled into distributed binaries)

*(Or click **Generate Keypair** → **Copy Pubkey** inside ManagerC's **Update Server** plugin pane.)*

### Step 3: Choosing Host, Port & Optional Auto-HTTPS

- **Direct IP + Port (no DNS needed):** Forward your chosen `<port>` in your router to your PC's LAN IP. Leave `UPDATE_URL=""` when building the `.exe` and give the user `<your-ip>:<port>` to paste into **Check for Updates / Settings** (no IP or port is hardcoded in the binary or repo).
- **Free Dynamic DNS (DuckDNS):** Claim a free subdomain at `https://www.duckdns.org` (e.g. `myfastc.duckdns.org`) and keep it updated via cron:
  ```cron
  */5 * * * * curl -fsS "https://www.duckdns.org/update?domains=myfastc&token=<YOUR_DUCKDNS_TOKEN>&ip=" >/dev/null 2>&1
  ```
- **Optional Auto-HTTPS in Front of `fc_update_server` (Caddy):** Run `fc_update_server` on `127.0.0.1:8081` and let [Caddy](https://caddyserver.com/) listen on your forwarded `<port>` with automatic Let's Encrypt TLS:
  ```caddyfile
  myfastc.duckdns.org:<port> {
      reverse_proxy 127.0.0.1:8081
  }
  ```

---

## 3. Per-User Revocable Access Keys & Telemetry

Your self-hosted server tracks named users in `~/.local/state/fastc/releases/.users.tsv` (strictly blocked from HTTP download). For every user you can:
- Issue a unique 128-bit revocable access key (`token`).
- Rename them at any time.
- See live status: **`Up to date`** vs **`Behind`** (exact installed version), **total bytes transferred**, **check count**, **download count**, and **last IP**.
- **Revoke** their key instantly (returns `HTTP 403 Forbidden` immediately — even when `require_token` is off!) or **Restore** it later.
- Toggle **`Require user key (403 without key)`** (`--require-token` or checkbox in ManagerC) to make your server strictly invite-only.

### Manage Users via CLI (`bin/fc_release`)
```bash
# Issue a unique revocable key for a user
./bin/fc_release user add --name "Alice"

# List all users, their version status, data transferred, checks & downloads
./bin/fc_release user list

# Rename / Revoke / Restore
./bin/fc_release user rename --old "Alice" --new "Alice M"
./bin/fc_release user revoke --name "Alice M"
./bin/fc_release user unrevoke --name "Alice M"
```

### Manage Users via ManagerC UI
Open ManagerC → `Ctrl+P` → `>Updates: Self-Hosted Update Server`:
- Set your desired **Port** (persisted in `~/.local/state/fastc/releases/.server.conf`, never in git).
- Check **Require user key (403 without key)** to enforce private access.
- Enter a name in **New User** and click **+ Add User**.

---

## 4. Building Distributable Binaries

### Case A: Manual IP:PORT Entry (No IP/Port Baked Into `.exe`)
```bash
PUBKEY=$(grep '^public=' ~/.config/fastc/update_signing.key | cut -d= -f2)
make export-win APP=musicplayer \
  APP_VERSION=0.2.0 \
  UPDATE_URL="" \
  UPDATE_TOKEN="<32-hex-user-token>" \
  UPDATE_PUBKEY="$PUBKEY"
```
Then send `bin/musicplayer.exe` and tell the user to open `Ctrl+P` → **Check for Updates / Settings**, paste `<your-ip>:<port>`, and click **Check Now**.

### Case B: Baked-In DDNS + GitHub Fallback
```bash
make export-win APP=musicplayer \
  APP_VERSION=0.2.0 \
  UPDATE_URL="https://myfastc.duckdns.org:<port>/musicplayer/manifest.txt" \
  UPDATE_FALLBACK_URL="https://github.com/<owner>/<repo>/releases/latest/download/musicplayer-manifest.txt" \
  UPDATE_TOKEN="<32-hex-user-token>" \
  UPDATE_PUBKEY="<64-hex-pubkey>"
```

### Case C: Public Build (GitHub Releases Only — Zero Personal IP Shared)
```bash
make export-win APP=musicplayer \
  APP_VERSION=0.2.0 \
  UPDATE_URL="https://github.com/<owner>/<repo>/releases/latest/download/musicplayer-manifest.txt" \
  UPDATE_PUBKEY="<64-hex-pubkey>"
```

---

## 5. Publishing Signed Releases (Self-Hosted + GitHub Mirror)

```bash
./bin/fc_release publish \
  --app musicplayer \
  --version 0.2.1 \
  --target win-x64 \
  --bin bin/musicplayer.exe \
  --notes "Fix audio glitch|Add updater"
```

This writes a **flat, GitHub-compatible** folder at `~/.local/state/fastc/releases/musicplayer/`:
- `manifest.txt` and `musicplayer-manifest.txt` (identical Ed25519-signed manifest)
- `musicplayer-win-x64-0.2.1.exe.zst` (zstd-compressed full binary)
- `musicplayer-win-x64-0.2.0-to-0.2.1.zpatch` (tiny `zstd --patch-from` binary delta)
- `.archive/` (hidden from HTTP server; kept for future delta generation)

**To mirror the exact same signed release to GitHub Releases as a fallback** (requires the GitHub CLI `gh` on your `PATH`, for example at `~/.local/bin/gh`, authenticated with `gh auth login`):
```bash
gh release create v0.2.1 \
  ~/.local/state/fastc/releases/musicplayer/musicplayer-manifest.txt \
  ~/.local/state/fastc/releases/musicplayer/musicplayer-*.zst \
  ~/.local/state/fastc/releases/musicplayer/musicplayer-*.zpatch \
  --title "Music Player v0.2.1" --notes "Fix audio glitch / Add updater"
```

---

## 6. Running the Self-Hosted Server

- **ManagerC Plugin:** `Ctrl+P` → `>Updates: Self-Hosted Update Server` → enter your **Port** → click **Start Server** (your port is saved locally in `~/.local/state/fastc/releases/.server.conf`).
- **Headless CLI:**
  ```bash
  ./bin/fc_update_server --port <port> --bind 0.0.0.0
  ```
  *(Add `--require-token` for invite-only mode; omit `--port` to reuse the port saved in `.server.conf`.)*

---

## 7. Client Post-Upgrade Check-In, Rollback & Config Reference

- **Instant "Up to date" reporting:** Right after a newly installed version completes its first healthy frame (`updater_boot_confirm()`), it deletes `<exe>.old` and performs a lightweight check-in ping with `X-FC-Version: <new_version>` so your server immediately flips that user to **`Up to date`**.
- **2-attempt crash-loop auto-rollback:** If a broken release crashes twice before rendering its first healthy frame, the third boot automatically restores `<exe>.old`, quarantines the broken version, and relaunches the previous healthy build.
- **Config files & env vars:**
  - `~/.config/fastc/<app>/updater.conf` / `%APPDATA%\fastc\<app>\updater.conf`: `url=`, `fallback_url=`, `token=`, `auto_check=`, `pubkey=`
  - Env overrides: `FASTC_UPDATE_URL`, `FASTC_UPDATE_FALLBACK_URL`, `FASTC_UPDATE_TOKEN`, `FASTC_UPDATE_PUBKEY` (non-release builds), `FASTC_FAKE_VERSION`, `FASTC_NO_UPDATE_CHECK=1` (or `--no-update-check`).

### Verify Everything End-to-End
```bash
make test-updater
```
