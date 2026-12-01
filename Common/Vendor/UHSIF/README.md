# WCH UHSIF dependency

Copied without modification from the user-specified reference project:

`C:/MounRiver/Project/CH32H417_Logic_Analyzer_2v0/CH32H417_Logic_Analyzer_APP/Common/ch32h417_uhsif.h`

`C:/MounRiver/Project/CH32H417_Logic_Analyzer_2v0/CH32H417_Logic_Analyzer_APP/Common/ch32h417_uhsif_it.o`

Object SHA256: `215a38a32cb408c605e5491d1b57bc65a772f6f6d0abfdde8313831ad0a767a7`.

The WCH header's copyright/use restrictions remain intact. The implementation is supplied as a precompiled RISC-V object, not newly recovered source. Only the V5F APP links this object. Diagnostic callbacks and bounded capture policy live in `Common/Recovery/uhsif_capture.c`.

Runtime USB3 U3 compatibility is an explicitly selected local diagnostic profile; reset restores the project's normal 1209:D419 identity. The compatibility profile uses the reference device identity for the already-installed CH375 driver and is not a new allocated USB identity for product distribution.
