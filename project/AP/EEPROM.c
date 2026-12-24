#include "EEPROM.h"
#include <string.h>
#include <stdlib.h>
#include "cli.h"
#include "dbg_log.h"
#include "utils.h"
#include "ht32f5xxxx_wdt.h"

int32_t Emulated_EEPROM_Read_Cooking_Session_Num_Flash(void);

/* =====================================================================================================
 * Cooking-session store (1.1.4) - ring store with lazy erase + aggregate journal
 * Spec: docs/eCook3_1.1.4_store_full_and_flash_wear_spec.md (D-16)
 *
 * Same flash area and same 20-byte record as before, starting at COOK_SESSION_BASE_ADDR.
 *
 *   - Each slot is FREE (all five words erased), LIVE (pan 'L', 'R' or COOK_AGG_PAN) or DEAD (anything
 *     else). A record is deleted by programming its first word to 0: no page with other records is erased.
 *   - Ring: new records go to g_cook_head and the head moves on, wrapping after the last slot. A page is
 *     erased only when the head needs it ("erase-ahead") and only if no LIVE record overlaps it. Each
 *     store page is therefore erased about once per lap of the store, not once per upload.
 *   - At least one FREE slot is always kept. FREE slots only exist in the gap between the newest and the
 *     oldest record, so at boot the head is the start of a FREE run (spec 4.3).
 *   - The store-full aggregate does not live in the store. It is kept in the aggregate journal page
 *     (AGJ_ADDR, the old session-counter page) as append-only snapshots. A fold never erases a page that
 *     holds raw records.
 *   - The index API ("session index", oldest = 0) presents the aggregate as the newest record, so the
 *     payload code sees the same sequence as before.
 *   - Before an erase-ahead an 'E' entry naming the page goes into the journal, and is killed when the
 *     erase is done. A power cut inside the erase is finished at the next boot.
 * ===================================================================================================== */
#define COOK_SLOT_FREE 0u
#define COOK_SLOT_LIVE 1u
#define COOK_SLOT_DEAD 2u
#define COOK_N            ((uint32_t)COOK_SESSION_MAX_COUNT)
#define COOK_SLOT_ADDR(i) (COOK_SESSION_BASE_ADDR + ((uint32_t)(i) * COOK_SESSION_SIZE))
#define COOK_NEXT(i)      ((((uint32_t)(i)) + 1u) % COOK_N)
#define COOK_STORE_END    (COOK_SESSION_BASE_ADDR + (COOK_N * COOK_SESSION_SIZE))  /* first byte after the last slot */
#define PAGE_OF(a)        (((uint32_t)(a)) & ~((uint32_t)FLASH_PAGE_SIZE - 1u))
#define AGJ_ENTRY_ADDR(k) (AGJ_ADDR + 4u + ((uint32_t)(k) * COOK_SESSION_SIZE))
#define AGJ_PAN_TOMB      'T'
#define AGJ_PAN_ERASE     'E'

#if ((4 + (AGJ_ENTRIES * COOK_SESSION_SIZE)) > FLASH_PAGE_SIZE)
#error "aggregate journal does not fit its page"
#endif
#if (AGJ_ADDR + FLASH_PAGE_SIZE > COOK_SESSION_BASE_ADDR)
#error "aggregate journal overlaps the session store"
#endif

static uint16_t g_cook_head = 0;    /* next slot to write */
static uint16_t g_cook_live = 0;    /* LIVE raw records in the store */
static bool g_cook_scanned = false;
static bool g_cook_full_logged = false;
static bool g_agg_valid = false;    /* the journal holds a current aggregate */
static CookSession g_agg;
static uint8_t g_agj_next = 0;      /* next journal entry to write (AGJ_ENTRIES = page used up) */

/* 1.1.4: cooking blocks stored (LIVE raw records + the aggregate, as Emulated_EEPROM_Read_Cooking_Session_Num()),
 * kept up to date after every change to the store, for the debugger watch window. Only written here. */
volatile uint16_t g_cook_blocks_stored = 0;
static void cook_count_sync(void) {
    g_cook_blocks_stored = (uint16_t)(g_cook_live + (g_agg_valid ? 1u : 0u));
}

/* ------------------------------------------------------------------------------------ record helpers */
static bool rec_blank(uint32_t addr) {
    return (bool)(rw(addr) == 0xFFFFFFFFu && rw(addr + 4u) == 0xFFFFFFFFu && rw(addr + 8u) == 0xFFFFFFFFu &&
                  rw(addr + 12u) == 0xFFFFFFFFu && rw(addr + 16u) == 0xFFFFFFFFu);
}

