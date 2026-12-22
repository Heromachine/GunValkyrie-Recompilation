# Function seeds

Start with no manual seeds. The Phase 0 Ghidra project and both disassemblers
agree on the known entry, startup callback, main loop, and sampled asset readers.
Add a seed only after checking an unresolved target against the exact XBE bytes
and Ghidra, then document the call path and reason here. Keep runtime ICALL
feedback in a separate file so it is not confused with hand-verified seeds.

