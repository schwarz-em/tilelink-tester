// TileLink tester: request generators and scoreboard behind TLTDriver.v. See docs/tlt.md.

#include <svdpi.h>
#include <vpi_user.h>

#include <algorithm>
#include <array>
#include <cinttypes>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <map>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

enum { PutFullData = 0, PutPartialData = 1, Get = 4 };
enum { AccessAck = 0, AccessAckData = 1 };

const char *opName(int op) {
  switch (op) {
    case PutFullData:    return "PutFull";
    case PutPartialData: return "PutPartial";
    case Get:            return "Get";
    default:             return "?";
  }
}

constexpr int kMaxBeat = 64;
using Bytes = std::array<uint8_t, kMaxBeat>;

struct Req {
  uint64_t seq = 0;
  int opcode = Get;
  int size = 0;          // log2 bytes
  uint64_t addr = 0;
  uint64_t mask = 0;     // byte lanes of the beat
  Bytes data{};          // beat-lane aligned
  bool hasExpect = false; // trace-provided expected beat for a Get
  Bytes expect{};
  int source = -1;
  uint64_t offered = 0, fired = 0;
};

struct SizeRange {
  int lo = 1, hi = 0; // log2 bytes; empty when lo > hi
  bool any() const { return lo <= hi; }
  bool has(int s) const { return s >= lo && s <= hi; }
};

uint64_t parseU64(const std::string &s) { return std::stoull(s, nullptr, 0); }

SizeRange parseRange(const std::string &s) {
  SizeRange r;
  auto c = s.find(':');
  r.lo = std::stoi(s.substr(0, c));
  r.hi = std::stoi(s.substr(c + 1));
  return r;
}

std::vector<std::string> &plusargs() {
  static std::vector<std::string> args;
  static bool init = false;
  if (!init) {
    init = true;
    s_vpi_vlog_info info;
    if (vpi_get_vlog_info(&info))
      for (int i = 1; i < info.argc; i++) args.emplace_back(info.argv[i]);
  }
  return args;
}

std::string hexBeat(const Bytes &b, int n) {
  std::string s;
  char buf[3];
  for (int i = n - 1; i >= 0; i--) { snprintf(buf, sizeof buf, "%02x", b[i]); s += buf; }
  return s;
}

struct Stat {
  uint64_t n = 0, bytes = 0, latSum = 0, latMin = UINT64_MAX, latMax = 0;
  void add(uint64_t lat, uint64_t b) {
    n++; bytes += b; latSum += lat;
    latMin = std::min(latMin, lat); latMax = std::max(latMax, lat);
  }
};

struct Port;

// A test produces requests in order; the port issues them in that order.
struct Test {
  virtual ~Test() {}
  virtual bool next(Port &p, Req &r) = 0;
};

struct Port {
  int id = 0;
  std::map<std::string, std::string> cfg;

  uint64_t base = 0, span = 0;
  int beat = 0, lgBeat = 0, nSources = 0;
  SizeRange getSizes, putFullSizes, putPartialSizes;
  int maxInflight = 0, verbose = 0, avalidPct = 100, dreadyPct = 100;
  uint64_t timeout = 0, inject = 0;

  std::mt19937_64 rng;
  std::unique_ptr<Test> test;
  bool testDone = false;
  std::unique_ptr<Req> head;     // next request, waiting for a source and its beat to be free
  std::unique_ptr<Req> offered;  // driven on A, held until it fires
  std::vector<std::unique_ptr<Req>> inflight; // by source, offered or fired
  int nInflight = 0, nextSource = 0;

  // Scoreboard: shadow memory with per-byte valid bits, and the beats with an op outstanding
  struct Line {
    Bytes data{};
    uint64_t valid = 0;
    std::deque<std::string> hist;
  };
  std::unordered_map<uint64_t, Line> mem;
  std::unordered_map<uint64_t, int> busy;

