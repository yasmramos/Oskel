# Project Conventions

These rules apply to every repository owned by `yasmramos` and are enforced in all
work performed from this workspace.

## 1. Git identity

| Setting | Value |
| ------- | ----- |
| `user.name`  | `yasmramos` |
| `user.email` | `yasmramos95@gmail.com` |

GitHub authentication uses HTTPS through the GitHub CLI (`gh auth login` with a
personal access token; credentials resolved via the `gh auth git-credential`
helper configured in `~/.gitconfig`). Never print or commit the token.

SSH URLs are rewritten to authenticated HTTPS, so either form works for clones:

```bash
git clone git@github.com:yasmramos/<repo>.git        # rewritten to HTTPS + token
git clone https://github.com/yasmramos/<repo>.git
```

To attach this workspace to a repository:

```bash
git remote add origin https://github.com/yasmramos/<repo>.git
git fetch origin && git checkout main --track origin/main
```

## 2. Branching model

* `main` — **the working branch and the release line.** Every task starts here
  and lands here through a pull request; it is never committed to directly.
* `feat/<slug>`, `fix/<slug>`, `docs/<slug>` — topic branches cut from `main`
  and merged back into `main`.
* `release/x.y.z` — optional, cut from `main` when a line needs stabilising
  before it is tagged.

Standard start of work:

```bash
git fetch origin
git checkout -b <type>/<slug> origin/main
```

## 3. Commit message format (always English, Conventional Commits)

```
<type>(<scope>): <imperative summary, <= 72 chars, no trailing period>

<body: what and why, wrapped at 72 chars, optional>

<footer: BREAKING CHANGE: ..., Refs: #123, optional>
```

Allowed types: `feat`, `fix`, `docs`, `style`, `refactor`, `perf`, `test`,
`build`, `ci`, `chore`, `revert`.

Examples:

```text
feat(auth): add JWT refresh token rotation
fix(parser): handle empty input without throwing
docs(readme): document local development setup
chore(deps): bump vite to 5.4.2
refactor(api): extract retry logic into a helper
```

Rules:
* Summary line in imperative mood ("add", not "added"/"adds").
* One logical change per commit; stage selectively (`git add -p`).
* No messages in Spanish; no vague messages such as "wip", "fix bug", "updates".
* No AI or tool attribution: no `Generated with ...` lines, no `Co-Authored-By:`
  bot trailers, nothing similar. The footer is reserved for `BREAKING CHANGE:`
  and `Refs:`.

## 4. Source code language: English only

Everything written must be in English:

* Identifiers: classes, functions, variables, constants (`userName`, not `nombreUsuario`).
* Comments: inline, block and doc comments.
* Documentation: README, guides, API docs, JSDoc/Javadoc/docstrings.
* User-facing strings, error messages and log messages.
* Test names and test descriptions.
* Commit messages, branch names, PR titles and review comments.

## 5. Code quality baseline

* Follow the idiomatic style of the language/framework in use; run the project's
  formatter and linter before committing.
* Keep functions small and single-purpose; prefer explicit over clever.
* Add or update tests alongside any behavioural change.
* No secrets, tokens or credentials in source files — use environment variables.
