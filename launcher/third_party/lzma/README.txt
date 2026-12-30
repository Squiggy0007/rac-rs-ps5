Parts of 7-Zip 26.06's C folder (Igor Pavlov, public domain): https://github.com/ip7z/7zip, commit d3296e39e1f1f92c7b41c0c3848e65640428d42d.
Unchanged but for LzmaDec.c, which takes 7-Zip's assembler decoder on x86-64: LzmaDecOpt.h, made from asm/LzmaDecOpt.asm (public domain, 7-Zip 26.06,
Asm/x86) with UASM, see its head. -DLZMA_DEC_C builds the C decoder instead.