  uint64_t cycle = 0, seq = 0, nGets = 0;
  bool lastAValid = false, lastDReady = false;
  bool done = false, error = false, reported = false;
  uint64_t firstFire = 0, lastResp = 0, bytesChecked = 0, bytesUnchecked = 0, traceMismatches = 0;
  Stat stats[5];

  std::string opt(const std::string &key, const std::string &def = "") const {
    std::string mine = "+tlt" + std::to_string(id) + "_" + key + "=", all = "+tlt_" + key + "=";
    std::string v;
    bool found = false;
    for (auto &a : plusargs())
      if (a.rfind(mine, 0) == 0) return a.substr(mine.size());
    for (auto &a : plusargs())
      if (a.rfind(all, 0) == 0) { v = a.substr(all.size()); found = true; }
    if (found) return v;
    auto it = cfg.find(key);
    return it != cfg.end() ? it->second : def;
  }
  uint64_t optU(const std::string &key, uint64_t def) const {
    std::string v = opt(key);
    return v.empty() ? def : parseU64(v);
  }

  uint64_t beatOf(uint64_t a) const { return a & ~uint64_t(beat - 1); }
  uint64_t lanes(uint64_t addr, int size) const {
    uint64_t n = uint64_t(1) << size, off = addr & (beat - 1);
    return (n >= 64 ? ~uint64_t(0) : ((uint64_t(1) << n) - 1)) << off;
  }
  uint64_t rand(uint64_t n) { return n ? rng() % n : 0; }
  bool chance(int pct) { return int(rng() % 100) < pct; }
  void randomBytes(Bytes &b) { for (int i = 0; i < beat; i++) b[i] = rng(); }

  void log(Line &l, const std::string &s) {
    l.hist.push_back(s);
    if (l.hist.size() > 8) l.hist.pop_front();
  }
  std::string describe(const Req &r) const {
    char buf[160];
    snprintf(buf, sizeof buf, "#%" PRIu64 " %s src %d addr 0x%" PRIx64 " size %d mask 0x%" PRIx64,
             r.seq, opName(r.opcode), r.source, r.addr, r.size, r.mask);
    return buf;
  }

  void fail(const char *fmt, ...) __attribute__((format(printf, 2, 3)));
  void init(int port, const char *config);
  void tick(bool aReady, bool dValid, int dOpcode, int dParam, int dSize, int dSource,
            bool dDenied, bool dCorrupt, const Bytes &dData);
  void response(int opcode, int param, int size, int source, bool denied, bool corrupt, const Bytes &d);
  void dumpInflight();
  void summary();
};

void Port::fail(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  printf("TLT%d [cycle %" PRIu64 "] ERROR: ", id, cycle);
  vprintf(fmt, ap);
  printf("\n");
  va_end(ap);
  if (!error) { error = true; summary(); }
}

void Port::dumpInflight() {
  printf("TLT%d in flight (%d):\n", id, nInflight);
  for (auto &r : inflight)
    if (r)
      printf("  %s %s for %" PRIu64 " cycles\n", describe(*r).c_str(),
             r->fired ? "fired" : "offered", cycle - (r->fired ? r->fired : r->offered));
}

// ------------------------------------------------------------------- tests

// N full-beat Puts, then N Gets of the same beats
struct FillTest : Test {
  uint64_t n, stride, i = 0;
  explicit FillTest(Port &p) : n(p.optU("reqs", 16)), stride(p.optU("stride", p.beat)) {
    if (!p.putFullSizes.has(p.lgBeat) || !p.getSizes.has(p.lgBeat))
      p.fail("fill test needs full-beat PutFull and Get");
  }
  bool next(Port &p, Req &r) override {
    if (i >= 2 * n) return false;
    uint64_t k = i % n;
    r.addr = p.base + (k * stride) % p.span;
    r.size = p.lgBeat;
    r.opcode = i < n ? PutFullData : Get;
    if (r.opcode != Get) p.randomBytes(r.data);
    i++;
    return true;
  }
};

