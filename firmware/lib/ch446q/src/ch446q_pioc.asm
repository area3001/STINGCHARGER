;
; PIOC (RISC8B) program: shift one CH446Q address+data byte out over
; IO0/IO1 (PC18/PC19 = MUX.DAT/MUX.CS-CK on Sting Charger's U2), so the
; main CPU doesn't have to bit-bang it.
;
; This replaces only the DAT/CS-CK shifting done by Mux_Write() in
; ../src/main.c. MUX.STB (latch) and MUX.RST stay ordinary GPIOs (PA2/PA1)
; driven by the main CPU, since PIOC only owns two pins (IO0/IO1).
;
; Wire protocol (same as the bit-banged version): 7 address bits, MSB
; first - X3 X2 X1 X0 Y2 Y1 Y0 ON - each bit set up on DAT, then a
; CS-CK pulse. See ../src/main.c's Mux_Write() for the reference this was
; translated from, and README.md for the CH446Q caveats.
;
; Host (main CPU) <-> PIOC handshake, matching WCH's own PIOC examples
; (c.f. PIOC_IIC's IIC_HOST prologue):
;   1. CPU writes the byte to shift into MUX_BYTE (R8_DATA_REG0)
;   2. CPU writes any value to R8_CTRL_WR to kick off the shift
;   3. CPU polls R8_SYS_CFG.RB_INT_REQ, then clears it by writing R8_CTRL_RD
;
; NOT YET VERIFIED against a CH446Q timing diagram, WASM53B, or real
; hardware - see ../pioc/README.md before trusting this.
;
INCLUDE             PIOC_INC.ASM
;
                    ORG   0x0000
                    DW    0x0000
                    JMP   MCU_START
                    DW    0x0FFF
;
MUX_BYTE            EQU   SFR_DATA_REG0     ; byte to shift: X3 X2 X1 X0 Y2 Y1 Y0 ON
;
; ~1us delay unit (copied from WCH's PIOC_IIC.ASM, assumes Fsys=48MHz):
; pass the delay count in A before CALL.
CLK_10:             NOP
                    NOP
                    NOP
                    NOP
                    NOP
                    NOP
                    RET
;
DELAY_US:           CALL  CLK_10
                    NOP
                    CALL  CLK_10
                    NOP
                    CALL  CLK_10
                    NOP
                    CALL  CLK_10
                    NOP
                    ADDL  0xFF
                    NOP
                    JNZ   DELAY_US
                    RET
;
; SFR_PORT_DIR: 1 = output, 0 = input. "The default direction after reset is
; input" (PIOC-EN.pdf 5.8), and WCH's own 1-Wire example annotates
; BS SFR_PORT_DIR,SB_PORT_DIR0 as "LOW" (driving) against
; BC ... as "PULLUP" (released). This used to use BC for both, which left
; IO0/IO1 as inputs - so the program ran but drove nothing.
MCU_START:          BS    SFR_PORT_DIR,SB_PORT_DIR0    ; IO0 (DAT)   = output
                    BS    SFR_PORT_DIR,SB_PORT_DIR1    ; IO1 (CS/CK) = output
                    BC    SFR_PORT_IO,SB_PORT_OUT1      ; CS/CK idle low
;
MUX_LOOP:           WAITB WB_DATA_MW_SR_1               ; wait for the main CPU to kick a shift
                    MOV   SFR_CTRL_WR,A                  ; ack it (clears the wait flag)
                    MOV   MUX_BYTE,A
                    MOVA  SFR_DATA_EXCH                  ; SFR_DATA_EXCH := MUX_BYTE (shift source)
;
                    BP2F  BO_PORT_OUT0,7                 ; ADDR6 (Y2) first ... ADDR0 (X0) at bit 1
                    MOVL  0x01
                    CALL  DELAY_US
                    BS    SFR_PORT_IO,SB_PORT_OUT1
                    MOVL  0x01
                    CALL  DELAY_US
                    BC    SFR_PORT_IO,SB_PORT_OUT1
                    MOVL  0x01
                    CALL  DELAY_US
;
                    BP2F  BO_PORT_OUT0,6
                    MOVL  0x01
                    CALL  DELAY_US
                    BS    SFR_PORT_IO,SB_PORT_OUT1
                    MOVL  0x01
                    CALL  DELAY_US
                    BC    SFR_PORT_IO,SB_PORT_OUT1
                    MOVL  0x01
                    CALL  DELAY_US
;
                    BP2F  BO_PORT_OUT0,5
                    MOVL  0x01
                    CALL  DELAY_US
                    BS    SFR_PORT_IO,SB_PORT_OUT1
                    MOVL  0x01
                    CALL  DELAY_US
                    BC    SFR_PORT_IO,SB_PORT_OUT1
                    MOVL  0x01
                    CALL  DELAY_US
;
                    BP2F  BO_PORT_OUT0,4
                    MOVL  0x01
                    CALL  DELAY_US
                    BS    SFR_PORT_IO,SB_PORT_OUT1
                    MOVL  0x01
                    CALL  DELAY_US
                    BC    SFR_PORT_IO,SB_PORT_OUT1
                    MOVL  0x01
                    CALL  DELAY_US
;
                    BP2F  BO_PORT_OUT0,3
                    MOVL  0x01
                    CALL  DELAY_US
                    BS    SFR_PORT_IO,SB_PORT_OUT1
                    MOVL  0x01
                    CALL  DELAY_US
                    BC    SFR_PORT_IO,SB_PORT_OUT1
                    MOVL  0x01
                    CALL  DELAY_US
;
                    BP2F  BO_PORT_OUT0,2
                    MOVL  0x01
                    CALL  DELAY_US
                    BS    SFR_PORT_IO,SB_PORT_OUT1
                    MOVL  0x01
                    CALL  DELAY_US
                    BC    SFR_PORT_IO,SB_PORT_OUT1
                    MOVL  0x01
                    CALL  DELAY_US
;
                    BP2F  BO_PORT_OUT0,1
                    MOVL  0x01
                    CALL  DELAY_US
                    BS    SFR_PORT_IO,SB_PORT_OUT1
                    MOVL  0x01
                    CALL  DELAY_US
                    BC    SFR_PORT_IO,SB_PORT_OUT1
                    MOVL  0x01
                    CALL  DELAY_US
;
; Bit 0 is the SWITCH STATE, not an address bit. Per CH446DS1 it is presented
; on DAT and latched by the STB pulse the main CPU issues - it must NOT be
; clocked, or the 8th edge shifts the first address bit off the end.
                    BP2F  BO_PORT_OUT0,0
                    MOVL  0x01
                    CALL  DELAY_US
;
                    BS    SFR_SYS_CFG,SB_INT_REQ         ; tell the main CPU the shift is done
                    JMP   MUX_LOOP
;
END
;
