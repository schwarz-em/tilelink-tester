# TileLink tester (TLT)

A TL-UL client (`TileLinkTester`) whose A and D channels are driven by C++ over DPI
(`csrc/tlt.cc`, `vsrc/TLTDriver.v`). The C++ side generates requests and checks every response
against a shadow memory. VCS only (DPI + `vpi_get_vlog_info`).

## Hooking it up

```scala
val tester = LazyModule(new TileLinkTester(TLTParams(
  nSources = 32,
  region   = Some(AddressSet(0x180000000L, (8 << 20) - 1)), // default: first manager's first set
  defaults = Map("timeout" -> "1000000"))))                  // option defaults, see below
dut.node := tester.node
...
io.success := tester.module.io.done  // error ends the sim with "*** FAILED ***" and $fatal
```

Several testers can share a sim: pass a distinct `port` to each and AND their `done`.
Elaboration passes the region, beat size, source count and the manager's supported Get /
PutFull / PutPartial sizes to C++, so generated requests are always legal for that manager.
Only single-beat requests are generated (size ≤ beat).

Self-test against a TLRAM behind a random-stall `TLDelayer` (TLMonitors on):

```
make MODEL=TLTRAMHarness MODEL_PACKAGE=tlt TOP=TLTRAMTester CONFIG=TLTRAMConfig CONFIG_PACKAGE=tlt
./simv-tlt-TLTRAMConfig +permissive +tlt_test=random +permissive-off none
```

Chipyard's make only tracks Scala and Verilog sources: after editing just `tlt.cc`, touch a
Scala file here, or the sim is rebuilt with the old C++.

## Options

Every option is looked up as `+tlt<port>_<key>=`, then `+tlt_<key>=`, then the `defaults` map,
then the built-in default. Numbers accept `0x` hex.

| key | default | meaning |
|-----|---------|---------|
| `test` | `fill` | `fill`, `random`, `trace`, `idle` |
| `seed` | 1 | RNG seed (mixed with the port number) |
| `base`, `span` | elaborated region | test region; must lie inside the elaborated one |
| `inflight` | `nSources` | max outstanding requests |
| `avalid_pct` | 100 | chance per cycle of offering the next request |
| `dready_pct` | 100 | chance per cycle of D `ready` |
| `timeout` | 100000 | cycles a request may stay outstanding (from first offer) |
| `verbose` | 0 | 1: print every response |
| `inject` | 0 | corrupt the expected data of the N-th Get (checks the checker) |

`fill`: `reqs` (16) full-beat PutFulls at `base + i*stride` (`stride` = beat), then Gets of the same beats.

`random`: preloads `lines` (64) beats at `stride` with full-beat PutFulls (`preload`=1), then
`reqs` (1000) random requests over those beats. `read_pct` (50) Gets; of the writes,
`partial_pct` (25) are PutPartial with a random non-empty mask; `sub_pct` (25) of requests use
a random size below a beat. Kinds and sizes the manager does not support are skipped.

`trace`: the old generator's format (`python/test_generator.py`), file from `trace` or
`+tltestfile=` (which also selects this test). First line is the request count, then
`<1 write | 0 read>, 0x<addr>, <decimal value>` per line. Values are zero-extended to a beat,
addresses are moved from `trace_base` (0x100000000) to `base`, wrapped into `span` and
aligned down to a beat (each prints a warning once).
A read whose expected value disagrees with the trace's own earlier writes is counted as a
trace warning; the DUT is checked against the shadow memory, not the trace.

## Issue and checking rules

- Requests issue in test order. A request waits until a source is free, `inflight` allows it,
  and no other request to the same beat is outstanding. So the expected value of every Get is
  exact whatever order the manager responds in, and a Get may go out the cycle after the
  previous Put to that beat is acked.
- Once offered, a request is held on A until it fires (each source is used once at a time).
- Puts update the shadow memory when acked. Get bytes never written are counted as
  "unchecked".
- Every D beat is checked for: a fired request on that source, opcode (AccessAck /
  AccessAckData), `param` 0, `size` equal to the request's, `denied` 0, `corrupt` 0 on data,
  and data on the request's byte lanes.
- On a data mismatch it prints expected and received beats, the bad lanes and the last 8
  operations on that beat. On a timeout it prints the in-flight table.

## Summary line

`TLT<port> PASS|FAIL: <n> requests (Get, PutFull, PutPartial), <bytes> checked, <bytes> unchecked`,
then latency min/avg/max per opcode (A fire to D fire, tester clock cycles) and bandwidth
over the first A fire to the last D fire.