static uint8_t cook_slot_state(uint32_t slot) {
    uint32_t addr = COOK_SLOT_ADDR(slot);
    uint32_t w0 = rw(addr);
    uint8_t pan = (uint8_t)(w0 & 0xFFu);
    if (w0 == 0xFFFFFFFFu) {
        /* FREE only if the whole slot is erased; a half-written slot must never be written again */
        return rec_blank(addr) ? COOK_SLOT_FREE : COOK_SLOT_DEAD;
    }
    return (pan == 'L' || pan == 'R' || pan == COOK_AGG_PAN) ? COOK_SLOT_LIVE : COOK_SLOT_DEAD;
}

static CookSession rec_read(uint32_t session_addr) {
    CookSession session;
    uint32_t w0 = rw(session_addr);
    uint32_t w1 = rw(session_addr + 4);
    uint32_t w2 = rw(session_addr + 8);
    uint32_t w;

    session.pan = (char)(w0 & 0xFF);
    session.onT = (long)(((w0 >> 8) & 0xFFFFFF) | ((w1 & 0xFF) << 24));
    session.offT = (long)(((w1 >> 8) & 0xFFFFFF) | ((w2 & 0xFF) << 24));
    session.pwr = (uint16_t)((w2 >> 8) & 0xFFFF);
    w = rw(session_addr + 12);
    memcpy(&session.Ag, &w, sizeof(session.Ag));
    w = rw(session_addr + 16);
    memcpy(&session.Vg, &w, sizeof(session.Vg));
    session.PwrC = (float)(session.pwr * (session.offT - session.onT)) / 3600.0f;
    return session;
}

/* Words 1..4 first, the word with the pan last: a record only becomes LIVE once it is complete. */
static ErrStatus rec_write(uint32_t session_addr, char pan, long onT, long offT, uint16_t pwr, float Ag, float Vg) {
    uint32_t w;
    w = ((uint32_t)(onT >> 24) & 0xFF) | ((uint32_t)(offT & 0xFFFFFF) << 8);
    if (FLASH_ProgramWordData(session_addr + 4, w) != FLASH_COMPLETE) return ERROR;
    w = ((uint32_t)(offT >> 24) & 0xFF) | ((uint32_t)pwr << 8);
    if (FLASH_ProgramWordData(session_addr + 8, w) != FLASH_COMPLETE) return ERROR;
    memcpy(&w, &Ag, sizeof(w));
    if (FLASH_ProgramWordData(session_addr + 12, w) != FLASH_COMPLETE) return ERROR;
    memcpy(&w, &Vg, sizeof(w));
    if (FLASH_ProgramWordData(session_addr + 16, w) != FLASH_COMPLETE) return ERROR;
    w = (uint32_t)(uint8_t)pan | ((uint32_t)(onT & 0xFFFFFF) << 8);
    if (FLASH_ProgramWordData(session_addr, w) != FLASH_COMPLETE) return ERROR;
    return SUCCESS;
}

static FLASH_State cook_erase_page(uint32_t page) {
    uint32_t primask = __get_PRIMASK();
    FLASH_State st;
    __disable_irq();
    WDT_Restart();
    st = FLASH_ErasePage(page);
    __set_PRIMASK(primask);
    return st;
}

static bool page_blank(uint32_t page) {
    uint32_t i;
    for (i = 0; i < FLASH_PAGE_SIZE; i += 4u) {
        if (rw(page + i) != 0xFFFFFFFFu) {
            return false;
        }
    }
    return true;
}

/* ------------------------------------------------------------------------------- aggregate journal */
static void agj_format(void) {
    if (!page_blank(AGJ_ADDR)) {
        (void)cook_erase_page(AGJ_ADDR);
    }
    (void)FLASH_ProgramWordData(AGJ_ADDR, AGJ_MAGIC);
    g_agj_next = 0;
}

/* Append one journal entry. When the page is used up it is compacted first: erased and, for an 'E'
 * entry, the current aggregate written back as entry 0 (an 'A' or 'T' entry replaces it anyway).
 * Returns the entry index, or -1. */
