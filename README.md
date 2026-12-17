# queuepoint

A C++20 engine that replays Nasdaq ITCH 5.0 market data, rebuilds full-depth order books,
and simulates trading strategies against them. **All data here is synthetic**: a seeded
generator writes order flow in the ITCH 5.0 binary format. The parser follows the published
field layout but has not been run on a real Nasdaq day, and every fill is simulated.

![Million messages per second: Apple M2 5.7 to 12.8, Linux CI runner 4.6 to 7.3 with open addressing](docs/results.svg)

## Two problems, measured

**1. Fill-on-touch overstates fills.** The easy way to backtest a resting order is to fill it
as soon as a trade prints at its price. Real exchanges match in price-time order: shares that
were queued first trade first. The queue model tracks the shares ahead of each simulated
order and fills it only once they have traded or been cancelled.

Median fill rate (shares filled while resting / shares that rested) over 10 seeds:

| Strategy | Fill on touch | Queue position |
| --- | ---: | ---: |
| TWAP, 1 s per child order | 92.0% | 34.3% |
| TWAP, 5 s per child order | 95.0% | 77.0% |
| Market maker | 84.9% | 46.7% |

Touch was higher on every seed, but the size of the error depends on how long an order waits:
with 5 s per child, most of the queue ahead has time to clear. TWAP posts the same orders
under both models (same time, price and size; the program checks this), so its difference comes only from the fill rule.
It also pays more under the queue model on every seed, because what does not fill crosses
the spread. The maker's quotes react to its own fills, so its two runs diverge.
Raising latency from 50 us to 20 ms barely moves the TWAP (33.7% under the queue model) and raises
the maker to 57.7%, because late cancels leave its quotes exposed for longer; its median P&L falls.

**2. Order lookups dominate book building.** Every execute, cancel and replace names an order
by its 64-bit reference number. Swapping `std::unordered_map` for a preallocated open-addressing
table, with nothing else changed:

| One thread, million messages/s | Median | Min | Max |
| --- | ---: | ---: | ---: |
| Parse only | 72.62 | 58.51 | 75.12 |
| Parse + books, `std::unordered_map` | 5.73 | 5.30 | 6.83 |
| Parse + books, open addressing | 12.80 | 11.63 | 13.36 |

That is 2.23x on an Apple M2 (8 GB, macOS, Apple clang 21, `-O3`), 6.0 million messages,
100 symbols, about 500,000 resting orders, 11 repetitions with the map order alternated. Both
maps get the same capacity up front and end with identical books. The laptop was shared with
other jobs; a run under heavier load gave 1.92x at lower absolute speeds
(`results/bench-apple-m2-loaded.txt`).

The gain is smaller elsewhere. On a GitHub Actions Linux runner (GCC 15) the same flow went from
4.58 to 7.30 million messages/s, 1.59x over 5 repetitions (`results/bench-linux-ci.txt`), and with
200,000 resting orders instead of 500,000 a CI run gave only 1.17x: probably because
a smaller map misses cache less.

## Run it

Needs CMake 3.20+ and a C++20 compiler.

```
cmake -B build && cmake --build build -j
ctest --test-dir build

./build/queuepoint fills --slice-ms 1000     # results/fills-slice-1000ms.txt
./build/queuepoint fills --slice-ms 5000     # results/fills-slice-5000ms.txt
./build/queuepoint bench --reps 11           # results/bench-apple-m2.txt
./build/queuepoint gen --out day.itch --messages 1000000
./build/queuepoint replay --in day.itch      # reports malformed, rejected, truncated
```

`bench` needs roughly 300 MB of memory. `fills` and `gen` are deterministic for a seed.

## How it works

- `itch.hpp`: frames and parses S, R, A, F, E, C, X, D, U and P messages. Payload length is
  checked against the type before any field is read; other types are skipped.
- `order_map.hpp`: the two maps, behind one interface.
- `book.hpp`: `Books<Map>` keeps every order and its aggregated price levels. A message that
  does not fit the book (unknown order, duplicate, too many shares) is rejected and changes nothing.
- `generator.hpp`: adds, cancels, replaces and aggressive orders around a fair value that moves
  randomly. It keeps its own queues, so executions always hit the order that is first in line.
- `simulator.hpp`: holds simulated orders, applies latency to orders and cancels, and fills.
- `strategies.hpp`: a TWAP buyer and a market maker that quotes the touch with an inventory limit.

### Fill rules

ITCH identifies every order, so cancels need no guess about where in the queue they happened:
an order that arrived before ours is ahead, one that arrived later is behind, and a replace goes
to the back. When history trades against an order behind ours, at our price or a worse one, the
simulated order takes those shares. A sell order arriving at or below our bid (or the reverse)
also fills it. The shares of one trade are never given to two simulated orders.

The assumption that remains is that history does not react: our orders never change what others
did, and shares we take are still traded by the historical order too.

## Tests

`cmake -B build-san -DCMAKE_BUILD_TYPE=Debug -DQP_SANITIZE=ON` builds them with ASan and UBSan,
as CI does.

- Parser: messages written byte by byte from the spec, every possible truncation of a stream,
  and random bytes.
- Maps: random operations compared with `std::unordered_map`, in tables kept small so that
  clusters wrap around the end.
- Books: compared after every message with a slow reference book that recomputes each level, on
  generated flow and on mostly invalid messages.
- Simulator: one scenario per fill rule and for latency, plus a check that recounts the shares
  ahead from the full order list after every message.

CI also runs `fills --check` and `bench --check`, which fail if touch does not overstate fills
on every seed, if the two maps produce different books, or if open addressing is not faster.

## Design choices

- **Backward-shift deletion, not tombstones.** Nearly every order is eventually deleted, so
  tombstones would accumulate and lengthen probes. The cost is moving a few entries per delete.
- **Table at most half full.** Short probes for more memory. It grows if the estimate was low.
- **Price levels in a sorted vector, best price last.** Activity is near the best price, so
  inserts and scans are short. A book with thousands of active far levels would suit a tree better.
- **Simulator stops on bad input; `replay` counts it and continues.** Fills computed on a wrong
  book would look valid.
- **Ties go to history.** An order that arrives at the same nanosecond as a market event queues
  behind it.

## What this does not do

- No real market data. The fill rates describe this generator, not any stock. Flow parameters
  were set by looking at price range, spread and trade share, before fill rates were measured.
- The market maker's P&L in `results/` ignores fees and says nothing about profitability.
- Latency is one constant for orders and cancels. Market data and fill reports arrive instantly.
- Trades against hidden orders (P) are parsed but do not fill anything. There are no auctions,
  halts, broken trades or other venues.
- No hardware-counter profile. The claim about lookups rests on the swap above: changing only
  the map removed about 55% of the time per message on the M2.
- The Linux figures come from a shared virtual machine, not dedicated hardware.

MIT licensed.
