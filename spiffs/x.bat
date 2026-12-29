ECHO ON
TIME /T
DATE /T
ECHO X.BAT V1.5
MEM
TYPE D1:CONFIG.SYS
CAR:RAMDISK.SYS H: 8
ECHO ENTER "J:":DOS >>X
ECHO BASIC <<X
ERASE D2:RUNTIME.COM
SET HALTFILE=D3:\HALT
SET LOGFILE=D3:\LOG

:LOOP
POKE 77,0
D1:
TIME /T
DATE /T
DIR D1:
;PEEK 88
;MDUMP 39968 32
;PEEK 560 
;MDUMP 40960 8
ECHO BASIC <<X
ECHO LOCAL COPIES
COPY D1:A D2:A
; Every copy checked as it's made (V1.5), so the first file that fails is
; the copy that went wrong, while main's SIO ring still holds its sectors.
; The first D2:A is overwritten below (kept: part of the old sequence).
D1:CMPHALT.EXE D1:A D2:A 1 $HALTFILE$ $LOGFILE$
COPY D2:A D2:B
; The failure path's test: one byte of D2:B damaged, so D2:A (and D2:D after
; it) differ from D1:A, and the D2 image the Sidecar saves holds it. A D2:
; file. Decimal: $ is SDX's variable marker in a batch file. The tools
; are on D1: (read only here); D2: keeps its room for A, B and D.
;D1:CORRUPT.EXE D2:B 5000 85 $LOGFILE$
D1:CMPHALT.EXE D1:A D2:B 1 $HALTFILE$ $LOGFILE$
COPY D2:B D2:A
D1:CMPHALT.EXE D1:A D2:A 1 $HALTFILE$ $LOGFILE$
DIR D2:
ECHO BASIC <<X
ECHO RAMDISK COPIES 
; The RAMDISK is H: (D8:), not O:, so programs reach it: CIO knows
; D1:-D9: only. cmphalt checks every copy in it.
COPY D2:A D8:A
D1:CMPHALT.EXE D1:A D8:A 1 $HALTFILE$ $LOGFILE$
COPY D8:A D8:B
; The RAMDISK copy damaged instead (XBAT_CORRUPT=D8).
;D1:CORRUPT.EXE D8:B 7000 85 $LOGFILE$
D1:CMPHALT.EXE D1:A D8:B 1 $HALTFILE$ $LOGFILE$
COPY D8:B D8:C
D1:CMPHALT.EXE D1:A D8:C 1 $HALTFILE$ $LOGFILE$
COPY D8:C D2:D
D1:CMPHALT.EXE D1:A D2:D 1 $HALTFILE$ $LOGFILE$
ECHO BASIC <<X
DIR D8:
ECHO BASIC <<X
ERASE D2:A
ERASE D2:B
ERASE D8:A
ERASE D8:B
ERASE D8:C
ECHO BASIC <<X
SET SMBMOUNT=D4:
ECHO SMB COPIES
COPY $SMBMOUNT$\FOO $SMBMOUNT$\FOO2
COPY $SMBMOUNT$\FOO2 $SMBMOUNT$\FOO3
DIR $SMBMOUNT$\
ECHO LOOP COMPLETE >>D3:\LOG
ECHO BASIC <<X
GOTO LOOP