static int32_t agj_append(char pan, long onT, long offT, uint16_t pwr, float Ag, float Vg) {
    uint32_t k;
    if (g_agj_next >= AGJ_ENTRIES) {
        bool keep = (bool)(g_agg_valid && pan == AGJ_PAN_ERASE);
        CookSession cur = g_agg;
        if (cook_erase_page(AGJ_ADDR) != FLASH_COMPLETE) {
            DLOGE(DC_COOK, "agg journal erase failed");
            return -1;
        }
        (void)FLASH_ProgramWordData(AGJ_ADDR, AGJ_MAGIC);
        g_agj_next = 0;
        if (keep) {
            g_agj_next = 1;
            if (rec_write(AGJ_ENTRY_ADDR(0), COOK_AGG_PAN, cur.onT, cur.offT, cur.pwr, cur.Ag, cur.Vg) != SUCCESS) {
                g_agg_valid = false;
                DLOGE(DC_COOK, "agg lost in journal compaction (flash write)");
            }
        } else if (pan != COOK_AGG_PAN) {
            g_agg_valid = false;          /* tombstone into an empty journal: nothing to keep */
        }
        DLOG(DC_COOK, "agg journal compacted");
    }
    k = g_agj_next++;
    if (rec_write(AGJ_ENTRY_ADDR(k), pan, onT, offT, pwr, Ag, Vg) != SUCCESS) {
        (void)FLASH_ProgramWordData(AGJ_ENTRY_ADDR(k), 0u);   /* never leave a half entry that could read LIVE */
        cook_count_sync();
        return -1;
    }
    cook_count_sync();
    return (int32_t)k;
}

/* Boot: read the journal, finish an interrupted erase-ahead, find the current aggregate. */
static void agj_load(void) {
    uint32_t k;
    g_agg_valid = false;
    g_agj_next = 0;
    if (rw(AGJ_ADDR) != AGJ_MAGIC) {
        /* first boot after 1.1.3.1 / an older 1.1.4 build (session counter word) or after the bootloader erase */
        agj_format();
        DLOGW(DC_COOK, "agg journal initialised");
        return;
    }
    for (k = 0; k < AGJ_ENTRIES; k++) {
        uint32_t a = AGJ_ENTRY_ADDR(k);
        uint32_t w0 = rw(a);
        uint8_t pan = (uint8_t)(w0 & 0xFFu);
        if (rec_blank(a)) {
            continue;
        }
        g_agj_next = (uint8_t)(k + 1u);
        if (w0 == 0xFFFFFFFFu || w0 == 0u) {
            continue;                                   /* half-written or killed */
        }
        if (pan == (uint8_t)COOK_AGG_PAN) {
            g_agg = rec_read(a);
            g_agg_valid = true;
        } else if (pan == (uint8_t)AGJ_PAN_TOMB) {
            g_agg_valid = false;
        } else if (pan == (uint8_t)AGJ_PAN_ERASE) {
            uint32_t page = (uint32_t)rec_read(a).onT;
            if (page >= COOK_SESSION_BASE_ADDR && page < COOK_STORE_END && PAGE_OF(page) == page) {
                (void)cook_erase_page(page);            /* nothing was written there after the 'E' entry */
                DLOGW(DC_COOK, "erase of page %x repeated", (unsigned int)page);
            }
            (void)FLASH_ProgramWordData(a, 0u);
        }
    }
}

/* -------------------------------------------------------------------------------------- ring store */
static void cook_scan(void) {
    uint32_t i, s0 = COOK_N, last_live = COOK_N, live = 0;
    uint32_t run_start = 0, best_start = 0, best_len = 0, len = 0, runs = 0;
    bool in_run = false;

    agj_load();
    for (i = 0; i < COOK_N; i++) {
        uint8_t st = cook_slot_state(i);
        if (st == COOK_SLOT_LIVE) {
            live++;
            last_live = i;
        }
        if (st != COOK_SLOT_FREE && s0 == COOK_N) {
            s0 = i;
        }
    }
    if (s0 == COOK_N) {
        g_cook_head = 0;                                /* store blank */
    } else {
        for (i = 1; i <= COOK_N; i++) {                 /* circular walk that ends on s0 (not FREE) */
            uint32_t s = (s0 + i) % COOK_N;
            if (cook_slot_state(s) == COOK_SLOT_FREE) {
                if (!in_run) {
                    in_run = true;
                    run_start = s;
                    len = 0;
                    runs++;
                }
                len++;
            } else if (in_run) {
                in_run = false;
                if (len > best_len) {
                    best_len = len;
                    best_start = run_start;
                }
            }
        }
        if (runs > 0u) {
            g_cook_head = (uint16_t)best_start;
        } else {
            /* no FREE slot: a full store written linearly by 1.1.3.1 or older. The order is slot 0..N-1;
             * the head goes after the newest LIVE record so that drained top pages can be reused. */
            g_cook_head = (uint16_t)((last_live == COOK_N) ? 0u : COOK_NEXT(last_live));
        }
    }
    g_cook_live = (uint16_t)live;
    g_cook_scanned = true;
    g_cook_full_logged = false;
    cook_count_sync();
    DLOG(DC_COOK, "ring head %u live %u agg %u", (unsigned int)g_cook_head, (unsigned int)g_cook_live,
         (unsigned int)(g_agg_valid ? (uint32_t)g_agg.offT : 0u));
}