// Random mix over a footprint of beats, after an optional full-beat preload
struct RandomTest : Test {
  uint64_t reqs, lines, stride, i = 0, pre = 0;
  int readPct, partialPct, subPct;
  bool preload;
  explicit RandomTest(Port &p)
      : reqs(p.optU("reqs", 1000)), lines(p.optU("lines", 64)), stride(p.optU("stride", p.beat)),
        readPct(p.optU("read_pct", 50)), partialPct(p.optU("partial_pct", 25)),
        subPct(p.optU("sub_pct", 25)), preload(p.optU("preload", 1)) {
    if (!p.putFullSizes.has(p.lgBeat)) preload = false;
    if (!p.putPartialSizes.any()) partialPct = 0;
    if (!p.getSizes.any()) readPct = 0;
    if (!p.putFullSizes.any() && !p.putPartialSizes.any()) readPct = 100;
  }
  uint64_t lineAddr(Port &p, uint64_t k) { return p.base + (k * stride) % p.span; }
  int pickSize(Port &p, SizeRange s) {
    if (s.has(p.lgBeat) && !p.chance(subPct)) return p.lgBeat;
    int hi = std::min(s.hi, p.lgBeat);
    return s.lo + p.rand(hi - s.lo + 1);
  }
  bool next(Port &p, Req &r) override {
    if (preload && pre < lines) {
      r.opcode = PutFullData;
      r.size = p.lgBeat;
      r.addr = lineAddr(p, pre++);
      p.randomBytes(r.data);
      return true;
    }
    if (i++ >= reqs) return false;
    uint64_t line = lineAddr(p, p.rand(lines));
    if (p.chance(readPct)) {
      r.opcode = Get;
      r.size = pickSize(p, p.getSizes);
    } else if (p.chance(partialPct) || !p.putFullSizes.any()) {
      r.opcode = PutPartialData;
      r.size = pickSize(p, p.putPartialSizes);
    } else {
      r.opcode = PutFullData;
      r.size = pickSize(p, p.putFullSizes);
    }
    r.addr = line + (p.rand(p.beat >> r.size) << r.size);
    if (r.opcode != Get) p.randomBytes(r.data);
    if (r.opcode == PutPartialData) {
      uint64_t l = p.lanes(r.addr, r.size);
      do r.mask = p.rng() & l; while (!r.mask);
    }
    return true;
  }
};

// Old trace format: count line, then "<1 write|0 read>, 0x<addr>, <value>" per request.
// Values are zero-extended to a beat; addresses are moved from trace_base to base and wrapped into span.
struct TraceTest : Test {
  std::ifstream f;
  uint64_t left = 0, traceBase;
  bool warned = false, warnedWrap = false;
  explicit TraceTest(Port &p) : traceBase(p.optU("trace_base", 0x100000000ULL)) {
    std::string file = p.opt("trace");
    for (auto &a : plusargs())
      if (a.rfind("+tltestfile=", 0) == 0) file = a.substr(12);
    f.open(file);
    std::string line;
    if (file.empty() || !f || !std::getline(f, line)) { p.fail("can't read trace '%s'", file.c_str()); return; }
    left = std::stoull(line);
    printf("TLT%d: trace %s, %" PRIu64 " requests\n", p.id, file.c_str(), left);
  }
  bool next(Port &p, Req &r) override {
    std::string line;
    if (!left || !std::getline(f, line)) return false;
    left--;
    std::stringstream ss(line);
    std::string w, a, v;
    std::getline(ss, w, ',');
    std::getline(ss, a, ',');
    std::getline(ss, v, ',');
    uint64_t addr = parseU64(a) - traceBase + p.base, value = std::stoull(v);
    if (addr - p.base >= p.span) {
      if (!warnedWrap) printf("TLT%d: warning: wrapping trace addresses into 0x%" PRIx64 "+0x%" PRIx64 "\n", p.id, p.base, p.span);
      warnedWrap = true;
      addr = p.base + (addr - p.base) % p.span;
    }
    if (addr & (p.beat - 1)) {
      if (!warned) printf("TLT%d: warning: aligning trace addresses down to %d B\n", p.id, p.beat);
      warned = true;
      addr &= ~uint64_t(p.beat - 1);
    }
    r.addr = addr;
    r.size = p.lgBeat;
    Bytes val{};
    memcpy(val.data(), &value, sizeof value);
    if (std::stoi(w)) {
      r.opcode = PutFullData;
      r.data = val;
    } else {
      r.opcode = Get;
      r.hasExpect = true;
      r.expect = val;
    }
    return true;
  }
};

