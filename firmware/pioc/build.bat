@echo off
REM Assembles ch446q_pioc.asm into ch446q_pioc_inc.h, the same way WCH's own
REM PIOC examples do it (c.f. EVT/EXAM/PIOC/PIOC_IIC/Asm/PIOC_IIC.bat).
REM
REM Requires WASM53B.EXE and BIN_HEX.EXE from WCH's PIOC tool package
REM (ships inside the CH32X035 EVT SDK under EVT/EXAM/PIOC/Tool_Manual/Tool,
REM or from WCH's website). Both are 32-bit Windows console tools - run this
REM on Windows, or under Wine on Linux/macOS. Edit TOOLS below to point at
REM wherever you extracted them.
REM
REM Output: ch446q_pioc_inc.h, a C byte-array initializer to #include from
REM ch446q_pioc.c (see README.md).

set TOOLS=..\..\Tools

%TOOLS%\WASM53B  ch446q_pioc
%TOOLS%\BIN_HEX  ch446q_pioc.BIN  ch446q_pioc_inc.h  /C
pause
