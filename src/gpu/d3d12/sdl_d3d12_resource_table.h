// CPU descriptors and their GPU-visible copies do not own their resources.
// Share slot references between recordings until the table changes. Each entry
// points into the backing resource rather than its short-lived public handle.
typedef struct D3D12ResourceTableViews
{
    SDL_AtomicInt referenceCount;
    Uint32 count;
    SDL_AtomicInt **slots;
} D3D12ResourceTableViews;

typedef struct D3D12ResourceTableUse
{
    SDL_AtomicInt *tableReferences;
    D3D12ResourceTableViews *views;
} D3D12ResourceTableUse;

typedef struct D3D12ResourceTableUses
{
    D3D12ResourceTableUse *entries;
    int count;
    int capacity;
} D3D12ResourceTableUses;

static D3D12ResourceTableViews *D3D12_INTERNAL_CreateTableViews(Uint32 count)
{
    // Bounded by the device's texture and storage buffer limits.
    D3D12ResourceTableViews *views = (D3D12ResourceTableViews *)SDL_calloc(1, sizeof(*views) + count * sizeof(*views->slots));
    if (views) {
        SDL_SetAtomicInt(&views->referenceCount, 1);
        views->count = count;
        views->slots = (SDL_AtomicInt **)(views + 1);
    }
    return views;
}

static void D3D12_INTERNAL_ReleaseTableViews(D3D12ResourceTableViews *views)
{
    if (views && SDL_AtomicDecRef(&views->referenceCount)) {
        for (Uint32 i = 0; i < views->count; i += 1) {
            if (views->slots[i]) {
                (void)SDL_AtomicDecRef(views->slots[i]);
            }
        }
        SDL_free(views);
    }
}

static void D3D12_INTERNAL_SetTableView(D3D12ResourceTableViews *views, Uint32 slot, SDL_AtomicInt *resource)
{
    SDL_AtomicInt *previous = views->slots[slot];
    if (previous != resource) {
        if (resource) {
            SDL_AtomicIncRef(resource);
        }
        if (previous) {
            (void)SDL_AtomicDecRef(previous);
        }
        views->slots[slot] = resource;
    }
}

// Fork at most once per batch of updates, only if a command still holds the old descriptors.
static bool D3D12_INTERNAL_PrepareTableUpdate(D3D12ResourceTableViews **current)
{
    D3D12ResourceTableViews *previous = *current;
    if (SDL_GetAtomicInt(&previous->referenceCount) > 1) {
        D3D12ResourceTableViews *views = D3D12_INTERNAL_CreateTableViews(previous->count);
        if (!views) {
            return false;
        }
        for (Uint32 i = 0; i < previous->count; i += 1) {
            D3D12_INTERNAL_SetTableView(views, i, previous->slots[i]);
        }
        *current = views;
        D3D12_INTERNAL_ReleaseTableViews(previous);
    }
    return true;
}

static bool D3D12_INTERNAL_TrackTableViews(D3D12ResourceTableUses *uses, SDL_AtomicInt *tableReferences, D3D12ResourceTableViews *views)
{
    for (int i = uses->count - 1; i >= 0; i -= 1) {
        if (uses->entries[i].tableReferences == tableReferences && uses->entries[i].views == views) {
            return true;
        }
    }

    RESERVE_ARRAY_SLOT_OR_RETURN_FALSE(uses->entries, uses->count, uses->capacity);
    SDL_AtomicIncRef(tableReferences);
    if (views) {
        SDL_AtomicIncRef(&views->referenceCount);
    }
    uses->entries[uses->count].tableReferences = tableReferences;
    uses->entries[uses->count].views = views;
    uses->count += 1;
    return true;
}

static void D3D12_INTERNAL_ReleaseTableUses(D3D12ResourceTableUses *uses)
{
    for (int i = 0; i < uses->count; i += 1) {
        D3D12_INTERNAL_ReleaseTableViews(uses->entries[i].views);
        (void)SDL_AtomicDecRef(uses->entries[i].tableReferences);
    }
    uses->count = 0;
}
