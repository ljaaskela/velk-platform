#velk_include VELK_ARENA_DEBUG_GLSL
// The word of the GPU check in the debug arena (FrameGlobals::check), which main sets, or
// 0xFFFFFFFF for none.
uint g_check = 0xFFFFFFFFu;

#ifdef VELK_GPU_CHECK
// Notes `value` at `site` (VELK_CHECK_*) when it is not below `limit`, in the debug arena.
void velk_check(uint site, uint value, uint limit, uint a, uint b)
{
    if (value < limit || g_check == 0xFFFFFFFFu) return;
    atomicAdd(velk_debug.data[g_check + VELK_CHECK_SITE_COUNTS + min(site, VELK_CHECK_SITES - 1u)], 1u);
    if (atomicAdd(velk_debug.data[g_check], 1u) != 0u) return;
    velk_debug.data[g_check + 1u] = site;
    velk_debug.data[g_check + 2u] = value;
    velk_debug.data[g_check + 3u] = limit;
    velk_debug.data[g_check + 4u] = a;
    velk_debug.data[g_check + 5u] = b;
}

// Notes at `site` a run of `words` words from `word` that is not all in the culling arena.
void velk_check_words(uint site, uint word, uint words, uint a, uint b)
{
    velk_check(site, word, velk_check_limit(uint(velk_culling.data.length()), words), a, b);
}
// velk_check, and whether `value` is below `limit`.
bool velk_check_ok(uint site, uint value, uint limit, uint a, uint b)
{
    velk_check(site, value, limit, a, b);
    return value < limit;
}
#else
// Without VELK_GPU_CHECK=1 the checks and the reads in their arguments are not compiled.
#define velk_check(site, value, limit, a, b)
#define velk_check_words(site, word, words, a, b)
#define velk_check_ok(site, value, limit, a, b) true
#endif
