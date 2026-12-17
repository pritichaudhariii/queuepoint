#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

#include "qp/book.hpp"
#include "qp/generator.hpp"
#include "qp/strategies.hpp"

namespace {

using namespace qp;
using Buffer = std::vector<std::byte>;

// Deliberately tiny: "--name value" pairs plus the bare flag --check.
class Args {
 public:
  Args(int argc, char** argv) {
    for (int i = 2; i < argc; ++i) {
      const std::string a = argv[i];
      if (a == "--check") {
        check = true;
      } else if (a.rfind("--", 0) == 0 && i + 1 < argc) {
        values_[a.substr(2)] = argv[++i];
      } else {
        throw std::invalid_argument("unexpected argument: " + a);
      }
    }
  }
  std::uint64_t number(const std::string& name, std::uint64_t fallback) {
    const std::string s = text(name, std::to_string(fallback));
    if (s.empty() || s.find_first_not_of("0123456789") != std::string::npos) {
      throw std::invalid_argument("--" + name + " needs a non-negative integer, got: " + s);
    }
    return std::stoull(s);
  }
  std::string text(const std::string& name, const std::string& fallback) {
    const auto it = values_.find(name);
    if (it == values_.end()) return fallback;
    std::string v = it->second;
    values_.erase(it);
    return v;
  }
  void done() const {
    if (!values_.empty()) throw std::invalid_argument("unknown option: --" + values_.begin()->first);
  }
  bool check = false;

 private:
  std::map<std::string, std::string> values_;
};

FlowConfig flow_from(Args& a, FlowConfig c) {
  c.seed = a.number("seed", c.seed);
  c.messages = a.number("messages", c.messages);
  const std::uint64_t symbols = a.number("symbols", c.symbols);
  if (symbols == 0 || symbols > 60'000) throw std::invalid_argument("--symbols must be 1..60000");
  c.symbols = static_cast<std::uint16_t>(symbols);
  c.live_orders = a.number("live", c.live_orders);
  return c;
}

struct ReplayResult {
  std::uint64_t messages = 0, ignored = 0, malformed = 0, rejected = 0;
  bool truncated = false;
  std::uint64_t digest = 0;  // of every price level, to compare final books
  std::size_t open_orders = 0;
  double seconds = 0;
};

double since(std::chrono::steady_clock::time_point t) {
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count();
}

template <class Fn>
void for_each_message(const Buffer& data, ReplayResult& r, Fn&& fn) {
  FrameReader reader(data);
  std::span<const std::byte> payload;
  Message m;
  for (;;) {
    const auto st = reader.next(payload);
    if (st != FrameReader::Status::Frame) {
      r.truncated = st == FrameReader::Status::Truncated;
      return;
    }
    ++r.messages;
    switch (parse_message(payload, m)) {
      case ParseStatus::Ok: fn(m); break;
      case ParseStatus::Ignored: ++r.ignored; break;
      default: ++r.malformed; break;
    }
  }
}

template <template <class> class Map>
ReplayResult replay(const Buffer& data, std::size_t expected) {
  ReplayResult r;
  Books<Map> books(expected);
  const auto t = std::chrono::steady_clock::now();
  for_each_message(data, r, [&](const Message& m) {
    const ApplyStatus s = books.apply(m);
    if (s != ApplyStatus::Ok && s != ApplyStatus::NoBookChange) ++r.rejected;
  });
  r.seconds = since(t);
  r.open_orders = books.order_count();
  for (std::size_t i = 0; i < books.symbol_slots(); ++i) {
    for (const Side side : {Side::Buy, Side::Sell}) {
      for (const Level& l : books.levels(static_cast<std::uint16_t>(i), side)) {
        for (const std::uint64_t v : {std::uint64_t{i}, std::uint64_t{l.price}, l.shares, std::uint64_t{l.orders}}) {
          r.digest = (r.digest ^ v) * 0x100000001B3ULL + 1;
        }
      }
    }
  }
  return r;
}

double median(std::vector<double> v) {
  std::sort(v.begin(), v.end());
  const std::size_t n = v.size();
  return n % 2 == 1 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2;
}

int cmd_gen(Args& a) {
  const FlowConfig c = flow_from(a, {});
  const std::string path = a.text("out", "");
  a.done();
  if (path.empty()) throw std::invalid_argument("gen needs --out FILE");
  const Buffer data = generate_flow(c);
  std::ofstream f(path, std::ios::binary);
  f.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
  f.close();
  if (!f) throw std::runtime_error("cannot write " + path);
  std::printf("wrote %zu bytes of synthetic ITCH 5.0 to %s\n", data.size(), path.c_str());
  return 0;
}

int cmd_replay(Args& a) {
  const std::string path = a.text("in", "");
  a.done();
  std::ifstream f(path, std::ios::binary | std::ios::ate);
  if (!f) throw std::runtime_error("cannot open " + path);
  Buffer data(static_cast<std::size_t>(f.tellg()));
  f.seekg(0);
  f.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()));
  if (!f) throw std::runtime_error("cannot read " + path);
  const ReplayResult r = replay<FlatOrderMap>(data, 1 << 16);
  std::printf("messages %llu, ignored types %llu, malformed %llu, rejected by book %llu, truncated %s, open orders %zu\n",
              (unsigned long long)r.messages, (unsigned long long)r.ignored,
              (unsigned long long)r.malformed, (unsigned long long)r.rejected,
              r.truncated ? "yes" : "no", r.open_orders);
  return r.truncated || r.malformed > 0 || r.rejected > 0 ? 1 : 0;
}

