# The board test

`tools/windows/board-test.ps1` checks the driver on a board without anyone
watching and ends with a table of PASS, FAIL and SKIP. A SKIP is something
that was not tested, with the reason.

## Run it

1. Copy the CI artifact `board-test` (the script and small video clips) to
   `C:\mali` on the board. For more steps also put there: `m5test.exe`
   (artifact `m3test-arm64`), `ffmpeg.exe`, and GpuTest 0.7.0.
2. Have a user logged on at the screen, not locked. Turn on automatic logon,
   so that the test can go on after a crash.
3. From SSH or a console, as an administrator:

```
powershell -ExecutionPolicy Bypass -File C:\mali\board-test.ps1
powershell -ExecutionPolicy Bypass -File C:\mali\board-test.ps1 -Mode full
```

Quick takes about 5 minutes, full about 20. Keep hands off the mouse. The
test does not need the SSH session: after a lost connection or a crash, ask
for the result with `-Status`.

| Option | What it does |
|---|---|
| `-AllowBlackScreen` | restarts the adapter although every screen is on it (they go dark for a few seconds). Without it, `restart` is skipped on such a board |
| `-Only restart,webgl` | these steps only, then `settings` and `logs` |
| `-GpuTest`, `-Ffmpeg`, `-M5Test`, `-Clips` | where the tools and clips are, if not found |
| `-NoDesktop` | nobody is logged on: skip what needs the desktop |
| `-Status` | the newest run |
| `-Stop` | end the run, put everything back |

Exit code: 0 no FAIL, 1 a FAIL, 2 could not run, 3 not finished.

## The steps

| Step | Passes when |
|---|---|
| `adapter` | the device is OK and the GPU started |
| `desktop` | the session is not locked and a screen is on the Mali |
| `pacing` | the desktop keeps its rate while a window moves |
| `furmark` | GpuTest writes a new score, and the desktop keeps moving |
| `webgl` | Edge draws on the Mali, with every pixel in its place |
| `decode-*` | ffmpeg's hardware decode gives the same pictures as software |
| `displays` (full) | Extend and Duplicate work; needs two screens |
| `restart` | the adapter goes off and on, 2 rounds; full: 10, under FurMark |
| `hang` (full, RK3588) | the GPU comes back after a job that never ends |
| `settings` | every driver setting is as before the test |
| `logs` | no crash, GPU reset, dump or restart in the whole time |

After each step the test also reads the System and Application logs, the
dump files, dwm.exe's process and the driver's reset counters. A program
that crashes, in any step, makes that step FAIL.

## After a crash

The test goes on by itself when Windows starts: the adapter is turned on,
settings are put back, the step is a FAIL with what it was doing ("round 2
of 10: turning the adapter off"), and the next step runs. After three
crashes only `settings` and `logs` run.

## Results and comparing

`C:\mali\board-test\<date>\result.txt` and `result.json`. Attach both to a
bug report or a pull request.

```
powershell -ExecutionPolicy Bypass -File C:\mali\board-test.ps1 -Compare C:\mali\old.json
powershell -ExecutionPolicy Bypass -File C:\mali\board-test.ps1 -Compare C:\mali\old.json,C:\mali\new.json
```

One file is compared with the newest run. It lists changed versions and
settings, steps that got worse or are no longer tested, and numbers that
moved by more than their usual noise. Compare runs of the same mode, and
repeat a run before you trust a small difference.

## Changing the test

A step is a function `Step-<name>` and a line in `$script:Steps`. It returns
`Pass`, `Fail` or `Skip`; call `Set-Mark` before anything that may crash and
use `Set-TestSetting` for the registry. Then run the tests, no board needed:

```
powershell -ExecutionPolicy Bypass -File tests\board-test\run.ps1
```
