# Can one program reach another's GPU memory?

Yes, today, on every chip, with one exception that is off by default.

| Chip | GPU | Setting | Address spaces | Another program's memory |
|---|---|---|---|---|
| RK3566, RK3576 | Mali-G52, job manager | none | one (AS 0) for everybody | readable and writable by address |
| RK3588 | Mali-G610, CSF | `G610ProcessAs` 0 (default) | one VM for everybody, Vulkan groups too | readable and writable by address |
| RK3588 | Mali-G610, CSF | `G610ProcessAs` 1 | one VM per process | out of reach; a try is an MMU fault that ends the work of the one who tried |

How the setting works: [GPU-PROCESS-AS.md](GPU-PROCESS-AS.md).

What this means:

- GPU addresses are given out once for the whole system, so two programs
  never have different buffers at one address. A program has to know or
  guess another's address (32 MB to 4 GB), and its job is then not checked.
- Pages of buffers that are gone or not resident are not mapped, and VidMm
  and the drivers hand out memory zeroed: nothing is found there.
- The CPU side is separate: handles are per process, and no request maps
  another program's buffer.
- The video decoder has its own IOMMU directory per session, on every chip.
- The G52 rules: executable buffers lie in one 16 MB window each, all others
  are marked not executable. That is no protection between programs: every
  page is readable and writable.

## Tests

- `isotest.exe` on a board: two programs, a secret, and what this chip and
  setting should give (PASS as expected, FAIL otherwise).
- `isotest.exe --many 12 30 2`: twelve programs at once for 30 s, two of them
  faulting all the time. Every job of the other ten must come out right.
- `board-test.ps1 -Mode isolation`: both of the above, and programs that check
  their pictures while another one faults, hangs or takes all memory
  ([BOARD-TEST.md](BOARD-TEST.md)).
- In CI: `tests/g610-host`, on a simulated G610, with and without the setting.
- Also in CI: `tests/malikm-host`, a simulated G52, where the second program's
  job writes into the first one's buffer. It says so when that changes.
