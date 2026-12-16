/* cmphalt's link: llvm-mos's atari8-dos link.ld, with a hole at $79E0-$81FF
   for its two 1 KB read buffers, fixed where they were when .1's D1:A read
   came back with zeros (2026-12-15): buffer 0 at $79E2, in the $4000-$7FFF
   bank window that SDX's banked sector buffers share, buffer 1 at $7DE4,
   across $8000. The program grew over them, so its code is split: most
   below the hole with its data, .text.hi (scan()) above it, so the C stack
   (down from MEMTOP) keeps $9xxx. */

__rc0 = 0x80;
INCLUDE imag-regs.ld
ASSERT(__rc31 == 0x9f, "Inconsistent zero page map.")

cmphalt_buf0 = 0x79E2;
cmphalt_buf1 = 0x7DE4;

MEMORY {
    zp : ORIGIN = __rc31 + 1, LENGTH = 0x100 - (__rc31 + 1)
    ram (rw) : ORIGIN = 0x2000, LENGTH = 0x79E0 - 0x2000
    hi (rw) : ORIGIN = 0x8200, LENGTH = 0x9800 - 0x8200
}

REGION_ALIAS("c_readonly", ram)
REGION_ALIAS("c_writeable", ram)

SECTIONS {
    .text_hi : { __text_hi_start = .; *(.text.hi .text.hi.*) __text_hi_end = .; } >hi
    INCLUDE c.ld
}

__lo_end = LOADADDR(.data) + SIZEOF(.data);
ASSERT(__lo_end <= 0x79E0, "cmphalt: code below the buffers runs into them")
ASSERT(__heap_start <= 0x79E0, "cmphalt: data below the buffers runs into them")
ASSERT(__text_hi_start >= 0x81E4, "cmphalt: code above the buffers runs into them")

OUTPUT_FORMAT {
    SHORT(0xffff)
    SHORT(0x02e0)
    SHORT(0x02e1)
    SHORT(_start)
    SHORT(0x2000)
    SHORT(--__lo_end - 1)
    TRIM(ram)
    SHORT(0x8200)
    SHORT(--__text_hi_end - 1)
    TRIM(hi)
}
