// The light of a view's kept cut's records and of the quad trees' nodes, in the light arena
// (VELK_RECORD_LIGHT, VELK_NODE_LIGHT in light_pool_layout.h), for the view whose globals are `g`:
// the word of an entry, which holds VELK_RECORD_LIGHT_WORDS or VELK_NODE_LIGHT_WORDS words. A
// record or a node the view's table does not hold gets its table's last entry, which stands for
// all such, so that what is read and written stays in the table. Both read the table, so a caller
// first checks velk_light_tables.

// Whether the view whose globals are `g` has both tables (a base of 0xFFFFFFFF for none); without
// them there is no entry to read.
bool velk_light_tables(GlobalData g)
{
    return g.record_light != 0xFFFFFFFFu && g.node_light != 0xFFFFFFFFu;
}

// The entry of the record at word `record` of the culling arena.
uint velk_record_light(GlobalData g, uint record)
{
    uint table = g.record_light;
    uint entries = velk_light.data[table];
    uint e = record >= g.record_pool ? (record - g.record_pool) / VELK_RECORD_END : entries;
    return table + 1u + min(e, entries) * VELK_RECORD_LIGHT_WORDS;
}

// The entry of the node at word `node` of the quad tree at word `tree` (VELK_QUAD_TREE). A node
// past its tree's count is outside it, so it never lands in the next tree's entries.
uint velk_node_light(GlobalData g, uint tree, uint node)
{
    uint table = g.node_light;
    uint entries = velk_light.data[table];
    uint e = entries;
    if (tree >= VELK_QUAD_TREE_WORDS && tree < uint(velk_culling.data.length()) && node >= tree) {
        uint header = tree - VELK_QUAD_TREE_WORDS;
        uint i = (node - tree) / VELK_QUAD_NODE_WORDS;
        if (i < velk_culling.data[header + VELK_QUAD_TREE_NODES]) e = velk_culling.data[header + VELK_QUAD_TREE_NODE_BASE] + i;
    }
    return table + 1u + min(e, entries) * VELK_NODE_LIGHT_WORDS;
}
