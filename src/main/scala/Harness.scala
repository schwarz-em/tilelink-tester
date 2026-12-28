package tlt

import chisel3._

import org.chipsalliance.cde.config.{Config, Field, Parameters}
import freechips.rocketchip.diplomacy._
import freechips.rocketchip.tilelink._
import freechips.rocketchip.util._

// Self-test: TLT against a TLRAM behind a random-stall TLDelayer

trait HasTLTSuccessIO { this: Module =>
  val io = IO(new Bundle { val success = Output(Bool()) })
}

case class TLTRAMParams(
  tester: TLTParams = TLTParams(nSources = 8),
  beatBytes: Int = 32,
  base: BigInt = 0x80000000L,
  size: BigInt = 0x10000,
  delay: Double = 0.25 // per-cycle stall probability on each channel
)

case object TLTRAMKey extends Field[TLTRAMParams](TLTRAMParams())

class WithTLTRAM(k: TLTRAMParams = TLTRAMParams()) extends Config((site, here, up) => {
  case TLTRAMKey => k
})

class TLTRAMConfig extends Config(new WithTLTRAM)

class TLTRAMTester(implicit p: Parameters) extends LazyModule {
  val k = p(TLTRAMKey)
  val tlt = LazyModule(new TileLinkTester(k.tester))
  val ram = LazyModule(new TLRAM(AddressSet(k.base, k.size - 1), beatBytes = k.beatBytes))
  ram.node := TLDelayer(k.delay) := TLBuffer() := tlt.node

  lazy val module = new Impl
  class Impl extends LazyModuleImp(this) {
    val io = IO(new Bundle { val success = Output(Bool()) })
    io.success := tlt.module.io.done
  }
}

class TLTRAMHarness(implicit val p: Parameters) extends Module with HasTLTSuccessIO {
  val tester = Module(LazyModule(new TLTRAMTester).module)
  io.success := tester.io.success

  // Dummy plusarg so emulators that expect a plusArgs artefact still build
  val useless_plusarg = PlusArg("useless_plusarg", width = 1)
  dontTouch(useless_plusarg)
  ElaborationArtefacts.add("plusArgs", PlusArgArtefacts.serialize_cHeader)
}
