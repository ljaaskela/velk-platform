// The word of the GPU check in the culling arena (FrameGlobals::check), which main sets, or
// 0xFFFFFFFF for none.
uint g_check = 0xFFFFFFFFu;

#ifdef VELK_GPU_CHECK
// Notes `value` at `site` (VELK_CHECK_*) when it is not below `limit`.
void velk_check(uint site, uint value, uint limit, uint a, uint b)
{
    if (value < limit || g_check == 0xFFFFFFFFu) return;
    atomicAdd(cull_words.data[g_check + VELK_CHECK_SITE_COUNTS + min(site, VELK_CHECK_SITES - 1u)], 1u);
    if (atomicAdd(cull_words.data[g_check], 1u) != 0u) return;
    cull_words.data[g_check + 1u] = site;
    cull_words.data[g_check + 2u] = value;
    cull_words.data[g_check + 3u] = limit;
    cull_words.data[g_check + 4u] = a;
    cull_words.data[g_check + 5u] = b;
}

// Notes at `site` a run of `words` words from `word` that is not all in the culling arena.
void velk_check_words(uint site, uint word, uint words, uint a, uint b)
{
    velk_check(site, word, velk_check_limit(uint(cull_words.data.length()), words), a, b);
}
#else
// Without VELK_GPU_CHECK=1 the checks and the reads in their arguments are not compiled.
#define velk_check(site, value, limit, a, b)
#define velk_check_words(site, word, words, a, b)
#endif
