// DPI wrapper for the TileLink tester. Data and mask are padded to 64-B beats.

import "DPI-C" function void tlt_init(input int port, input string cfg);

import "DPI-C" function void tlt_tick(
  input  int         port,
  input  bit         a_ready,
  output bit         a_valid,
  output int         a_opcode,
  output int         a_size,
  output int         a_source,
  output longint     a_address,
  output longint     a_mask,
  output bit [511:0] a_data,
  input  bit         d_valid,
  output bit         d_ready,
  input  int         d_opcode,
  input  int         d_param,
  input  int         d_size,
  input  int         d_source,
  input  bit         d_denied,
  input  bit         d_corrupt,
  input  bit [511:0] d_data,
  output bit         done,
  output bit         error
);

module TLTDriver #(
  parameter PORT        = 0,
  parameter CONFIG      = "",
  parameter ADDR_BITS   = 64,
  parameter SIZE_BITS   = 3,
  parameter SOURCE_BITS = 1,
  parameter DATA_BITS   = 64
) (
  input                        clock,
  input                        reset,

  input                        a_ready,
  output reg                   a_valid,
  output reg [2:0]             a_opcode,
  output reg [SIZE_BITS-1:0]   a_size,
  output reg [SOURCE_BITS-1:0] a_source,
  output reg [ADDR_BITS-1:0]   a_address,
  output reg [DATA_BITS/8-1:0] a_mask,
  output reg [DATA_BITS-1:0]   a_data,

  output reg                   d_ready,
  input                        d_valid,
  input  [2:0]                 d_opcode,
  input  [1:0]                 d_param,
  input  [SIZE_BITS-1:0]       d_size,
  input  [SOURCE_BITS-1:0]     d_source,
  input                        d_denied,
  input                        d_corrupt,
  input  [DATA_BITS-1:0]       d_data,

  output reg                   done,
  output reg                   error
);

  bit         __a_valid, __d_ready, __done, __error;
  int         __a_opcode, __a_size, __a_source;
  longint     __a_address, __a_mask;
  bit [511:0] __a_data;
  wire [511:0] __d_data = d_data;

  initial tlt_init(PORT, CONFIG);

  // Outputs are registered, so the C++ side computes fire from what it drove last cycle
  always @(posedge clock) begin
    if (reset) begin
      a_valid <= 1'b0;
      d_ready <= 1'b0;
      done    <= 1'b0;
      error   <= 1'b0;
    end else begin
      tlt_tick(PORT,
        a_ready, __a_valid, __a_opcode, __a_size, __a_source, __a_address, __a_mask, __a_data,
        d_valid, __d_ready, d_opcode, d_param, d_size, d_source, d_denied, d_corrupt, __d_data,
        __done, __error);
      a_valid   <= __a_valid;
      a_opcode  <= __a_opcode[2:0];
      a_size    <= __a_size[SIZE_BITS-1:0];
      a_source  <= __a_source[SOURCE_BITS-1:0];
      a_address <= __a_address[ADDR_BITS-1:0];
      a_mask    <= __a_mask[DATA_BITS/8-1:0];
      a_data    <= __a_data[DATA_BITS-1:0];
      d_ready   <= __d_ready;
      done      <= __done;
      error     <= __error;
      // Same failure line as TestDriver; VCS may still exit 0
      if (__error) begin
        $fdisplay(32'h80000002, "*** FAILED *** (TLT port %0d)", PORT);
        $fatal(1, "TLT port %0d failed", PORT);
      end
    end
  end

endmodule
