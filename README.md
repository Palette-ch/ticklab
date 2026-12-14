# ticklab
<div align="center">

# ticklab

**A deterministic, replay-driven C++20 pipeline for high-frequency market data and automated order execution.**

Tick-capture → lock-free IPC → moving-average strategy → CTP order gateway.
Fully replayable from a flat log — no live feed required for backtest or demo.

![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C?logo=c%2B%2B&logoColor=white)
![Platform](https://img.shields.io/badge/platform-Linux%20%7C%20WSL2-Apple?logo=linux)
![License](https://img.shields.io/badge/license-MIT-informational)
![Build](https://img.shields.io/badge/build-CMake%20%7C%20Make-brightgreen)
![Status](https://img.shields.io/badge/status-experimental-orange)

[Architecture](#architecture) · [Quick Start](#quick-start) · [Configuration](#configuration) · [Benchmarks](#benchmarks) · [Replay Determinism](#replay-determinism) · [Contributing](#contributing)

</div>

---

## Why ticklab

Most retail trading skeletons are either **toy scripts** (no IPC, no replay, no reproducibility) or **vendor-locked fat frameworks**. ticklab sits in between:

- **Deterministic** — every run is a pure function of `tick.log`. Same input ⇒ same signal sequence ⇒ same order sequence. Verifiable by [`verify_repro.sh`](verify_repro.sh).
- **Decoupled** — market-data capture and order execution are separate processes talking over a Unix domain socket. One can crash and restart without the other.
- **Lock-free hot path** — the single-producer / multi-consumer ring buffer on the capture→strategy boundary uses acquire-release atomics, no mutex on the critical path. A mutex-based variant is kept side-by-side for A/B measurement.
- **Minimal surface** — ~2 kLOC of core C++. No Boost, no heavy middleware. Just the CTP SDK for the gateway.

> ⚠️ This is an **experimental / educational** project. It targets the OpenCTP 7×24 **simulated** environment. Do **not** point it at a production broker account without a security review — see [Security](#security).

---

## Architecture

```
                         ┌────────────────────────┐
   CTP Market Data  ───► │  quote_proc            │
   (or tick.log replay)  │  • capture / replay    │
                         │  • ring buffer (SPSC)  │
                         └───────────┬────────────┘
                                     │ Unix domain socket  (/tmp/strategy_sock)
                                     │  TradeSignalMsg { code, side, price, qty }
                         ┌───────────▼────────────┐
                         │  trade_proc            │
                         │  • MA strategy         │
                         │  • signal dedup        │
                         │  • risk gate (stub)    │
                         └───────────┬────────────┘
                                     │ CTP TraderApi
                         ┌───────────▼────────────┐
                         │  OpenCTP 7×24 (sim)    │
                         │  OnRtnOrder / Trade    │
                         └────────────────────────┘
```

| Stage | Binary | Responsibility |
|-------|--------|----------------|
| Capture / Replay | `quote_proc` | Subscribe to CTP MD or replay `tick.log` at a fixed rate; publish ticks into the ring buffer |
| Strategy + Gateway | `trade_proc` | Consume ticks, compute moving averages, emit signals, translate them into CTP orders |
| Data gen | `gen_fake` | Produce a synthetic `tick.log` (optionally pinned to a single instrument) for offline runs |

---

## Quick Start

### Prerequisites

- A C++20 toolchain (`g++ ≥ 10` / `clang++ ≥ 12`)
- Linux or WSL2 (Unix domain sockets + `eventfd`; macOS works with a kqueue shim)
- The [CTP API](https://www.openctp.cn/) SDK (`libthostmduserapi.so`, `libthosttraderapi.so`) placed at `CTP_DIR`

### Build

```bash
git clone https://github.com/<you>/ticklab.git && cd ticklab

# pure offline build (no CTP SDK needed — dry-run mode)
make

# with the real CTP gateway
make HAVE_CTP=1 CTP_DIR=/opt/ctp
```

Artifacts land in `bin/`.

### Run a replay (no broker connection needed)

```bash
# 1. generate a small deterministic fixture pinned to instrument TEST
./bin/gen_fake tick.log 200 1 TEST

# 2. terminal A — strategy + trade gateway
export LD_LIBRARY_PATH=/opt/ctp/lib:$LD_LIBRARY_PATH
./bin/trade_proc --ctp --sock /tmp/strategy_sock

# 3. terminal B — once login succeeds (OnRspSettlementInfoConfirm ErrorID=0):
./bin/quote_proc --replay tick.log --speed 20 --sock /tmp/strategy_sock
```

Expected on terminal A:

```
[td] OnRspUserLogin ErrorID=0
[td] OnRspSettlementInfoConfirm ErrorID=0
[trade] seq=1 BUY TEST price=10.000 qty=100
[ctp] ReqOrderInsert TEST ret=0
[ctp] OnRtnOrder TEST status=a   # accepted
[ctp] OnRtnOrder TEST status=3   # reported
```

`--speed` controls replay rate (`N` × real-time; `100000` ≈ drain instantly). Omit `--ctp` to run in dry-run mode with no SDK and no network.

---

## Configuration

Everything sensitive is read from the environment — **never commit credentials**.

| Variable | Required | Default | Purpose |
|----------|----------|---------|---------|
| `CTP_BROKER_ID` | for gateway | _(empty)_ | Broker ID (OpenCTP ignores it) |
| `CTP_USER_ID` | for gateway | — | Account |
| `CTP_PASSWORD` | for gateway | — | Password |
| `CTP_MD_FRONT` | no | — | Market-data front address |
| `CTP_TD_FRONT` | no | — | Trade front address |
| `LD_LIBRARY_PATH` | for gateway | — | Must include the CTP SDK `lib/` |

Copy `.env.example` to `.env`, fill it in, and `source` it before launching. `.env` and any `*_flow/` directory are git-ignored.

---

## Benchmarks

The capture→strategy hand-off has two implementations selectable at build time.

| Queue | Throughput (M msg/s) | p50 latency (ns) | p99 latency (ns) |
|-------|----------------------|------------------|------------------|
| `SpscRing` (lock-free, acquire-release) | _measure me_ | _measure me_ | _measure me_ |
| `MutexQueue` (`std::mutex` + `std::queue`) | _measure me_ | _measure me_ | _measure me_ |

Reproduce on your hardware:

```bash
make bench
./bin/bench_queue --msgs 10000000 --readers 1
```

Fill in the table with your numbers before publishing — they are hardware- and compiler-dependent.

---

## Replay Determinism

Acceptance criterion #5: *the same tick log must yield the same open/close sequence across runs.*

```bash
./verify_repro.sh tick.log 3
# → run 1 OK  run 2 OK  run 3 OK
# → PASS: signal sequences identical across 3 replays
```

The script replays the fixture N times, hashes each emitted signal sequence, and fails loudly on any divergence.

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
```

---

## Security

- The 7×24 OpenCTP environment is **public and simulated**. Accounts carry no real funds, but **never hard-code a password**.
- `include/ctp_gateway.hpp` must read `CTP_PASSWORD` from the environment. If you keep a local default for convenience, make sure it is stripped before any `git push` — see [`.gitignore`](.gitignore).
- If you ever rotate to a production account: enable TLS where the SDK supports it, add an order-rate limiter and a daily loss cap in the `trade_proc` risk gate, and treat the socket as trusted-local only.

---

## Roadmap

- [ ] CMake presets + vcpkg manifest for the CTP SDK
- [ ] Pluggable strategy interface (MA is hard-coded today)
- [ ] Prometheus metrics exporter for queue depth / order latency
- [ ] Order-state machine with idempotent recovery across restarts

---

## Contributing

Issues and PRs welcome. Please:

1. Keep the hot path allocation-free; run `make bench` before/after.
2. Run `./verify_repro.sh` — determinism is a hard gate.
3. Never commit credentials or `*_flow/` artifacts.

---

## License

[MIT](LICENSE) © ticklab contributors. The CTP SDK is proprietary software of its respective vendor and is **not** redistributed here.

---

<div align="center">

<sub>Built for learning market-microstructure and low-latency systems. Not financial advice.</sub>

</div>