/* slot number of the n-th LIVE raw record in ring order (oldest = 0), or -1 */
static int32_t cook_slot_of(uint32_t session_index) {
    uint32_t p, n = 0;
    if (!g_cook_scanned) {
        cook_scan();
    }
    for (p = 0; p < COOK_N; p++) {
        uint32_t s = (g_cook_head + p) % COOK_N;
        if (cook_slot_state(s) == COOK_SLOT_LIVE) {
            if (n == session_index) {
                return (int32_t)s;
            }
            n++;
        }
    }
    return -1;
}

/* true if a LIVE record overlaps the store page starting at "page" */
static bool cook_page_has_live(uint32_t page) {
    uint32_t lo, hi, s;
    lo = (page > COOK_SESSION_BASE_ADDR) ? (page - COOK_SESSION_BASE_ADDR) / COOK_SESSION_SIZE : 0u;
    hi = (page + FLASH_PAGE_SIZE - 1u - COOK_SESSION_BASE_ADDR) / COOK_SESSION_SIZE;
    if (hi >= COOK_N) {
        hi = COOK_N - 1u;
    }
    for (s = lo; s <= hi; s++) {
        if (cook_slot_state(s) == COOK_SLOT_LIVE) {
            return true;
        }
    }
    return false;
}

/* Page holding the first programmed word of a slot, or 0 if that page may not be erased now. */
static uint32_t cook_erasable_page(uint32_t slot) {
    uint32_t a = COOK_SLOT_ADDR(slot), w, page;
    page = PAGE_OF(a);
    for (w = 0; w < COOK_SESSION_SIZE; w += 4u) {
        if (rw(a + w) != 0xFFFFFFFFu) {
            page = PAGE_OF(a + w);
            break;
        }
    }
    if (page < COOK_SESSION_BASE_ADDR || page >= COOK_STORE_END || page >= LIBCFG_FLASH_SIZE) {
        return 0u;
    }
    return cook_page_has_live(page) ? 0u : page;
}

static void cook_erase_ahead(uint32_t page) {
    int32_t e = agj_append(AGJ_PAN_ERASE, (long)page, 0, 0, 0.0f, 0.0f);
    DLOG(DC_COOK, "erase-ahead page %x (head %u)", (unsigned int)page, (unsigned int)g_cook_head);
    (void)cook_erase_page(page);
    if (e >= 0) {
        (void)FLASH_ProgramWordData(AGJ_ENTRY_ADDR((uint32_t)e), 0u);
    }
}

/* Newest LIVE slot before slot h (walking backwards), or COOK_N if there is none. */
static uint32_t cook_newest_live_before(uint32_t h) {
    uint32_t p;
    for (p = 1u; p <= COOK_N; p++) {
        uint32_t s = (h + COOK_N - p) % COOK_N;
        if (cook_slot_state(s) == COOK_SLOT_LIVE) {
            return s;
        }
    }
    return COOK_N;
}

/* The head has reached the oldest record (or the reserve slot just before it). Records deleted
 * newest-first (LIFO upload) left DEAD slots behind the head: move the head back to just after the newest
 * LIVE record, which is still inside the gap, so their pages can be erased and reused. Once per call. */
static bool cook_retreat(bool *done) {
    uint32_t h = g_cook_head;
    uint32_t nl;
    if (*done) {
        return false;
    }
    *done = true;
    nl = cook_newest_live_before(h);
    if (nl == COOK_N || COOK_NEXT(nl) == h) {
        return false;
    }
    g_cook_head = (uint16_t)COOK_NEXT(nl);
    DLOG(DC_COOK, "ring head back from %u to %u", (unsigned int)h, (unsigned int)g_cook_head);
    return true;
}

