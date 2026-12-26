`timescale 1ns / 1ps

// The sample design of the UHDM examples (examples/README.md).  Make its
// .uhdm with Surelog:
//   surelog -parse -elabuhdm -nocache data/design.sv -o out/surelog
// which writes out/surelog/slpp_all/surelog.uhdm (`make surelog` does it).

// A counter, instantiated twice with different widths.
module counter #(parameter int WIDTH = 4) (
    input  logic             clk,
    input  logic             rst,
    output logic [WIDTH-1:0] q
);
  always_ff @(posedge clk or posedge rst)
    if (rst) q <= '0;
    else q <= q + 1'b1;
endmodule

// A two-flop synchronizer.
module sync2 (
    input  logic clk,
    input  logic d,
    output logic q
);
  logic meta;
  always_ff @(posedge clk) begin
    meta <= d;
    q    <= meta;
  end
endmodule

module top #(parameter int NSYNC = 2) (
    input  logic             clk,
    input  logic             rst,
    input  logic [NSYNC-1:0] async_in,
    output logic [NSYNC-1:0] sync_out,
    output logic [7:0]       q_wide,
    output logic [3:0]       q_narrow
);
  counter #(.WIDTH(8)) u_wide (.clk(clk), .rst(rst), .q(q_wide));
  counter u_narrow (.clk, .rst, .q(q_narrow));

  // One synchronizer per bit: a generate loop, resolved by elaboration.
  for (genvar i = 0; i < NSYNC; i++) begin : g_sync
    sync2 u_sync (.clk(clk), .d(async_in[i]), .q(sync_out[i]));
  end
endmodule
