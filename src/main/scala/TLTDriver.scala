package tlt

import chisel3._
import chisel3.experimental.{IntParam, StringParam}
import chisel3.util.HasBlackBoxResource

class TLTDriver(port: Int, config: String, addrBits: Int, sizeBits: Int, sourceBits: Int, dataBits: Int)
    extends BlackBox(Map(
      "PORT"        -> IntParam(port),
      "CONFIG"      -> StringParam(config),
      "ADDR_BITS"   -> IntParam(addrBits),
      "SIZE_BITS"   -> IntParam(sizeBits),
      "SOURCE_BITS" -> IntParam(sourceBits),
      "DATA_BITS"   -> IntParam(dataBits)))
    with HasBlackBoxResource {
  val io = IO(new Bundle {
    val clock     = Input(Clock())
    val reset     = Input(Bool())

    val a_ready   = Input(Bool())
    val a_valid   = Output(Bool())
    val a_opcode  = Output(UInt(3.W))
    val a_size    = Output(UInt(sizeBits.W))
    val a_source  = Output(UInt(sourceBits.W))
    val a_address = Output(UInt(addrBits.W))
    val a_mask    = Output(UInt((dataBits / 8).W))
    val a_data    = Output(UInt(dataBits.W))

    val d_ready   = Output(Bool())
    val d_valid   = Input(Bool())
    val d_opcode  = Input(UInt(3.W))
    val d_param   = Input(UInt(2.W))
    val d_size    = Input(UInt(sizeBits.W))
    val d_source  = Input(UInt(sourceBits.W))
    val d_denied  = Input(Bool())
    val d_corrupt = Input(Bool())
    val d_data    = Input(UInt(dataBits.W))

    val done      = Output(Bool())
    val error     = Output(Bool())
  })

  addResource("/tilelink-tester/vsrc/TLTDriver.v")
  addResource("/tilelink-tester/csrc/tlt.cc")
}