/* Make the head slot writable while keeping at least one FREE slot after it. False = store full. */
static bool cook_ensure_room(void) {
    uint32_t guard;
    bool retreated = false;
    if (!g_cook_scanned) {
        cook_scan();
    }
    for (guard = 0; guard < COOK_N + 64u; guard++) {
        uint32_t h = g_cook_head, h1, p, page;
        uint8_t st = cook_slot_state(h);
        if (st == COOK_SLOT_LIVE) {
            if (cook_retreat(&retreated)) {
                continue;
            }
            break;                                      /* reached the oldest record */
        }
        if (st == COOK_SLOT_DEAD) {
            page = cook_erasable_page(h);
            if (page != 0u) {
                cook_erase_ahead(page);
            } else {
                g_cook_head = (uint16_t)COOK_NEXT(h);   /* deleted record in a page still in use: step over it */
            }
            continue;
        }
        h1 = COOK_NEXT(h);
        st = cook_slot_state(h1);
        if (st == COOK_SLOT_FREE) {
            g_cook_full_logged = false;
            return true;
        }
        if (st == COOK_SLOT_DEAD) {
            page = cook_erasable_page(h1);
            if (page != 0u) {
                cook_erase_ahead(page);
                continue;
            }
        }
        /* h1 cannot be freed now: writing h is still fine if another FREE slot follows before a LIVE one */
        for (p = COOK_NEXT(h1); p != h; p = COOK_NEXT(p)) {
            uint8_t sp = cook_slot_state(p);
            if (sp == COOK_SLOT_FREE) {
                g_cook_full_logged = false;
                return true;
            }
            if (sp == COOK_SLOT_LIVE) {
                break;
            }
        }
        if (cook_retreat(&retreated)) {
            continue;                                   /* e.g. head on the reserve slot, oldest record next */
        }
        break;
    }
    if (!g_cook_full_logged) {
        g_cook_full_logged = true;
        DLOG(DC_COOK, "store full: head %u, live %u", (unsigned int)g_cook_head, (unsigned int)g_cook_live);
    }
    return false;
}

/* ------------------------------------------------------------------------------------------- API */
CookSession Emulated_EEPROM_Read_Cook_Session(uint32_t session_index)
{
    int32_t slot;
    if (!g_cook_scanned) {
        cook_scan();
    }
    if (g_agg_valid && session_index == (uint32_t)g_cook_live) {
        return g_agg;                                   /* the aggregate is always the newest record */
    }
    slot = cook_slot_of(session_index);
    if (slot < 0) {
        CookSession none;
        memset(&none, 0, sizeof(none));
        return none;
    }
    return rec_read(COOK_SLOT_ADDR((uint32_t)slot));
}

/* 1.1.4: true when the next session cannot get a slot. The caller then folds into the aggregate. */
bool Emulated_EEPROM_Cook_Store_Full(void) {
    return (bool)!cook_ensure_room();
}

bool Emulated_EEPROM_Read_Aggregate(CookSession *out) {
    if (!g_cook_scanned) {
        cook_scan();
    }
    if (!g_agg_valid) {
        return FALSE;
    }
    *out = g_agg;
    return TRUE;
}

/* New aggregate snapshot (cumulative). Never erases a page with raw records. */
ErrStatus Emulated_EEPROM_Write_Aggregate(long onT, long offT, uint16_t pwr, float Ag, float Vg) {
    int32_t k;
    if (!g_cook_scanned) {
        cook_scan();
    }
    k = agj_append(COOK_AGG_PAN, onT, offT, pwr, Ag, Vg);
    if (k < 0) {
        DLOGE(DC_COOK, "agg write failed (flash)");
        return ERROR;
    }
    g_agg = rec_read(AGJ_ENTRY_ADDR((uint32_t)k));
    g_agg_valid = true;
    cook_count_sync();
    return SUCCESS;
}

ErrStatus Emulated_EEPROM_Delete_Aggregate(void) {
    if (!g_cook_scanned) {
        cook_scan();
    }
    if (!g_agg_valid) {
        return SUCCESS;
    }
    if (agj_append(AGJ_PAN_TOMB, 0, 0, 0, 0.0f, 0.0f) < 0) {
        DLOGE(DC_COOK, "agg delete failed (flash)");
        return ERROR;
    }
    g_agg_valid = false;
    cook_count_sync();
    DLOG(DC_COOK, "agg deleted");
    return SUCCESS;
}

/* Kept for older callers: the aggregate of the full store. */
bool Emulated_EEPROM_Read_Last_Slot(CookSession *out) {
    return Emulated_EEPROM_Read_Aggregate(out);
}

