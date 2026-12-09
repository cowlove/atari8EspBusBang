# Local LLM for log digestion (POC, started 2026-12-09)

Goal: use the user's weekly Claude credits more efficiently by having a local model on a24 read the big logs (pool `stash/*.output`, csim logs, exit reports) and hand back short, line-cited answers. Today this is a CPU-only proof of concept, waiting on a GPU.

Everything lives outside the repo, in `~/llm` and `~/bin` on a24.

## What's installed

| Path | What |
|---|---|
| `~/llm/llama.cpp/` | llama.cpp v1.1.1, built from source with `GGML_NATIVE` (AVX-512 on the 9950X); `build/bin/llama-server`, `llama-bench` |
| `~/llm/models/Qwen3.5-4B-Q4_K_M.gguf` | the model (unsloth's GGUF, 2.5 GB) |
| `~/llm/serve.sh` | starts the server: loopback only (`127.0.0.1:8088`), `nice -n 15`, 8 threads (`LLM_THREADS`, `LLM_THREADS_BATCH`), 32k context (`LLM_CTX`), pid in `~/llm/server.pid` |
| `~/bin/llm-ask` | `grep -an ... log \| llm-ask "question"` or `llm-ask -f file "question"`: numbers the lines, asks for `[L123]` citations, counts tokens exactly through the server's `/tokenize` and refuses input over 28k tokens (no silent truncation); thinking off, temperature 0; logs every call to `~/llm/llm-ask.log` (tokens read, tokens answered, seconds, question) |
| `~/llm/cc_usage.py` | token usage per Claude Code session from the local transcripts (`~/.claude/projects/<project>/*.jsonl`): calls, fresh/cache-write/cache-read/output tokens, a weighted proxy, tool output by tool, `llm-ask` calls and their wall time |
| `~/llm/flag-case` (also `~/bin`) | sets aside a real log question as an A/B case (below) |
| `~/llm/cases/NNN-*/` | the cases: `case.json` and the log(s), gzipped |
| `~/llm/prefilter.py LOG[.gz]` | cuts a console log to what a question needs, with the original line numbers (`N: text`, split on `\n` only, as `grep -n`/`sed -n` count): drops everything before main's first `[NNNNN]` line (build, flash), heap/MMU/bank tables, hex dumps, all screenshots but the last, and after the last DONE all but the crash essentials; lines of a frequent "shape" (digit runs and spacing normalized, seen more than 20 times) keep only their first and last 4, so a rare line (one `E1` among thousands of `E0`) survives. Fixed rules, so an A/B compares models, not filters. The cases went from 24-724 KB to 5-23 KB (~3-13k tokens) |
| `~/llm/ab_run.py --model models/X.gguf [--label L] [--cases 1,3] [--threads 16]` | model-vs-model replay: starts its own `llama-server` on port 8089 (8088 left alone), runs every case through `prefilter.py` and `llm-ask --no-log`, scores the answer against the case's facts, saves answers and speeds to `~/llm/ab_results/<time>-<label>.json`. `--filters-only`: per-case size and whether each fact's evidence survived the filter. `--compare`: all saved runs side by side. The fact score is coarse: read the answers |

Start: `~/llm/serve.sh > ~/llm/server.log 2>&1 &`. Stop: `kill $(cat ~/llm/server.pid)`. Never `pkill -f` a pattern that appears in your own command line: it kills your own shell.

The test pool runs on a24, so the server is niced and capped. During the tests (16 batch threads) the load average reached 8.8; the pool's logs kept advancing and no failure DONEs appeared. 8 threads is the default.

## Measured on a24 (Ryzen 9 9950X, 30 GB, no GPU)

- Prompt processing: 324 tok/s at 8 threads, 463 at 16. Generation: ~17-19 tok/s at either thread count, because generation is limited by memory bandwidth.
- Hex-heavy logs tokenize at ~1.7 chars/token: the 157 KB `.8` exit log was 89k tokens. Whole logs don't fit and would take minutes to read anyway, so a grep/sed prefilter has to come first.

## A/B so far (case 001: `.8`'s `-17 6502 BRK` run, 2026-12-07)

- **The exit report alone** (~6k tokens, 32 s): it got the exit code, run time, PORTB `af`, D1FF `02`, cart bank, NMIEN `40` and halt_/irq_ right, with correct line citations. It made two misreadings: it called the read-ring head count `58500269` "a read at address", and it said the BRK came "after DONE" (the BRK trap produced the DONE). It listed the last writes without the project knowledge to interpret them (`W0100-0103` is the stack-wait setup, `$D41E` the driver's NMIEN mirror).
- **"Anything abnormal in the boot?"** (~7k tokens, 17 s): it answered "nothing". grep found the link's `err 1`, which the model passed over. That excerpt had no planted fault, so its recall is untested.

Takeaway: it's good at extraction with citations, weak at interpretation. Always spot-check one or two cited lines.

## Where the credits actually go (from `cc_usage.py`)

- About 75% of weighted usage is **cache reads**: every API call re-reads the whole conversation. Long sessions averaged 270-370k tokens of context per call.
- So a log excerpt costs its size × 0.1 × the number of calls after it, until the session is cleared. Keeping log text out of the conversation matters more than the one-time read.
- Bigger levers than the local model:
  - clear the session between unrelated tasks;
  - keep the fixed startup context small. AGENTS.md was trimmed from 82 KB to 47.5 KB on 2026-12-09, with TODO.md and the `docs/` files split out. MEMORY.md is still 15 KB and due for a prune.
- Check: the first call of a fresh session (cache write + cache read) was 86k tokens on 2026-12-09, before the trim.

The weights in `cc_usage.py` are API list-price ratios (cache read 0.1x, 1 h cache write 2x, output 5x). That's a proxy: how subscription limits weigh these isn't published. `/usage` in Claude Code shows the real weekly position.

## Collecting A/B cases (the ongoing part)

Whenever Claude answers a real question by reading a log, it saves the case and says so in one line ("flagged as case NNN"; the agent's memory note `flag-log-cases` holds the instruction):

```
flag-case --log <path> --question "<as it arose>" --fact "-17" --fact-re "PORTB\W{0,6}\$?af" --notes "<what was read, how long>"
```

Facts are verified substrings or regexes that a correct answer must contain, so scoring is mechanical. Skipped: trivial greps (DONE tallies) and questions that needed code or hardware state beyond the log. The user can flag one too ("flag that one").

**Model vs model** (which model, and so which card): `ab_run.py` (above). Five cases since 2026-12-09: 001 .8 `-17` BRK (state at the trap), 002 .8 `-3` (screen, 0 I/O, a buried `unknown key //D1` config warning), 003 .5 `-10` CORE1_HANG (vector loop at `$FFFE`, the `refresh_` stuck-low warning), 004 .7 `-2` (STRESS bank tests, 53 I/O), 005 a clean 5.5 h .7 run (negative control: no invented failures). First run, Qwen3.5-4B on the CPU: 15/23 facts, 158 s for all five; its misses were real misreadings (a refresh counter as the I/O count, core 1's PC as a 6502 address, the `refresh_` warning passed over).

Same day, the 24 GB vs 32 GB question (CPU, 16 threads; facts after `--rescore`; answers read by hand):

| Model | Size | Facts | Time, 5 cases | Prompt / gen tok/s (CPU) |
|---|---|---|---|---|
| Qwen3.5-4B Q4_K_M | 2.7 GB | 16/22 | 158 s (8 threads) | ~300 / ~17 |
| Qwen3.5-27B Q4_K_M (fits 24 GB) | 16.7 GB | 19/22 | 661 s | ~74 / 3.4 |
| Qwen3.5-27B Q6_K (needs 32 GB) | 22.5 GB | 20/22 | 642 s | ~96 / 2.7 |
| Qwen3.5-35B-A3B Q4_K_M (MoE, 3B active) | 22.0 GB | 17/22 | 185 s | ~260 / ~17 |

- Q6 over Q4 is one fact (Q6 quoted the `-17`): no case for 32 GB from quality yet. Five cases is a small sample.
- Every model, big or small, called core 1's ESP32 PC (`0x4037e484`) the 6502's and missed the `$FFFE/$FFFF` vector loop in case 003: missing domain knowledge, not size. The glossary (below) is the likelier fix.
- The MoE runs at 4B-like speed on the CPU (3B active) with 27B-like answers, a little less careful (case 002: "the log does not state the I/O", with `ioCount 0` in it). Usable on the CPU today.

**Claude with vs without `llm-ask`, still to write once there are more cases:** run each case through headless Claude Code (`claude -p --output-format json`, which reports usage and duration) twice, once allowed to use `llm-ask` and once not. Compare tokens, wall time and the fact score. Expect it to cost about 2 short sessions per case.

## GPU plan

Research 2026-12-09 (sources: llama.cpp's CUDA scoreboard summaries, eBay sold medians; prices were high and falling from November peaks):

| | RTX 3090 | RTX 4090 | RTX 5090 |
|---|---|---|---|
| Prompt, 7B Q4_0 (tok/s) | 5,560 | 14,771 | 14,970 |
| Generation, 7B (tok/s) | 162 | 189 | 300 |
| Generation, 27B Q4_K_M (tok/s) | 39 | 44 | 71 |
| VRAM / power | 24 GB / 350 W | 24 GB / 450 W | 32 GB / 575 W |
| Used, Dec 2026 | ~$1,050-1,650 | ~$3,250 | ~$6,400 |

- A typical case (a 6k-token excerpt and a 300-token answer with a 27B model) would take about 12 s on a 3090, 8 s on a 4090 and 6 s on a 5090. The 4B model on the CPU takes about 32 s.
- **Pick: a used 3090.** Most of the gain over the CPU comes from having a GPU at all. The 4090 mostly speeds up prompt reading, and our answers are short. The 5090 is only worth it if 27B-class models prove too weak.
- **The 1050 Ti on hand isn't worth fitting:** 4 GB, 112 GB/s, and Pascal is on NVIDIA's frozen legacy driver branch.
- **3090 buying notes:** half its memory sits on the back of the board, so prefer Founders Edition, TUF, Strix or Suprim, or a card with replaced pads. Ask the seller for memory-junction temperatures under load (under 95 °C is good). Check a24's PSU (≥850 W advised, or power-limit to about 270 W with `nvidia-smi -pl`, which costs little here) and case clearance (3 slots, 30-34 cm). The Ryzen's iGPU keeps the display.
- **When it arrives:** rebuild llama.cpp with CUDA, add `-ngl 99` to `serve.sh`, add a memory-temperature check, move to a 9B-27B model, and rerun the saved cases.

## Next steps

1. Fixed prefilter scripts for the common questions (exit report, the `io:` trend, `HALT_*` lines), feeding `llm-ask`.
2. A short project glossary in `llm-ask`'s system prompt (`W0100`, `$D41E`, the read head, DONE flags), to fix the misreadings seen in case 001.
3. The replay harness, once there are enough cases.
4. Prune MEMORY.md.
5. Don't write a skill or rely on the model until the A/B shows a net saving.
