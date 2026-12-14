<div align="center">

# ticklab

**A deterministic, replay-driven C++20 pipeline for high-frequency market data and automated order execution.**

**Tick capture → lock-free IPC → moving-average strategy → CTP order gateway.**
Everything is replayable from a flat `tick.log` — no live feed required for backtest or demo.

![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C?logo=c%2B%2B&logoColor=white)
![Platform](https://img.shields.io/badge/platform-Linux%20%7C%20WSL2-Apple?logo=linux)
![License](https://img.shields.io/badge/license-MIT-informational)
![Build](https://img.shields.io/badge/build-CMake%20%7C%20Make-brightgreen)
![Status](https://img.shields.io/badge/status-experimental-orange)

[Architecture](#architecture) · [Quick Start](#quick-start) · [Configuration](#configuration) · [Benchmarks](#benchmarks) · [Replay Determinism](#replay-determinism) · [Security](#security)

</div>

---

## Why ticklab

Most retail trading skeletons are either toy scripts (no IPC, no replay, no reproducibility) or vendor-locked fat frameworks. ticklab sits in between:

- **Deterministic** — a run is a pure function of `tick.log`. Same input ⇒ same signal sequence ⇒ same order sequence. Replay the same log N times and diff the emitted signals.
- **Decoupled** — market-data capture and order execution are **separate processes** talking over a Unix domain socket. Either can restart without taking down the other.
- **Lock-free hot path** — the capture→strategy hand-off uses a single-producer ring buffer with acquire-release atomics, no mutex on the critical path. A `std::mutex` variant is kept side-by-side for A/B measurement (`bench_queue`).
- **Minimal surface** — ~2 kLOC of core C++. No Boost, no heavy middleware. Just the CTP SDK for the gateway.

> ⚠️ **Experimental / educational.** Targets the **OpenCTP 7×24 public simulated environment**. Do **not** point it at a production broker account without a security review — see [Security](#security).

---

## Architecture

```
 CTP Market Data ──► ┌──────────────────┐
 (or tick.log replay)  │   quote_proc     │
                       │ • capture/replay │
                       │ • ring buffer    │
                       └────────┬─────────┘
                                │ Unix domain socket  (/tmp/strategy_sock)
                                │ TradeSignalMsg { code, side, price, qty }
                       ┌────────▼─────────┐
                       │   trade_proc     │
                       │ • MA strategy    │
                       │ • signal dedup   │
                       │ • risk gate stub │
                       └────────┬─────────┘
                                │ CTP TraderApi
                       ┌────────▼─────────┐
                       │ OpenCTP 7×24 sim │
                       │ OnRtnOrder/Trade │
                       └──────────────────┘
```

| Stage | Binary | Responsibility |
|---|---|---|
| Capture / Replay | `quote_proc` | Subscribe to CTP MD or replay `tick.log` at a fixed rate; publish ticks into the ring buffer |
| Strategy + Gateway | `trade_proc` | Consume signals, run MA strategy with dedup, translate into CTP orders |
| Data gen | `gen_fake` | Produce a synthetic `tick.log` (optionally pinned to one instrument) for offline runs |
| Benchmark | `bench_queue` | A/B the lock-free ring vs the mutex queue |

---

## Quick Start

### Prerequisites

- A C++20 toolchain (g++ ≥ 10 / clang++ ≥ 12)
- Linux or WSL2 (Unix domain sockets; the hot path is Linux-native)
- The CTP API SDK (`libthostmduserapi_se.so`, `libthosttraderapi_se.so`) at `CTP_DIR` — **only** if you want the live gateway. Offline replay needs no SDK.

### Build

```bash
git clone https://github.com/Palette-ch/ticklab.git && cd ticklab

# pure offline build (no CTP SDK — dry-run mode)
make

# with the real CTP gateway
make HAVE_CTP=1 CTP_DIR=/opt/ctp
```

Artifacts land in `bin/`: `gen_fake`, `quote_proc`, `trade_proc`, `bench_queue`.

### Run a replay (no broker connection needed)

```bash
# 1. generate a small deterministic fixture pinned to instrument TEST
./bin/gen_fake tick.log 200 1 TEST

# 2. terminal A — strategy + trade gateway
export LD_LIBRARY_PATH=/opt/ctp/lib:$LD_LIBRARY_PATH
./bin/trade_proc --ctp --sock /tmp/strategy_sock

# 3. terminal B — once login succeeds:
./bin/quote_proc --replay tick.log --speed 20 --sock /tmp/strategy_sock
```

Expected on **terminal A**:

```
[td] OnFrontConnected
[td] OnRspUserLogin ErrorID=0 msg=成功
[td] OnRspSettlementInfoConfirm ErrorID=0
[trade] quote_proc connected (dry=0 ctp=1)
[trade] seq=1 BUY TEST price=10 qty=100
[ctp] ReqOrderInsert TEST ret=0
[ctp] OnRtnOrder TEST status=a msg=...      # accepted into the book
[ctp] OnRtnOrder TEST status=3 msg=...      # reported  ← acceptance criterion #4
```

`--speed` controls replay rate (N × real-time; a very large value drains instantly).
Omit `--ctp` to run `trade_proc` in **dry-run** mode — no SDK, no network.

> **Price tick size:** the `TEST` instrument uses an integer minimum price increment, so order prices are rounded to a whole number (`10.006` → `10`). A non-integer price is rejected by CTP with `ErrorID=1007`.

---

## Configuration

### Runtime flags

| Flag | Used by | Purpose |
|---|---|---|
| `--ctp` | `trade_proc` | Enable the real CTP gateway (omit for dry-run) |
| `--sock <path>` | both | Unix domain socket path (default `/tmp/strategy_sock`) |
| `--replay <file>` | `quote_proc` | Replay a `tick.log` instead of subscribing to a live feed |
| `--speed <N>` | `quote_proc` | Replay rate multiplier |

### Credentials

 Credentials for the **public 7×24 simulation** are hard-coded in `include/ctp_gateway.hpp`:

```cpp
static const char* CTP_BROKER = "";        // TTS does not validate BrokerID
static const char* CTP_USER   = "*****";   // 7×24 simulation account
static const char* CTP_PASS   = "123456";  // public simulation password
```

These are the **published OpenCTP 7×24 test credentials** — a public simulated environment carrying no real funds, so committing them leaks no secret. If you rotate to your own or a production account, **do not hard-code** — read from the environment instead (see [Security](#security)).

---

## Benchmarks

The capture→strategy hand-off ships two implementations, selected at build time.

| Queue | Throughput (M msg/s) | p50 latency (ns) | p99 latency (ns) |
|---|---|---|---|
| `SpscRing` (lock-free, acquire-release) | *measure me* | *measure me* | *measure me* |
| `MutexQueue` (`std::mutex` + `std::queue`) | *measure me* | *measure me* | *measure me* |

Reproduce on your hardware:

```bash
make bench
./bin/bench_queue --msgs 10000000 --readers 1
```

Fill the table with your own numbers before publishing — they are hardware- and compiler-dependent.

---

## Replay Determinism

**Acceptance criterion #5:** the same `tick.log` must yield the same open/close signal sequence across runs.

Replay the fixture several times, capture the `SIGNAL`/`[trade]` lines each run, and diff them:

```bash
for i in 1 2 3; do
  ./bin/quote_proc --replay tick.log --speed 20 --sock /tmp/strategy_sock > run_$i.log 2>&1
done
grep -E "SIGNAL|\[trade\]" run_1.log > s1.txt
grep -E "SIGNAL|\[trade\]" run_2.log > s2.txt
grep -E "SIGNAL|\[trade\]" run_3.log > s3.txt
diff s1.txt s2.txt && diff s2.txt s3.txt && echo "PASS: signal sequences identical across 3 replays"
```

No diff output + `PASS` = determinism holds.

---

## Project Layout

```
include/
  tick.hpp          # AStockTick, TradeSignalMsg — the IPC wire format
  ctp_gateway.hpp   # MdGateway + TraderGateway (CTP SPI impls)
  queue.hpp         # SpscRing (lock-free) + MutexQueue (baseline)
src/
  quote_proc.cpp    # capture / replay entry
  trade_proc.cpp    # strategy + order entry
  gen_fake.cpp      # synthetic fixture generator
  bench_queue.cpp   # queue A/B benchmark
Makefile
```

---

## Security

- The **7×24 OpenCTP** environment is public and simulated. The hard-coded credentials are the published test credentials and carry **no real funds** — committing them leaks no secret.
- That said, **never hard-code a production password.** Before pointing this at a real broker:
  - read `CTP_USER` / `CTP_PASS` / `CTP_BROKER` from the environment (e.g. `getenv`), not source;
  - add an order-rate limiter and a daily loss cap in the `trade_proc` risk gate;
  - treat the Unix socket as trusted-local only; enable TLS where the SDK supports it.
- Keep `*_flow/` (log directories) and any local `.env` out of git.

---

## Roadmap

- [ ] Credentials via environment variables + `.env.example`
- [ ] Pluggable strategy interface (MA is hard-coded today)
- [ ] Prometheus metrics exporter for queue depth / order latency
- [ ] Order-state machine with idempotent recovery across restarts

---

## Contributing

Issues and PRs welcome. Please:

- Keep the hot path allocation-free; run `make bench` before/after.
- Verify replay determinism (see [Replay Determinism](#replay-determinism)) — it's a hard gate.
- Never commit real credentials or `*_flow/` artifacts.

---

## License

MIT © ticklab contributors. The CTP SDK is proprietary software of its respective vendor and is **not** redistributed here.

*Built for learning market-microstructure and low-latency systems. Not financial advice.*