/* Kept for older callers: an 'A' record goes to the aggregate journal, anything else is appended. */
ErrStatus Emulated_EEPROM_Overwrite_Last_Cook_Session(char pan, long onT, long offT, uint16_t pwr, float Ag, float Vg) {
    if (pan == COOK_AGG_PAN) {
        return Emulated_EEPROM_Write_Aggregate(onT, offT, pwr, Ag, Vg);
    }
    return Emulated_EEPROM_Write_Cook_Session((uint32_t)Emulated_EEPROM_Read_Cooking_Session_Num(), pan, onT, offT, pwr, Ag, Vg);
}

/* Append a session at the ring head. session_index is not used any more (kept for the callers). */
ErrStatus Emulated_EEPROM_Write_Cook_Session(uint32_t session_index,
                                             char pan,
                                             long onT,
                                             long offT,
                                             uint16_t pwr,
                                             float Ag,
                                             float Vg)
{
    uint32_t slot;
    (void)session_index;
    if (!cook_ensure_room()) {
        return ERROR;
    }
    slot = g_cook_head;
    g_cook_head = (uint16_t)COOK_NEXT(slot);
    if (rec_write(COOK_SLOT_ADDR(slot), pan, onT, offT, pwr, Ag, Vg) != SUCCESS) {
        (void)FLASH_ProgramWordData(COOK_SLOT_ADDR(slot), 0u);   /* retire the slot */
        DLOGE(DC_COOK, "slot %u write failed", (unsigned int)slot);
        return ERROR;
    }
    g_cook_live++;
    cook_count_sync();
    return SUCCESS;
}

/* Factory reset / CLI / OTA "fr": the whole store and the journal. */
ErrStatus Emulated_EEPROM_Erase_All_Cook_Sessions(void) {
    uint32_t page;
    uint32_t last_page = PAGE_OF(COOK_STORE_END - 1u);   /* never the option-byte page */

    for (page = PAGE_OF(COOK_SESSION_BASE_ADDR); page <= last_page; page += FLASH_PAGE_SIZE) {
        if (page_blank(page)) {
            continue;
        }
        if (cook_erase_page(page) != FLASH_COMPLETE) {
            g_cook_scanned = false;
            DLOGE(DC_COOK, "erase-all failed at page %x", (unsigned int)page);
            return ERROR;
        }
    }
    agj_format();
    g_cook_head = 0;
    g_cook_live = 0;
    g_agg_valid = false;
    g_cook_scanned = true;
    g_cook_full_logged = false;
    cook_count_sync();
    DLOG(DC_COOK, "erase-all done");
    return SUCCESS;
}

/* Delete "count" records starting at session index "start_index" (oldest = 0). The aggregate is the
 * newest index; raw records are marked DEAD (first word 0). No page is erased here. */
ErrStatus Emulated_EEPROM_Delete_Cook_Sessions_Range(uint32_t start_index, uint32_t count) {
    uint32_t p, n = 0, done = 0, end, total;
    ErrStatus ret = SUCCESS;

    if (!g_cook_scanned) {
        cook_scan();
    }
    total = (uint32_t)g_cook_live + (g_agg_valid ? 1u : 0u);
    if (count == 0u || start_index >= total) {
        DLOGE(DC_COOK, "delete #%u+%u refused, %u stored", (unsigned int)start_index, (unsigned int)count,
              (unsigned int)total);
        return ERROR;
    }
    end = start_index + count;
    if (end > total) {
        end = total;
    }
    if (g_agg_valid && end == total) {
        if (Emulated_EEPROM_Delete_Aggregate() != SUCCESS) {
            ret = ERROR;
        }
        end--;
    }
    for (p = 0; p < COOK_N && start_index + done < end; p++) {
        uint32_t s = (g_cook_head + p) % COOK_N;
        if (cook_slot_state(s) != COOK_SLOT_LIVE) {
            continue;
        }
        if (n >= start_index) {
            WDT_Restart();
            if (FLASH_ProgramWordData(COOK_SLOT_ADDR(s), 0u) != FLASH_COMPLETE) {
                ret = ERROR;
                break;
            }
            done++;
            g_cook_live--;
        }
        n++;
    }
    cook_count_sync();
    if (ret != SUCCESS) {
        DLOGE(DC_COOK, "delete #%u..: flash write failed after %u", (unsigned int)start_index, (unsigned int)done);
    } else {
        DLOG(DC_COOK, "deleted #%u..#%u (%u), left %u", (unsigned int)start_index,
             (unsigned int)(end - 1U), (unsigned int)done,
             (unsigned int)((uint32_t)g_cook_live + (g_agg_valid ? 1u : 0u)));
    }
    return ret;
}