struct IdleTest : Test {
  bool next(Port &, Req &) override { return false; }
};

// -------------------------------------------------------------- port logic

void Port::init(int port, const char *config) {
  id = port;
  std::stringstream ss(config);
  std::string kv;
  while (std::getline(ss, kv, ',')) {
    auto e = kv.find('=');
    if (e != std::string::npos) cfg[kv.substr(0, e)] = kv.substr(e + 1);
  }
  uint64_t mbase = parseU64(cfg["base"]), mspan = parseU64(cfg["span"]);
  base = optU("base", mbase);
  span = optU("span", mspan);
  beat = std::stoi(cfg["beat"]);
  lgBeat = __builtin_ctz(beat);
  nSources = std::stoi(cfg["sources"]);
  getSizes = parseRange(cfg["get"]);
  putFullSizes = parseRange(cfg["putfull"]);
  putPartialSizes = parseRange(cfg["putpartial"]);
  maxInflight = std::min<int>(optU("inflight", nSources), nSources);
  verbose = optU("verbose", 0);
  avalidPct = optU("avalid_pct", 100);
  dreadyPct = optU("dready_pct", 100);
  timeout = optU("timeout", 100000);
  inject = optU("inject", 0);
  uint64_t seed = optU("seed", 1);
  rng.seed(seed ^ (0x9e3779b97f4a7c15ULL * port));
  inflight.resize(nSources);

  std::string t = opt("test", "fill");
  for (auto &a : plusargs())
    if (a.rfind("+tltestfile=", 0) == 0 && opt("test").empty()) t = "trace";
  printf("TLT%d: test %s, region 0x%" PRIx64 "+0x%" PRIx64 ", beat %d, inflight %d/%d, seed %" PRIu64
         ", get %d:%d putfull %d:%d putpartial %d:%d\n",
         id, t.c_str(), base, span, beat, maxInflight, nSources, seed,
         getSizes.lo, getSizes.hi, putFullSizes.lo, putFullSizes.hi, putPartialSizes.lo, putPartialSizes.hi);

  if (base < mbase || base + span > mbase + mspan || (base & (beat - 1)) || !span)
    fail("region 0x%" PRIx64 "+0x%" PRIx64 " is outside the manager's 0x%" PRIx64 "+0x%" PRIx64,
         base, span, mbase, mspan);
  if (t == "fill") test.reset(new FillTest(*this));
  else if (t == "random") test.reset(new RandomTest(*this));
  else if (t == "trace") test.reset(new TraceTest(*this));
  else if (t == "idle") test.reset(new IdleTest);
  else { fail("unknown test '%s'", t.c_str()); test.reset(new IdleTest); }
}

