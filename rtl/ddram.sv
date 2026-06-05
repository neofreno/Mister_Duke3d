module ddram
(
    input         reset,
    input         DDRAM_CLK,
    input         DDRAM_BUSY,
    output  [7:0] DDRAM_BURSTCNT,
    output [28:0] DDRAM_ADDR,
    input  [63:0] DDRAM_DOUT,
    input         DDRAM_DOUT_READY,
    output        DDRAM_RD,
    output [63:0] DDRAM_DIN,
    output  [7:0] DDRAM_BE,
    output        DDRAM_WE,
    input  [28:0] addr,
    output  [7:0] dout,
    input   [7:0] din,
    input         we,
    input         rd,
    output        ready
);

assign DDRAM_BURSTCNT = 1;
assign DDRAM_BE       = (8'd1<<ram_address[2:0]) | {8{ram_read}};
assign DDRAM_ADDR     = {3'b001, ram_address[28:3]};
assign DDRAM_RD       = ram_read;
assign DDRAM_DIN      = ram_cache;
assign DDRAM_WE       = ram_write;

assign dout = ram_q;
assign ready = ~busy;

reg  [7:0] ram_q;
reg [28:0] ram_address;
reg        ram_read;
reg [63:0] ram_cache;
reg        ram_write;
reg  [7:0] cached;
reg        busy;

always @(posedge DDRAM_CLK)
begin
    reg old_rd, old_we;
    reg old_reset;
    reg state;

    old_reset <= reset;
    if(old_reset && ~reset)
    begin
        busy   <= 0;
        state  <= 0;
        cached <= 0;
    end

    if(!DDRAM_BUSY)
    begin
        ram_write <= 0;
        ram_read  <= 0;
        if(state)
        begin
            if(DDRAM_DOUT_READY)
            begin
                ram_q     <= DDRAM_DOUT[{ram_address[2:0], 3'b000} +:8];
                ram_cache <= DDRAM_DOUT;
                cached    <= 8'hFF;
                state     <= 0;
                busy      <= 0;
            end
        end
        else
        begin
            old_rd <= rd;
            old_we <= we;
            busy   <= 0;

            if(~old_we && we && addr[28:26])
            begin
                ram_cache[{addr[2:0], 3'b000} +:8] <= din;
                ram_address <= addr;
                busy        <= 1;
                ram_write   <= 1;
                cached      <= ((ram_address[28:3] == addr[28:3]) ? cached : 8'h00) | (8'd1<<addr[2:0]);
            end

            if(~old_rd && rd)
            begin
                busy <= 1;
                if((ram_address[28:3] == addr[28:3]) && (cached & (8'd1<<addr[2:0])))
                begin
                    ram_q <= ram_cache[{addr[2:0], 3'b000} +:8];
                end
                else
                begin
                    ram_address <= addr;
                    ram_read    <= 1;
                    state       <= 1;
                    cached      <= 0;
                end
            end
        end
    end
end

endmodule