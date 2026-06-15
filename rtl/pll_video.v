`timescale 1 ps / 1 ps
/*
 * pll_video.v — PLL de vídeo 50 MHz → 27 MHz para Mister_duke3d
 *
 * Entrada:   refclk   = 50.000 MHz  (oscilador de placa DE10-Nano)
 * Salida:    outclk_0 = 27.000 MHz  → CLK_VIDEO en duke3d.sv
 * locked:    indicador de PLL estabilizado (activo-alto)
 *
 * Parámetros integer-N calculados por Quartus a partir del string de
 * frecuencia (referencia para verificación manual):
 *   M = 81,  N = 5,  C = 30
 *   VCO = 50 × 81 / 5 = 810 MHz  (rango Cyclone V: 600-1600 MHz)
 *   outclk_0 = 810 / 30 = 27.000 MHz  ✓
 *
 * Licencia: GPL-2.0
 */

module pll_video (
    input  wire refclk,    // 50.000 MHz — oscilador onboard DE10-Nano
    input  wire rst,       // reset activo-alto (async)
    output wire outclk_0,  // 27.000 MHz → CLK_VIDEO
    output wire locked     // PLL locked
);

altera_pll #(
    .fractional_vco_multiplier ("false"),
    .reference_clock_frequency ("50.0 MHz"),
    .operation_mode            ("direct"),
    .number_of_clocks          (1),
    .output_clock_frequency0   ("27.000000 MHz"),
    .phase_shift0              ("0 ps"),
    .duty_cycle0               (50),
    .pll_type                  ("General"),
    .pll_subtype               ("General")
) altera_pll_i (
    .rst      (rst),
    .refclk   (refclk),
    .locked   (locked),
    .fboutclk ( ),
    .fbclk    (1'b0),
    .outclk   ({outclk_0})
);

endmodule