void Port::response(int opcode, int param, int size, int source, bool denied, bool corrupt, const Bytes &d) {
  if (source >= nSources || !inflight[source] || !inflight[source]->fired) {
    fail("D %s for source %d, which has no request in flight", opcode == AccessAckData ? "AccessAckData" : "AccessAck", source);
    return;
  }
  std::unique_ptr<Req> r = std::move(inflight[source]);
  nInflight--;
  uint64_t b = beatOf(r->addr);
  Line &line = mem[b];
  lastResp = cycle;

  int want = r->opcode == Get ? AccessAckData : AccessAck;
  if (opcode != want || param || size != r->size || denied || (corrupt && opcode == AccessAckData)) {
    fail("bad D for %s: opcode %d (want %d) param %d size %d denied %d corrupt %d",
         describe(*r).c_str(), opcode, want, param, size, denied, corrupt);
    return;
  }

  uint64_t lanesMask = r->opcode == Get ? lanes(r->addr, r->size) : r->mask;
  uint64_t lat = cycle - r->fired;
  stats[r->opcode].add(lat, __builtin_popcountll(lanesMask));
  char ev[400];

  if (r->opcode == Get) {
    nGets++;
    Bytes expect = line.data;
    if (inject && nGets == inject) expect[__builtin_ctzll(lanesMask)] ^= 1;
    uint64_t bad = 0;
    for (int i = 0; i < beat; i++) {
      if (!((lanesMask >> i) & 1)) continue;
      if (!((line.valid >> i) & 1)) { bytesUnchecked++; continue; }
      bytesChecked++;
      if (d[i] != expect[i]) bad |= uint64_t(1) << i;
    }
    snprintf(ev, sizeof ev, "cycle %" PRIu64 ": %s -> %s", cycle, describe(*r).c_str(), hexBeat(d, beat).c_str());
    log(line, ev);
    if (verbose) printf("TLT%d %s (%" PRIu64 " cycles)\n", id, ev, lat);
    if (bad) {
      printf("TLT%d [cycle %" PRIu64 "] data mismatch on %s\n"
             "  lanes    0x%016" PRIx64 " (bad 0x%016" PRIx64 ", valid 0x%016" PRIx64 ")\n"
             "  expected %s\n  got      %s\n  history of beat 0x%" PRIx64 ":\n",
             id, cycle, describe(*r).c_str(), lanesMask, bad, line.valid,
             hexBeat(expect, beat).c_str(), hexBeat(d, beat).c_str(), b);
      for (auto &h : line.hist) printf("    %s\n", h.c_str());
      fail("data mismatch");
      return;
    }
  } else {
    for (int i = 0; i < beat; i++)
      if ((lanesMask >> i) & 1) line.data[i] = r->data[i];
    line.valid |= lanesMask;
    snprintf(ev, sizeof ev, "cycle %" PRIu64 ": %s <- %s", cycle, describe(*r).c_str(), hexBeat(r->data, beat).c_str());
    log(line, ev);
    if (verbose) printf("TLT%d %s (%" PRIu64 " cycles)\n", id, ev, lat);
  }
  if (--busy[b] == 0) busy.erase(b);
}

void Port::tick(bool aReady, bool dValid, int dOpcode, int dParam, int dSize, int dSource,
                bool dDenied, bool dCorrupt, const Bytes &dData) {
  cycle++;
  if (error) return;

  if (lastAValid && aReady) {
    offered->fired = cycle;
    if (!firstFire) firstFire = cycle;
    inflight[offered->source] = std::move(offered);
  }
  if (dValid && lastDReady) response(dOpcode, dParam, dSize, dSource, dDenied, dCorrupt, dData);
  if (error) return;

  // Watchdog on the oldest outstanding request
  for (auto &r : inflight)
    if (r && cycle - r->offered > timeout) {
      fail("%s outstanding for %" PRIu64 " cycles (+tlt_timeout=%" PRIu64 ")",
           describe(*r).c_str(), cycle - r->offered, timeout);
      dumpInflight();
      return;
    }

  // Issue in test order: one request at a time, never two ops on the same beat
  if (!head && !testDone) {
    head.reset(new Req);
    if (!test->next(*this, *head)) { head.reset(); testDone = true; }
    else {
      head->seq = seq++;
      if (head->opcode != PutPartialData) head->mask = lanes(head->addr, head->size);
    }
    if (error) return;
  }
  if (!offered && head && nInflight < maxInflight && !busy.count(beatOf(head->addr)) && chance(avalidPct)) {
    int s = nextSource;
    while (inflight[s]) s = (s + 1) % nSources;
    nextSource = (s + 1) % nSources;
    head->source = s;
    head->offered = cycle;
    if (head->hasExpect) {
      Line &l = mem[beatOf(head->addr)];
      if (l.data != head->expect && l.valid == lanes(beatOf(head->addr), lgBeat)) traceMismatches++;
    }
    busy[beatOf(head->addr)]++;
    nInflight++;
    offered = std::move(head);
    inflight[s].reset(new Req(*offered));
  }
  lastAValid = (bool)offered;
  lastDReady = chance(dreadyPct);

  if (testDone && !head && !offered && !nInflight && !done) {
    done = true;
    summary();
  }
}