void intializeCookNum(void){
	/* 1.1.4: the store and the aggregate journal are read at boot; no counter word any more. */
	cook_scan();
}

/* 1.1.4: the session counter word is retired (its page holds the aggregate journal). Kept so callers build. */
ErrStatus Emulated_EEPROM_Write_Cooking_Session_Num(int32_t cook_sess_count) {
    (void)cook_sess_count;
    return SUCCESS;
}

/* 1.1.4: number of records = LIVE raw records + the aggregate (if any). */
int32_t Emulated_EEPROM_Read_Cooking_Session_Num(void) {
    if (!g_cook_scanned) {
        cook_scan();
    }
    return (int32_t)g_cook_live + (g_agg_valid ? 1 : 0);
}

/* Former counter word; now the same as Emulated_EEPROM_Read_Cooking_Session_Num(). */
int32_t Emulated_EEPROM_Read_Cooking_Session_Num_Flash(void) {
    return Emulated_EEPROM_Read_Cooking_Session_Num();
}

/* Debug / tests: current ring head slot. */
uint32_t Emulated_EEPROM_Cook_Ring_Head(void) {
    if (!g_cook_scanned) {
        cook_scan();
    }
    return (uint32_t)g_cook_head;
}


//Write Number of Plates
ErrStatus Emulated_EEPROM_Write_Plate_Number(uint8_t num_plates) {
		//functionStatus = 35;
    FLASH_State FLASHState;

    FLASHState = FLASH_ProgramWordData(PLATE_NUMBER_ADDRESS, num_plates);
    if (FLASHState != FLASH_COMPLETE) {
        return ERROR;
    }

    return SUCCESS;
}


//Read Plate Number
uint8_t Emulated_EEPROM_Read_Plate_Number(void) {
		//functionStatus = 36;
    return rw(PLATE_NUMBER_ADDRESS);
}

//Write to EEPROM Address
ErrStatus Emulated_EEPROM_Write(u32 word_address, u32 word_data) {
		//functionStatus = 37;
    static u32 word_arr[EEPROM_Length + 1];
    u8 i = 0;
    FLASH_State FLASHState;
    u32 write_address;

    for (i = 0; i < EEPROM_Length; i++) {
        word_arr[i] = Emulated_EEPROM_Read(i);
    }
    word_arr[EEPROM_Length] = '\0';

    word_arr[word_address] = word_data;

    for (i = 0; i < EEPROM_Length; i++) {
        write_address = EEPROM_Address + (i * 4);
//				my_fprintf(HT_USART1, "Writing to address %x\n",write_address);
        FLASHState = FLASH_ProgramWordData(write_address, word_arr[i]);
        if (FLASHState != FLASH_COMPLETE)
            return ERROR;
    }

    return SUCCESS;
}

void EEPROM_Write_Cook(char pan, long onT, long offT, uint16_t pwr) {
		//functionStatus = 38;
    u32 temp_word;
		u32 base_addr = ncook*3;
	
    temp_word = (u32)pan | ((u32)(onT & 0xFFFFFF) << 8);
    Emulated_EEPROM_Write(base_addr+0, temp_word);

    temp_word = ((u32)(onT >> 24) & 0xFF) | ((u32)(offT & 0xFFFFFF) << 8);
    Emulated_EEPROM_Write(base_addr+1, temp_word);

    temp_word = ((u32)(offT >> 24) & 0xFF) | ((u32)(pwr << 8));
    Emulated_EEPROM_Write(base_addr+2, temp_word);
}

u32 Emulated_EEPROM_Read(u32 word_address) {
		//functionStatus = 39;
    u32 read_address = 0;
    read_address = EEPROM_Address + (word_address * 4);
    return rw(read_address);
}

//Write Serial ID
ErrStatus Emulated_EEPROM_Write_Serial_ID(uint32_t serial_id) {
		//functionStatus = 40;
    FLASH_State FLASHState;

    FLASHState = FLASH_ProgramWordData(SERIAL_ID_ADDRESS, serial_id);
    if (FLASHState != FLASH_COMPLETE) {
        return ERROR;
    }

    return SUCCESS;
}

