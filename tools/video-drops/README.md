# video-drops: which film drops frames, and why

One film in H.264, HEVC, VP9 and AV1, each 1080p30, 1080p60 and 2160p30, each
with and without sound, played in Edge or Chrome for five minutes without a
loop. Made to find out why some 1080p clips dropped frames on the TaishanPi
4M: the clips of the first measurements differed in codec, length, looping
and size at once, so nothing could be concluded.

1. On a PC: `./make-clips.sh -o clips` (Big Buck Bunny, (c) copyright 2008,
   Blender Foundation, www.bigbuckbunny.org, CC BY 3.0, fetched from
   blender.org; hours for all 24). `-m '1080p60'` makes a part of them.
2. Copy `clips` and this directory to the board.
3. On the board's desktop, in a normal PowerShell window:
   `powershell -ExecutionPolicy Bypass -File drops.ps1 -Clips C:\clips -Match 1080p -Rounds 3`

A clip passes with at most 1 frame in 1000 dropped and no stall (the picture
standing still for three frames and at least 100 ms), the first two seconds
left out. `summary.txt` has the settings and the table, `results.csv` one
line for each playback, `results.jsonl` everything: the gaps between frames
in screen refreshes, stalls with their place in the film, decode times
(Chromium's `processingDuration`), each second's frames and drops, the
decoder's name. With `C:\mali\log` there, `umd-log.txt` has what the driver
said: how long drawing waited for queued pictures.

Then change one thing at a time and compare (`-Note` names the run):

| Question | How |
|---|---|
| Is it the codec, or the sound? | the table: the same row with `sound` and `quiet` |
| Do queued decodes hold up drawing? | the file `C:\mali\vdec-sync-all` (every draw waits for all of them, as before Mesa patch 0400); `UmdVideoAsync` 0 (nothing queued) |
| Is it AV1's copy? | `UmdVideoAv1ZeroCopy` 1 or 2; `UmdVideoZeroCopy` 0 with H.264 |
| Is the GPU clock too low? | `GpuDvfs` 0 |
| Is it the browser's way to the screen? | `-ExtraArgs --disable-direct-composition`; `-Browser chrome`; `-FullScreen` |
| Is it dwm? | `tools/windows/hitch-hunt.ps1` at the same time |

`drops.html` can also be opened by hand; it asks for a file.
