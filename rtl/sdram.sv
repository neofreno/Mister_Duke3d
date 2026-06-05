module sdram
(
   input             init,
   input             clk,
   inout  reg [15:0] SDRAM_DQ,
   output reg [12:0] SDRAM_A,
   output reg        SDRAM_DQML,
   output reg        SDRAM_DQMH,
   output reg  [1:0] SDRAM_BA,
   output            SDRAM_nCS,
   output            SDRAM_nWE,
   output            SDRAM_nRAS,
   output            SDRAM_nCAS,
   output            SDRAM_CLK,
   output            SDRAM_CKE,
   input       [1:0] wtbt,
   input      [26:0] addr,
   output     [15:0] dout,
   input      [15:0] din,
   input             we,
   input             rd,
   output reg        ready
);

assign SDRAM_nCS  = chip;
assign SDRAM_nRAS = command[2];
assign SDRAM_nCAS = command[1];
assign SDRAM_nWE  = command[0];
assign SDRAM_CKE  = 1;
assign {SDRAM_DQMH,SDRAM_DQML} = SDRAM_A[12:11];
assign dout = save_addr[0] ? {data[7:0], data[15:8]} : {data[15:8], data[7:0]};

localparam BURST_LENGTH         = 3'b000;
localparam ACCESS_TYPE          = 1'b0;
localparam CAS_LATENCY          = 3'd2;
localparam OP_MODE              = 2'b00;
localparam NO_WRITE_BURST       = 1'b1;
localparam MODE                 = {3'b000, NO_WRITE_BURST, OP_MODE, CAS_LATENCY, ACCESS_TYPE, BURST_LENGTH};
localparam sdram_startup_cycles = 14'd12100;
localparam cycles_per_refresh   = 14'd780;
localparam startup_refresh_max  = 14'b11111111111111;

localparam CMD_NOP             = 3'b111;
localparam CMD_BURST_TERMINATE = 3'b110;
localparam CMD_READ            = 3'b101;
localparam CMD_WRITE           = 3'b100;
localparam CMD_ACTIVE          = 3'b011;
localparam CMD_PRECHARGE       = 3'b010;
localparam CMD_AUTO_REFRESH    = 3'b001;
localparam CMD_LOAD_MODE       = 3'b000;

reg [13:0] refresh_count = startup_refresh_max - sdram_startup_cycles;
reg  [2:0] command = CMD_NOP;
reg [26:0] save_addr;
reg        chip = 0;
reg [15:0] data;

typedef enum
{
    STATE_STARTUP,
    STATE_OPEN_1, STATE_OPEN_2,
    STATE_WRITE,
    STATE_READ,
    STATE_RFSH,
    STATE_IDLE, STATE_IDLE_1, STATE_IDLE_2, STATE_IDLE_3,
    STATE_IDLE_4, STATE_IDLE_5, STATE_IDLE_6, STATE_IDLE_7
} state_t;

always @(posedge clk) begin
    reg old_we, old_rd;
    reg [CAS_LATENCY:0] data_ready_delay;
    reg [15:0] new_data;
    reg  [1:0] new_wtbt;
    reg        new_we;
    reg        new_rd;
    reg        save_we = 1;
    state_t state = STATE_STARTUP;

    SDRAM_DQ <= 16'bZ;
    command <= CMD_NOP;
    refresh_count <= refresh_count + 1'b1;
    data_ready_delay <= {1'b0, data_ready_delay[CAS_LATENCY:1]};

    if(data_ready_delay[0])
        {ready, data} <= {1'b1, SDRAM_DQ};

    case(state)
        STATE_STARTUP: begin
            SDRAM_A  <= 0;
            SDRAM_BA <= 0;

            if (refresh_count == (startup_refresh_max-64)) chip <= 1;
            if (refresh_count == (startup_refresh_max-32)) chip <= 0;

            if (refresh_count == startup_refresh_max-63 || refresh_count == startup_refresh_max-31) begin
                command     <= CMD_PRECHARGE;
                SDRAM_A[10] <= 1;
            end
            if (refresh_count == startup_refresh_max-55 || refresh_count == startup_refresh_max-23)
                command <= CMD_AUTO_REFRESH;
            if (refresh_count == startup_refresh_max-47 || refresh_count == startup_refresh_max-15)
                command <= CMD_AUTO_REFRESH;
            if (refresh_count == startup_refresh_max-39 || refresh_count == startup_refresh_max-7) begin
                command <= CMD_LOAD_MODE;
                SDRAM_A <= MODE;
            end

            ready <= 0;

            if(!refresh_count) begin
                state         <= STATE_IDLE;
                ready         <= 1;
                refresh_count <= 0;
            end
        end

        STATE_IDLE_7: state <= STATE_IDLE_6;
        STATE_IDLE_6: state <= STATE_IDLE_5;
        STATE_IDLE_5: state <= STATE_IDLE_4;
        STATE_IDLE_4: state <= STATE_IDLE_3;
        STATE_IDLE_3: state <= STATE_IDLE_2;
        STATE_IDLE_2: state <= STATE_IDLE_1;
        STATE_IDLE_1: begin
            state <= STATE_IDLE;
            if(refresh_count > cycles_per_refresh) begin
                chip          <= 1;
                state         <= STATE_RFSH;
                command       <= CMD_AUTO_REFRESH;
                refresh_count <= refresh_count - cycles_per_refresh + 1'd1;
            end
        end

        STATE_RFSH: begin
            chip          <= 0;
            state         <= STATE_IDLE_7;
            command       <= CMD_AUTO_REFRESH;
            refresh_count <= refresh_count - cycles_per_refresh + 1'd1;
        end

        STATE_IDLE: begin
            if(refresh_count > (cycles_per_refresh<<1)) state <= STATE_IDLE_1;
            else if(new_rd | new_we) begin
                new_rd    <= 0;
                save_addr <= addr;
                if(~new_we & ~save_we & (save_addr[26:1] == addr[26:1])) begin
                    ready <= 1;
                end else begin
                    new_we   <= 0;
                    save_we  <= new_we;
                    state    <= STATE_OPEN_1;
                    command  <= CMD_ACTIVE;
                    SDRAM_A  <= addr[13:1];
                    SDRAM_BA <= addr[24:23];
                    chip     <= addr[26];
                end
            end
        end

        STATE_OPEN_1: begin
            SDRAM_A <= '1;
            state   <= STATE_OPEN_2;
        end

        STATE_OPEN_2: begin
            SDRAM_A <= {save_we & (new_wtbt ? ~new_wtbt[1] : ~save_addr[0]), save_we & (new_wtbt ? ~new_wtbt[0] : save_addr[0]), 1'b1, save_addr[25], save_addr[22:14]};
            state   <= save_we ? STATE_WRITE : STATE_READ;
        end

        STATE_READ: begin
            state <= STATE_IDLE_5;
            command <= CMD_READ;
            data_ready_delay[CAS_LATENCY] <= 1;
        end

        STATE_WRITE: begin
            state   <= STATE_IDLE_5;
            command <= CMD_WRITE;
            SDRAM_DQ <= new_wtbt ? new_data : {new_data[7:0], new_data[7:0]};
            ready   <= 1;
        end
    endcase

    if(init) begin
        state <= STATE_STARTUP;
        refresh_count <= startup_refresh_max - sdram_startup_cycles;
    end

    old_we <= we;
    if(we & ~old_we)
        {ready, new_we, new_data, new_wtbt} <= {1'b0, 1'b1, din, wtbt};

    old_rd <= rd;
    if(rd & ~old_rd)
        {ready, new_rd} <= {1'b0, 1'b1};
end

altddio_out
#(
    .extend_oe_disable("OFF"),
    .intended_device_family("Cyclone V"),
    .invert_output("OFF"),
    .lpm_hint("UNUSED"),
    .lpm_type("altddio_out"),
    .oe_reg("UNREGISTERED"),
    .power_up_high("OFF"),
    .width(1)
)
sdramclk_ddr
(
    .datain_h(1'b0),
    .datain_l(1'b1),
    .outclock(clk),
    .dataout(SDRAM_CLK),
    .aclr(1'b0),
    .aset(1'b0),
    .oe(1'b1),
    .outclocken(1'b1),
    .sclr(1'b0),
    .sset(1'b0)
);

endmodule