uint32_t Emulated_EEPROM_Read_Serial_ID(void) {
		//functionStatus = 41;
    return rw(SERIAL_ID_ADDRESS);
}

static char key_string_buf[33];

char* Emulated_EEPROM_Read_Secret_Key(void) {
		//functionStatus = 42;
    uint8_t secret_key[16];

    for (u8 i = 0; i < 4; i++) {
        uint32_t word = rw(SECRET_KEY_ADDRESS + (i * 4));
        secret_key[i * 4]     = (word >> 0) & 0xFF;
        secret_key[i * 4 + 1] = (word >> 8) & 0xFF;
        secret_key[i * 4 + 2] = (word >> 16) & 0xFF;
        secret_key[i * 4 + 3] = (word >> 24) & 0xFF;
    }
    for (u8 i = 0; i < 16; i++) {
        snprintf(&key_string_buf[i * 2], 33 - (i * 2), "%02x", secret_key[i]);
    }
    key_string_buf[32] = '\0';
    return key_string_buf;
}

static ErrStatus write_runtime_params(void);
ErrStatus Emulated_EEPROM_Write_RuntimeParams(void) {
    ErrStatus r = write_runtime_params();
    if (r == SUCCESS) {
        DLOG(DC_SYS, "params saved");
    } else {
        DLOGE(DC_SYS, "params save failed (flash)");
    }
    return r;
}

static ErrStatus write_runtime_params(void) {
    FLASH_State FLASHState;
    uint32_t i;
    uint32_t *pParams;
    uint32_t word_data;
    
   pParams = (uint32_t *)&g_params;
    bool needs_erase = false;
   for (i = 0; i < (RUNTIME_PARAMS_SIZE / 4); i++) {
        uint32_t current_word = rw(RUNTIME_PARAMS_ADDRESS + (i * 4));
        if (current_word != pParams[i] && current_word != 0xFFFFFFFF) {
            needs_erase = true;
            break;
        }
    }
   if (needs_erase) {
        uint32_t page_address = (RUNTIME_PARAMS_ADDRESS / FLASH_PAGE_SIZE) * FLASH_PAGE_SIZE;
        uint32_t page_buffer[FLASH_PAGE_SIZE / 4];
        uint32_t *pFlashData;
        uint32_t offset_in_page;
        
        pFlashData = (uint32_t *)page_address;
        for (i = 0; i < (FLASH_PAGE_SIZE / 4); i++) {
            page_buffer[i] = pFlashData[i];
        }
       offset_in_page = (RUNTIME_PARAMS_ADDRESS - page_address) / 4;
        for (i = 0; i < (RUNTIME_PARAMS_SIZE / 4); i++) {
            page_buffer[offset_in_page + i] = pParams[i];
        }
        
        FLASHState = FLASH_ErasePage(page_address);
        if (FLASHState != FLASH_COMPLETE) {
            return ERROR;
        }
        
         for (i = 0; i < (FLASH_PAGE_SIZE / 4); i++) {
            FLASHState = FLASH_ProgramWordData(page_address + (i * 4), page_buffer[i]);
            if (FLASHState != FLASH_COMPLETE) {
                return ERROR;
            }
        }
    } else {
        for (i = 0; i < (RUNTIME_PARAMS_SIZE / 4); i++) {
            word_data = pParams[i];
            uint32_t current_word = rw(RUNTIME_PARAMS_ADDRESS + (i * 4));
            if (current_word != word_data) {
                FLASHState = FLASH_ProgramWordData(RUNTIME_PARAMS_ADDRESS + (i * 4), word_data);
                if (FLASHState != FLASH_COMPLETE) {
                    return ERROR;
                }
            }
        }
    }
    
    return SUCCESS;
}

ErrStatus Emulated_EEPROM_Read_RuntimeParams(void) {
    uint32_t i;
    uint32_t *pParams;
    uint32_t word_data;
    pParams = (uint32_t *)&g_params;
    
    for (i = 0; i < (RUNTIME_PARAMS_SIZE / 4); i++) {
        word_data = rw(RUNTIME_PARAMS_ADDRESS + (i * 4));
        
        if (word_data == 0xFFFFFFFF) {
            continue;
        }
        pParams[i] = word_data;
    }
    /* 1.1.4: a keepAlive above 1200 stored by an older firmware is what the connection used anyway;
     * report and use 1200 (pu now accepts 10..1200). */
    if (g_params.keep_alive_s > 1200) {
        g_params.keep_alive_s = 1200;
    }
    
    return SUCCESS;
}
