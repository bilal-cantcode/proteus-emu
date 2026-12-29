# .ebl sample pool — two independent splitting problems

The `.ebl` reader has to cope with **two** separate axes of variation. They get confused with each
other easily. The Go reference parser handles the first and not the second.

## Axis 1 — channels within one sample (mono / split stereo)

Already handled by the Go reference (`internal/ebl/parser.go`, ~line 440):
two channel data blocks are described by offset/size pairs in the data header.
Both sizes equal and zero means **mono** — the real length is then recovered from a different
pair of header fields. Both non-zero and equal means **split stereo**, channel 1 then channel 2,
not interleaved. Unequal and non-zero is an error case.

This is what the original brief meant by "mono and interleaved/split stereo". It is a solved
problem — port the logic, keep the mono special case, add a test per bank.

## Axis 2 — samples per file (one-per-file / monolithic container)  ← NOT handled

Verified on disk:

| Bank | SamplePool layout | FORM | E5B0TOC2 | E5S1 chunks |
|---|---|---|---|---|
| Xtreme Lead-1 (and most banks) | 1,372 numbered `.ebl` files | 1 per file | 1 per file | **2** per file |
| Beat Garden | **one** 33 MB `.ebl` | 1 | 1 | **1,534** |

Both files open with the same `FORM` / `E5B0TOC2` / `E5S1` signature, so a reader that trusts the
header shape sees nothing unusual. The difference is the **count**: a per-sample file carries one
sample's worth of `E5S1` header chunks, while Beat Garden carries roughly 767 samples' worth in a
single container with one table of contents at the front.

The Go reference reads one `FORM`, parses one sample's headers, then reads its channel data and
stops. Pointed at Beat Garden it returns **one** sample and silently ignores the other ~766.

### What the C++ reader must do
1. Parse `FORM` + `E5B0TOC2`, then **iterate** `E5S1` entries until the chunk budget is spent,
   rather than assuming exactly one sample.
2. Treat "one sample per file" as the degenerate case of the same loop, not a separate code path.
3. Index samples by their id from the table of contents, not by filename, so both layouts resolve
   the same way when `.exb` keygroups reference them.
4. Memory-map the container. A 33 MB monolith must not be read into the heap per voice.

### Tests required
- Xtreme Lead-1 (split, 1,372 files) — count, names, sample rates, loop points
- Beat Garden (monolithic, 1 file) — must yield ~767 samples, not 1
- Mo'Phatt (1,283 files) and Composer (1,899 files) — largest split pools
- One truncated copy of each layout — must fail cleanly

Owner: engineer-core. Axis 2 is the one that will bite; it is invisible until a count is asserted.
