/* ps4/src/tls_align.c -- make the ELF's PT_TLS p_align 32 (PS4-1c). Add this file to EVERY PS4 executable (ps4_use_tls_align()).
 *
 * Found by the probe_hello "threads" step on the console (FW 9.00): `thread_local int tl_value = 7;` read 0 in the main
 * thread. The linked ELF had PT_TLS filesz 4, memsz 0x10, p_align 8, and lld addressed the variable at %fs:0 - 0x10
 * (variant II: offset = -alignTo(memsz, p_align)). create-fself writes the TLS program header into eboot.bin with
 * p_align 0x20 (verified on the packaged eboot.bin: PT_TLS align 0x20 for both the old and the new probe), and the console's
 * loader sizes the TLS block as alignTo(memsz, 0x20) = 0x20, so the initial image sits at %fs:0 - 0x20 and the code read
 * 16 bytes above it: zeros. It works by luck whenever alignTo(memsz, p_align) happens to equal alignTo(memsz, 0x20).
 * One thread-local object with 32-byte alignment raises the output TLS section alignment, hence p_align, to 32, so the
 * linker's offsets and the loader's agree for every program. ps4/tools/check_elf.py verifies it after linking.
 * (Unverified on hardware until the next console run; the probe_hello "tls" step prints the values.) */
__attribute__((used, aligned(32))) _Thread_local char ps4_tls_align_anchor[1];
