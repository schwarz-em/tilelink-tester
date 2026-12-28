package tlt

import chisel3._
import chisel3.util._

import org.chipsalliance.cde.config.Parameters
import freechips.rocketchip.diplomacy._
import freechips.rocketchip.tilelink._

// TL-UL client driven by a DPI request generator and scoreboard (csrc/tlt.cc). See docs/tlt.md.

case class TLTParams(
  name: String = "tlt",
  nSources: Int = 8,
  region: Option[AddressSet] = None,         // test region; None: the first manager's first address set
  defaults: Map[String, String] = Map.empty  // option defaults, overridden by +tlt_<key>= plusargs
)

class TileLinkTester(params: TLTParams, port: Int = 0)(implicit p: Parameters) extends LazyModule {
  val node = TLClientNode(Seq(TLMasterPortParameters.v1(Seq(TLMasterParameters.v1(
    name = params.name, sourceId = IdRange(0, params.nSources))))))

  lazy val module = new Impl
  class Impl extends LazyModuleImp(this) {
    val io = IO(new Bundle {
      val done  = Output(Bool())
      val error = Output(Bool())
    })

    val (out, edge) = node.out.head
    val beatBytes = edge.manager.beatBytes
    require(beatBytes <= 64, "TLT DPI carries at most 64-B beats")

    val region = params.region.getOrElse(edge.manager.managers.head.address.head)
    require(region.contiguous, s"TLT region $region must be contiguous")
    val mgr = edge.manager.managers.find(_.address.exists(_.overlaps(region)))
      .getOrElse(throw new IllegalArgumentException(s"TLT region $region has no manager"))

    // Supported sizes as log2 ranges, single beat only
    def lgRange(t: TransferSizes): String =
      if (!t || t.min > beatBytes) "1:0" else s"${log2Ceil(t.min)}:${log2Ceil(t.max min beatBytes)}"
    val config = (Seq(
      "base"       -> f"0x${region.base}%x",
      "span"       -> f"0x${region.mask + 1}%x",
      "beat"       -> beatBytes.toString,
      "sources"    -> params.nSources.toString,
      "get"        -> lgRange(mgr.supportsGet),
      "putfull"    -> lgRange(mgr.supportsPutFull),
      "putpartial" -> lgRange(mgr.supportsPutPartial)
    ) ++ params.defaults).map { case (k, v) => s"$k=$v" }.mkString(",")

    val driver = Module(new TLTDriver(port, config,
      edge.bundle.addressBits, edge.bundle.sizeBits, edge.bundle.sourceBits, edge.bundle.dataBits))
    driver.io.clock := clock
    driver.io.reset := reset.asBool

    driver.io.a_ready     := out.a.ready
    out.a.valid           := driver.io.a_valid
    out.a.bits            := DontCare
    out.a.bits.opcode     := driver.io.a_opcode
    out.a.bits.param      := 0.U
    out.a.bits.size       := driver.io.a_size
    out.a.bits.source     := driver.io.a_source
    out.a.bits.address    := driver.io.a_address
    out.a.bits.mask       := driver.io.a_mask
    out.a.bits.data       := driver.io.a_data
    out.a.bits.corrupt    := false.B

    out.d.ready           := driver.io.d_ready
    driver.io.d_valid     := out.d.valid
    driver.io.d_opcode    := out.d.bits.opcode
    driver.io.d_param     := out.d.bits.param
    driver.io.d_size      := out.d.bits.size
    driver.io.d_source    := out.d.bits.source
    driver.io.d_denied    := out.d.bits.denied
    driver.io.d_corrupt   := out.d.bits.corrupt
    driver.io.d_data      := out.d.bits.data

    io.done  := driver.io.done
    io.error := driver.io.error
  }
}
