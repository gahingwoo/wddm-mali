# Contributing

Bugs and board reports: open an
[issue](https://github.com/gahingwoo/wddm-mali/issues/new/choose). Running it
on another RK3588 board:
[docs/RK3588-OTHER-BOARDS.md](docs/RK3588-OTHER-BOARDS.md).

## Pull requests

- One topic per pull request, against `main`.
- Sign off every commit (`git commit -s`) with your name and a working email
  address. The `Signed-off-by` line says you may submit the code under this
  repository's licence: the
  [Developer Certificate of Origin](https://developercertificate.org/).
- Say whether it was tested on a board: which board, which Windows build,
  what you ran and what you saw. "Not tested on a board" is fine, but write
  it down.
- On a board, run the [board test](docs/dev/BOARD-TEST.md) and attach its result.
- If code or register values come from somewhere else (Linux, Mesa, a
  manual), name the source in the commit message.
- Add new registry settings to [docs/dev/SETTINGS.md](docs/dev/SETTINGS.md). New
  behaviour that could cost someone their picture is off by default.
- If you change docs, run `python3 tools/check-docs`.

You stay the author of your commits when they are merged.

CI builds and test-signs the driver; you need no local Windows toolchain. The
package to test is the `wddm-mali-g52-driver-arm64` artifact of the CI run,
and its `INSTALL.txt` has the steps.

`static-analysis.yml` checks the drivers on pull requests and every Monday
with MSVC `/analyze`, InfVerif, ApiValidator and CodeQL. It fails on a finding
that [baseline.tsv](.github/analysis/baseline.tsv) does not have. Fix a real
defect. For anything else, copy its line from the run's `static-analysis-*`
artifact into `baseline.tsv` with a class (`annotation`, `noise` or
`accepted`) and a reason.
