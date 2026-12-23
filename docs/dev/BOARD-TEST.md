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
| `-Mode isolation`, `-Mode tenbit`, `-Mode d3d11` | three longer tests of one subject each, below |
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

## Isolation (RK3588)

One program makes the GPU fail; the others and the desktop must not notice.

```
powershell -ExecutionPolicy Bypass -File C:\mali\board-test.ps1 -Mode isolation -AllowBlackScreen
```

About 17 minutes; `-Rounds 10` for more attacks of each kind. The screens go
dark for a few seconds twice. In every siege three programs draw known
pictures and compare every pixel, a fourth compares its window with what the
desktop shows (a coloured square in a corner: leave it uncovered), and the
desktop's frames are timed.

| Step | Passes when |
|---|---|
| `iso-calm` | the same without an attacker |
| `iso-fault` | jobs that read and write where there is no memory: nothing else happens to anybody |
| `iso-badjob` | the same with unknown instructions and malformed commands |
| `iso-endless` | a shader that never ends: Windows ends it after 2 s. The desktop may stand still for 4 s at most, a program for 6 s |
| `iso-oom` | a program takes graphics memory until there is no more (or 1.5 GB of Windows' memory are left) |
| `as-on` | `G610ProcessAs` 1 is in effect after a restart of the adapter. Also says whether a program can read another's memory without it |
| `as-memory` | a program can neither read nor write another's GPU memory |
| `as-many` | ten programs next to two that fail all the time: every job right |
| `as-fault`, `as-endless` | as above, with `G610ProcessAs` 1 |
| `back` | the settings are as before, and the driver runs with them |

A siege fails when a picture is wrong, a device is lost, everybody's work was
thrown away (`CsfResetGen`, a full reset), a wait is too long, or the driver
counted no error: then the attack did not happen.

## 10 bits (RK3588, and RK3576 with HDMI)

```
powershell -ExecutionPolicy Bypass -File C:\mali\board-test.ps1 -Mode tenbit -AllowBlackScreen
```

About 5 minutes, with `UmdVideo10Bit` 1 and `Hdmi10Bit` 1 for the time of the
test. Needs `ffmpeg.exe`; `ten-cable` needs a monitor that offers 10 bits.

| Step | Passes when |
|---|---|
| `ten-on` | both settings are in effect after a restart of the adapter |
| `ten-decode` | HEVC Main 10, VP9 profile 2 and AV1 10-bit clips give the same P010 pictures as software |
| `ten-colour` | all 1024 levels of a P010 picture arrive; RGB is right at 10 bits, and through the video processor |
| `ten-cable` | HDMI was set to 10 bits and did not fall back; where the VOP2's register is read back, it does not cut to 8 bits |
| `ten-plane` | the VOP2's window reads 10-bit pixels. On the RK3588 it does not, and the step is a SKIP that says so ([HDR10.md](HDR10.md)) |
| `ten-desktop` | the desktop and a window are right meanwhile |

## Direct3D 11's corrections

```
powershell -ExecutionPolicy Bypass -File C:\mali\board-test.ps1 -Mode d3d11 -AllowBlackScreen
```

About 35 minutes. Compares `UmdD3D11Fixes` 0 with 111
([D3D11-FL11.md](D3D11-FL11.md)) and puts the setting back at the end. Copy
the artifact `d3d11-tests` to `C:\mali\d3d11` first (folders `arm64`, `x64`
and `x86`), and `m5test.exe` for the hang.

| Step | Passes when |
|---|---|
| `d11-off`, `d11-on` | the value is set, and a program started now gets it |
| `d11-off-video` | Edge plays local AV1, H.264, HEVC and VP9 clips for 10 s each. The result names the decoder and the dropped frames. A codec this Edge does not have is named, not counted |
| `d11-on-video` | the same codecs play, with the same decoder, without more dropped frames or a slower desktop than with 0 |
| `d11-off-webgl`, `d11-on-webgl` | the WebGL page is right, and with 111 not slower to appear or to draw |
| `d11-arm64`, `d11-x64`, `d11-x86` | `cstest` and `d3d11gaps` give WARP's results as a program of each kind; x64 and x86 run in Windows' emulator |
| the steps of quick | as above, with 111 |
| `d11-hang` | the GPU comes back from a job that never ends, and compute shaders are right afterwards |
| `back` | the settings are as before |

Not covered: whether pages look right, and long browsing.

## What only a person can judge

- That the monitor shows a picture, in the right colours, without flicker.
  The tests read what Windows composes, not what leaves the connector.
- That the monitor receives 10 bits: its own menu says so. The test has the
  driver's record of the mode set and one register, not the PHY's.
- How a pause of two seconds feels.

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
