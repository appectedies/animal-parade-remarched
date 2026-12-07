/* __divti3, signed 128-bit division, for the game's link with Zig (tools/setup.py links this object).
 *
 * Zig's C++ library needs it (std::filesystem's file times), and Zig's compiler_rt, the only other
 * place it's defined, is one big object: linking it for this one function also brought in its own
 * memcpy, memset, memcmp, fma, floor and the rest, which then took the place of glibc's. Those are
 * plain portable code; glibc's pick the CPU's own instructions (fma) and its fastest copies when the
 * game starts. The game spent a few percent of its time in Zig's fma alone (one call per multiply-add
 * of the Wii's), and the renderer a fifth in memcpy: a Steam Deck lost about 15% in busy scenes.
 * With this defined, compiler_rt isn't needed and every one of those comes from glibc.
 *
 * Bit by bit (128 steps): only libc++ calls it, a few times per file time. */
__int128 __divti3(__int128 a, __int128 b) {
    unsigned __int128 n = a < 0 ? -(unsigned __int128)a : (unsigned __int128)a;
    unsigned __int128 d = b < 0 ? -(unsigned __int128)b : (unsigned __int128)b;
    unsigned __int128 q = 0, r = 0;
    for (int i = 127; i >= 0; --i) {
        r = (r << 1) | ((n >> i) & 1);
        if (r >= d) {
            r -= d;
            q |= (unsigned __int128)1 << i;
        }
    }
    return (a < 0) != (b < 0) ? -(__int128)q : (__int128)q;
}