int cmd_bench(Args& a) {
  FlowConfig c;
  c.seed = 7;
  c.symbols = 100;
  c.messages = a.check ? 1'500'000 : 6'000'000;
  c.live_orders = a.check ? 2'000 : 5'000;
  c = flow_from(a, c);
  const std::uint64_t reps = a.number("reps", a.check ? 3 : 9);
  a.done();
  if (reps == 0) throw std::invalid_argument("--reps must be positive");
  const Buffer data = generate_flow(c);
  const std::size_t expected = c.symbols * c.live_orders;

  std::vector<double> parse, with_std, with_flat;
  ReplayResult last_std, last_flat;
  for (std::uint64_t i = 0; i < reps; ++i) {
    ReplayResult p;
    std::uint64_t sink = 0;
    const auto t = std::chrono::steady_clock::now();
    for_each_message(data, p, [&](const Message& m) { sink += m.ref ^ m.shares ^ m.price; });
    const double s = since(t);
    if (sink == 0) throw std::logic_error("parse loop did nothing");
    parse.push_back(double(p.messages) / s / 1e6);
    // Alternate the order so drift or cache warmth does not favour one map.
    for (int k = 0; k < 2; ++k) {
      if ((i + std::uint64_t(k)) % 2 == 0) {
        last_std = replay<StdOrderMap>(data, expected);
        with_std.push_back(double(last_std.messages) / last_std.seconds / 1e6);
      } else {
        last_flat = replay<FlatOrderMap>(data, expected);
        with_flat.push_back(double(last_flat.messages) / last_flat.seconds / 1e6);
      }
    }
  }
  std::printf("synthetic flow: %llu messages, %u symbols, %.1f MB, %zu orders open at the end\n",
              (unsigned long long)last_flat.messages, unsigned(c.symbols), double(data.size()) / 1e6,
              last_flat.open_orders);
  std::printf("one thread, %llu repetitions, million messages per second\n\n", (unsigned long long)reps);
  std::printf("%-34s %8s %8s %8s\n", "", "median", "min", "max");
  const auto row = [](const char* name, const std::vector<double>& v) {
    std::printf("%-34s %8.2f %8.2f %8.2f\n", name, median(v), *std::min_element(v.begin(), v.end()),
                *std::max_element(v.begin(), v.end()));
  };
  row("parse only", parse);
  row("parse + books, unordered_map", with_std);
  row("parse + books, open addressing", with_flat);
  std::printf("\nspeedup (ratio of medians): %.2fx\n", median(with_flat) / median(with_std));

  if (last_std.digest != last_flat.digest || last_std.rejected + last_flat.rejected != 0) {
    std::puts("FAIL: the two maps produced different books, or messages were rejected");
    return 1;
  }
  std::puts("final books identical with both maps, no message rejected");
  if (a.check && median(with_flat) <= median(with_std)) {
    std::puts("FAIL: open addressing is not faster");
    return 1;
  }
  return 0;
}

struct Outcome {
  std::uint64_t posted = 0, passive = 0;
  std::vector<std::array<std::uint64_t, 3>> rested;  // queue arrival, price, shares
  double value = 0;  // TWAP: average buy price; market maker: P&L
  double rate() const { return posted == 0 ? 0 : 100.0 * double(passive) / double(posted); }
};

Outcome summarize(const Simulator& sim) {
  Outcome out;
  for (const SimOrder& o : sim.orders()) {
    if (o.arrival_seq == 0) continue;  // never rested: crossed, or still in flight
    out.rested.push_back({o.arrival_seq, o.price, o.shares - o.aggressive});
    out.posted += o.shares - o.aggressive;
    out.passive += o.passive;
  }
  return out;
}