void Port::summary() {
  if (reported) return;
  reported = true;
  uint64_t n = 0, bytes = 0;
  for (auto &s : stats) { n += s.n; bytes += s.bytes; }
  printf("TLT%d %s: %" PRIu64 " requests (Get %" PRIu64 ", PutFull %" PRIu64 ", PutPartial %" PRIu64
         "), %" PRIu64 " bytes checked, %" PRIu64 " unchecked\n",
         id, error ? "FAIL" : "PASS", n, stats[Get].n, stats[PutFullData].n, stats[PutPartialData].n,
         bytesChecked, bytesUnchecked);
  for (int op : {Get, PutFullData, PutPartialData}) {
    Stat &s = stats[op];
    if (s.n)
      printf("TLT%d   %-10s latency min/avg/max %" PRIu64 "/%.1f/%" PRIu64 " cycles\n",
             id, opName(op), s.latMin, double(s.latSum) / s.n, s.latMax);
  }
  if (lastResp > firstFire)
    printf("TLT%d   %.3f B/cycle over %" PRIu64 " cycles\n", id, double(bytes) / (lastResp - firstFire),
           lastResp - firstFire);
  if (traceMismatches)
    printf("TLT%d   warning: %" PRIu64 " trace expectations disagree with the trace's own writes\n",
           id, traceMismatches);
}

std::map<int, Port> ports;

void toBytes(const svBitVecVal *v, Bytes &b) {
  for (int i = 0; i < kMaxBeat; i++) b[i] = v[i / 4] >> (8 * (i % 4));
}

} // namespace

extern "C" void tlt_init(int port, const char *config) { ports[port].init(port, config); }

extern "C" void tlt_tick(int port,
    svBit a_ready, svBit *a_valid, int *a_opcode, int *a_size, int *a_source,
    long long *a_address, long long *a_mask, svBitVecVal *a_data,
    svBit d_valid, svBit *d_ready, int d_opcode, int d_param, int d_size, int d_source,
    svBit d_denied, svBit d_corrupt, const svBitVecVal *d_data,
    svBit *done, svBit *error) {
  Port &p = ports[port];
  Bytes d;
  toBytes(d_data, d);
  p.tick(a_ready, d_valid, d_opcode, d_param, d_size, d_source, d_denied, d_corrupt, d);

  *a_valid = p.lastAValid;
  if (p.offered) {
    Req &r = *p.offered;
    *a_opcode = r.opcode;
    *a_size = r.size;
    *a_source = r.source;
    *a_address = r.addr;
    *a_mask = r.mask;
    for (int i = 0; i < kMaxBeat / 4; i++)
      a_data[i] = r.data[4 * i] | r.data[4 * i + 1] << 8 | r.data[4 * i + 2] << 16 | uint32_t(r.data[4 * i + 3]) << 24;
  }
  *d_ready = p.lastDReady;
  *done = p.done;
  *error = p.error;
}
