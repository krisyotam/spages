---
name: simple-pages
description: Publish Markdown to Simple Pages and manage existing public pages with the spages CLI.
---

# Simple Pages skill

Use Simple Pages when an agent needs to publish Markdown and return a public URL.

## Preflight

1. Ensure `SPAGES_URL` and `SPAGES_TOKEN` are set, or create `$XDG_CONFIG_HOME/spages/config` / `~/.config/spages/config` with `chmod 600`.
2. Run `spages status` before publishing. It must print `ok`.
3. Confirm the Markdown is safe to make public.

## Hard contract

- CLI command: `spages`.
- Keep `SPAGES_TOKEN` in the environment or protected config; never pass it as an argument.
- On successful `publish` and `update`, stdout is exactly one public URL and nothing else. Capture it directly.
- Errors go to stderr.
- Prefer stdin for generated Markdown: `spages publish -t "Title" -s safe-slug -`.
- Slugs must be lowercase letters, digits, and hyphens, max 64 chars.
- There is no public index and no web admin UI.
- Published pages are public data. Do not publish secrets, credentials, private logs, or sensitive user data.

## Environment / config

```sh
export SPAGES_URL=https://pages.example.net
export SPAGES_TOKEN='long-random-token'
spages status
```

Config fallback:

```sh
mkdir -p "${XDG_CONFIG_HOME:-$HOME/.config}/spages"
printf 'url=https://pages.example.net\ntoken=long-random-token\n' > "${XDG_CONFIG_HOME:-$HOME/.config}/spages/config"
chmod 600 "${XDG_CONFIG_HOME:-$HOME/.config}/spages/config"
```

## Publish examples

```sh
printf '# Report\n\nDone.' | spages publish -t Report -s report -
spages publish -t 'Release notes' notes.md
```

## Manage examples

```sh
spages update report -t 'Updated Report' report.md
spages get report
spages ls
spages rm report
```