Outcome run_twap(const Buffer& data, SimConfig cfg, std::uint64_t slice_ms) {
  Simulator sim(cfg);
  Twap::Config tc;
  tc.slice_ns = slice_ms * 1'000'000;
  Twap s(tc);
  sim.run(data, s);
  Outcome out = summarize(sim);
  double paid = 0, shares = 0;
  for (const Fill& f : sim.fills()) {
    paid += double(f.price) * f.shares;
    shares += f.shares;
  }
  out.value = shares > 0 ? paid / shares / 10'000 : 0;
  return out;
}

Outcome run_mm(const Buffer& data, SimConfig cfg) {
  Simulator sim(cfg);
  MarketMaker s({});
  sim.run(data, s);
  Outcome out = summarize(sim);
  out.value = s.pnl(sim);
  return out;
}

int cmd_fills(Args& a) {
  const std::uint64_t seeds = a.number("seeds", a.check ? 3 : 10);
  SimConfig cfg;
  cfg.latency_ns = a.number("latency-us", 50) * 1000;
  const std::uint64_t slice_ms = a.number("slice-ms", 5000);
  a.done();
  if (seeds == 0 || slice_ms == 0) throw std::invalid_argument("--seeds and --slice-ms must be positive");
  std::printf("synthetic flow, 300000 messages per seed, 1 symbol, latency %llu us, TWAP slice %llu ms\n",
              (unsigned long long)(cfg.latency_ns / 1000), (unsigned long long)slice_ms);
  std::printf("fill rate = shares filled while resting / shares that rested\n\n");
  std::printf("      TWAP fill rate %%   TWAP avg buy price   maker fill rate %%   maker P&L $ (no fees)\n");
  std::printf("seed   touch   queue     touch      queue       touch   queue       touch      queue\n");
  std::vector<double> col[4];
  bool ok = true;
  for (std::uint64_t seed = 1; seed <= seeds; ++seed) {
    FlowConfig flow;
    flow.seed = seed;
    const Buffer data = generate_flow(flow);
    cfg.model = FillModel::Touch;
    const Outcome tt = run_twap(data, cfg, slice_ms), mt = run_mm(data, cfg);
    cfg.model = FillModel::Queue;
    const Outcome tq = run_twap(data, cfg, slice_ms), mq = run_mm(data, cfg);
    if (tt.rested != tq.rested) {
      throw std::logic_error("TWAP posted different orders under the two models");
    }
    std::printf("%4llu  %6.1f  %6.1f  %9.4f  %9.4f      %6.1f  %6.1f  %10.2f %10.2f\n",
                (unsigned long long)seed, tt.rate(), tq.rate(), tt.value, tq.value, mt.rate(),
                mq.rate(), mt.value, mq.value);
    ok = ok && tt.rate() > tq.rate() && mt.rate() > mq.rate();
    const double vals[4] = {tt.rate(), tq.rate(), mt.rate(), mq.rate()};
    for (int i = 0; i < 4; ++i) col[i].push_back(vals[i]);
  }
  std::printf("\nmedian fill rate: TWAP %.1f%% touch, %.1f%% queue; maker %.1f%% touch, %.1f%% queue\n",
              median(col[0]), median(col[1]), median(col[2]), median(col[3]));
  std::puts(ok ? "touch model overstates the fill rate on every seed"
               : "touch model does NOT overstate the fill rate on every seed");
  return a.check && !ok ? 1 : 0;
}

constexpr const char* kUsage =
    "usage: queuepoint <command> [options]\n"
    "  gen    --out FILE [--seed N --messages N --symbols N --live N]\n"
    "  replay --in FILE\n"
    "  bench  [--check] [--reps N --seed N --messages N --symbols N --live N]\n"
    "  fills  [--check] [--seeds N --latency-us N --slice-ms N]\n";

}  // namespace

int main(int argc, char** argv) {
  const std::string cmd = argc > 1 ? argv[1] : "";
  try {
    Args args(argc, argv);
    if (cmd == "gen") return cmd_gen(args);
    if (cmd == "replay") return cmd_replay(args);
    if (cmd == "bench") return cmd_bench(args);
    if (cmd == "fills") return cmd_fills(args);
  } catch (const std::exception& e) {
    std::fprintf(stderr, "queuepoint: %s\n", e.what());
    return 2;
  }
  std::fputs(kUsage, stderr);
  return 2;
}
