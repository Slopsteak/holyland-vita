/* PS Vita: vita-elf-create writes the module's tables (its imports and exports, a few KB) after the end of the
   program's first segment, in the gap before the data, which the linker starts at a 64 KB line. A program whose
   code ends within those few KB of the line does not package ("Cannot allocate ... for SCE data at end of
   segment 0; segment 1 overlaps"). Here the place after the code is pushed over the line when it is within 4 KB
   of it, so the data starts later and the gap is never smaller than that. Read with the linker's own script
   (INSERT). */
SECTIONS
{
  . = ((. & 0xFFFF) > 0xF000) ? ALIGN(0x10000) + 16 : .;
}
INSERT AFTER .eh_frame;
