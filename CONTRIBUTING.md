# Contributing

## Branches (Git Flow)

- `main`: releases only. Changed by a pull request from `develop`, `release/*` or `hotfix/*`, merged
  with a merge commit.
- `develop`: the integration branch. Changed by a pull request, usually squashed.
- `feature/*` and `bugfix/*` start from `develop`; `release/*` starts from `develop`; `hotfix/*`
  starts from `main` and goes back to both.
- Release tags use the form `v1.2.3`.

Both `main` and `develop` are protected: no direct push, no force push, no deletion, and the
`commits` check must pass.

## Commits

[Conventional Commits](https://www.conventionalcommits.org/en/v1.0.0/): `type(scope)!: description`,
with one of these types: `build`, `chore`, `ci`, `docs`, `feat`, `fix`, `perf`, `refactor`,
`revert`, `style`, `test`. The pull request title follows the same form.

Every commit carries the [DCO](https://developercertificate.org/) sign-off (`git commit -s`).

Enable the local check once per clone:

```sh
git config core.hooksPath .githooks
```
