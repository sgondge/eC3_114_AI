#include "EEPROM.h"
#include <string.h>
#include <stdlib.h>
#include "cli.h"
#include "dbg_log.h"
#include "utils.h"
#include "ht32f5xxxx_wdt.h"

int32_t Emulated_EEPROM_Read_Cooking_Session_Num_Flash(void);

/* =====================================================================================================
 * Cooking-session store (1.1.4)
 *
 * Same flash area and same 20-byte record as before, starting at COOK_SESSION_BASE_ADDR.
 * What changed is how records are removed, so that a power cut can no longer destroy stored sessions:
 *
 *   - Each slot is FREE (all five words erased), LIVE (pan 'L', 'R' or COOK_AGG_PAN) or DEAD (anything
 *     else). A record is deleted by programming its first word to 0: flash can clear bits without an
 *     erase, so no page holding other sessions is erased to delete one.
 *   - A page is erased only when no LIVE record uses it. Losing power during that erase loses nothing.
 *   - New records go to the first FREE slot after everything that is in use.
 *   - The number of sessions is counted from the store at boot. The counter word in flash is still
 *     written, but nothing depends on it any more.
 *
 * Callers keep using "session index" = position among the LIVE records, oldest = 0.
 * The only operation that still rewrites a page holding live data is the store-full aggregate
 * (Emulated_EEPROM_Overwrite_Last_Cook_Session), which has to change the last slot in place.
 * ===================================================================================================== */
#define COOK_SLOT_FREE 0u
#define COOK_SLOT_LIVE 1u
#define COOK_SLOT_DEAD 2u
#define COOK_SLOT_ADDR(i) (COOK_SESSION_BASE_ADDR + ((uint32_t)(i) * COOK_SESSION_SIZE))

static uint16_t g_cook_used = 0;   /* slots in use from index 0: LIVE or DEAD */
static uint16_t g_cook_live = 0;   /* LIVE records */
static bool g_cook_scanned = false;

static uint8_t cook_slot_state(uint32_t slot) {
    uint32_t addr = COOK_SLOT_ADDR(slot);
    uint32_t w0 = rw(addr);
    uint8_t pan = (uint8_t)(w0 & 0xFFu);
    if (w0 == 0xFFFFFFFFu) {
        /* FREE only if the whole slot is erased; a half-written slot must never be written again */
        if (rw(addr + 4u) == 0xFFFFFFFFu && rw(addr + 8u) == 0xFFFFFFFFu &&
            rw(addr + 12u) == 0xFFFFFFFFu && rw(addr + 16u) == 0xFFFFFFFFu) {
            return COOK_SLOT_FREE;
        }
        return COOK_SLOT_DEAD;
    }
    return (pan == 'L' || pan == 'R' || pan == COOK_AGG_PAN) ? COOK_SLOT_LIVE : COOK_SLOT_DEAD;
}

static void cook_scan(void) {
    uint32_t i;
    uint16_t used = 0, live = 0;
    for (i = COOK_SESSION_MAX_COUNT; i > 0u; i--) {
        if (cook_slot_state(i - 1u) != COOK_SLOT_FREE) {
            used = (uint16_t)i;
            break;
        }
    }
    for (i = 0; i < used; i++) {
        if (cook_slot_state(i) == COOK_SLOT_LIVE) {
            live++;
        }
    }
    g_cook_used = used;
    g_cook_live = live;
    g_cook_scanned = true;
}

/* slot number of the n-th LIVE record, or -1 */
static int32_t cook_slot_of(uint32_t session_index) {
    uint32_t i, n = 0;
    if (!g_cook_scanned) {
        cook_scan();
    }
    for (i = 0; i < g_cook_used; i++) {
        if (cook_slot_state(i) == COOK_SLOT_LIVE) {
            if (n == session_index) {
                return (int32_t)i;
            }
            n++;
        }
    }
    return -1;
}

static CookSession cook_read_slot(uint32_t slot) {
    CookSession session;
    uint32_t session_addr = COOK_SLOT_ADDR(slot);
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

/* Words 1..4 first, the word with the pan last: a slot only becomes LIVE once it is complete. */
static ErrStatus cook_write_slot(uint32_t slot, char pan, long onT, long offT, uint16_t pwr, float Ag, float Vg) {
    uint32_t session_addr = COOK_SLOT_ADDR(slot);
    uint32_t w;

    if ((session_addr + COOK_SESSION_SIZE - 1u) > COOK_SESSION_MAX_ADDR) {
        return ERROR;
    }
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

/* Erase every page above the newest LIVE record. Those pages hold only DEAD or FREE slots. */
static void cook_reclaim(void) {
    uint32_t i, keep_end = COOK_SESSION_BASE_ADDR, used_end, page, first_page;
    uint32_t primask;

    cook_scan();
    if (g_cook_used == 0u) {
        return;
    }
    for (i = g_cook_used; i > 0u; i--) {
        if (cook_slot_state(i - 1u) == COOK_SLOT_LIVE) {
            keep_end = COOK_SLOT_ADDR(i);          /* first byte after the newest live record */
            break;
        }
    }
    used_end = COOK_SLOT_ADDR(g_cook_used);
    first_page = (keep_end + FLASH_PAGE_SIZE - 1u) & ~(FLASH_PAGE_SIZE - 1u);
    if (used_end <= first_page) {
        return;                                     /* nothing in use above the page that must stay */
    }
    page = (used_end - 1u) & ~(FLASH_PAGE_SIZE - 1u);
    if (page >= LIBCFG_FLASH_SIZE) {
        page = LIBCFG_FLASH_SIZE - FLASH_PAGE_SIZE; /* never the option-byte page */
    }
    for (;;) {                                      /* top down, so a cut leaves a tidy store */
        primask = __get_PRIMASK();
        __disable_irq();
        WDT_Restart();
        (void)FLASH_ErasePage(page);
        __set_PRIMASK(primask);
        if (page <= first_page) {
            break;
        }
        page -= FLASH_PAGE_SIZE;
    }
    cook_scan();
}

CookSession Emulated_EEPROM_Read_Cook_Session(uint32_t session_index)
{
    int32_t slot = cook_slot_of(session_index);
    if (slot < 0) {
        CookSession none;
        memset(&none, 0, sizeof(none));
        return none;
    }
    return cook_read_slot((uint32_t)slot);
}

/* 1.1.4: true when no FREE slot is left. The caller then folds into the store-full aggregate. */
bool Emulated_EEPROM_Cook_Store_Full(void) {
    if (!g_cook_scanned) {
        cook_scan();
    }
    return (bool)(g_cook_used >= COOK_SESSION_MAX_COUNT);
}

/* 1.1.4: the last physical slot, used for the store-full aggregate. Returns true if it holds a record. */
bool Emulated_EEPROM_Read_Last_Slot(CookSession *out) {
    if (cook_slot_state(COOK_SESSION_MAX_COUNT - 1u) != COOK_SLOT_LIVE) {
        return FALSE;
    }
    *out = cook_read_slot(COOK_SESSION_MAX_COUNT - 1u);
    return TRUE;
}

/* Append a session. session_index must be the current count (as every caller passes). */
ErrStatus Emulated_EEPROM_Write_Cook_Session(uint32_t session_index,
                                             char pan,
                                             long onT,
                                             long offT,
                                             uint16_t pwr,
                                             float Ag,
                                             float Vg)
{
    if (!g_cook_scanned) {
        cook_scan();
    }
    if (session_index != g_cook_live) {
        return ERROR;
    }
    while (g_cook_used < COOK_SESSION_MAX_COUNT) {
        uint32_t slot = g_cook_used;
        if (cook_slot_state(slot) == COOK_SLOT_FREE) {
            if (cook_write_slot(slot, pan, onT, offT, pwr, Ag, Vg) != SUCCESS) {
                return ERROR;
            }
            g_cook_used++;
            g_cook_live++;
            return SUCCESS;
        }
        /* half-written slot left by a power cut: retire it and take the next one */
        (void)FLASH_ProgramWordData(COOK_SLOT_ADDR(slot), 0u);
        g_cook_used++;
    }
    return ERROR;
}


/* Replace the content of the last physical slot (store-full aggregate). This is the one place that
 * erases a page holding live records: the page is rewritten from RAM straight after the erase. */
ErrStatus Emulated_EEPROM_Overwrite_Last_Cook_Session(char pan, long onT, long offT, uint16_t pwr, float Ag, float Vg) {
    uint32_t last_index = COOK_SESSION_MAX_COUNT - 1;
    uint32_t last_addr = COOK_SLOT_ADDR(last_index);
    uint32_t page_start = (last_addr / FLASH_PAGE_SIZE) * FLASH_PAGE_SIZE;
    uint32_t page_buf[FLASH_PAGE_SIZE / 4];
    uint32_t i;
    uint32_t primask;
    FLASH_State FLASHState;
    ErrStatus ret;

    if ((last_addr + COOK_SESSION_SIZE) > (page_start + FLASH_PAGE_SIZE) || page_start >= LIBCFG_FLASH_SIZE) {
        return ERROR;      /* the last slot must lie inside one page below the option-byte page */
    }

    // Read entire page into RAM
    for (i = 0; i < (FLASH_PAGE_SIZE / 4); i++) {
        page_buf[i] = rw(page_start + (i * 4));
    }

    // Clear the last session's 5 words in the buffer (set to 0xFF = erased)
    uint32_t offset_in_page = (last_addr - page_start) / 4;
    for (i = 0; i < 5; i++) {
        page_buf[offset_in_page + i] = 0xFFFFFFFF;
    }

    primask = __get_PRIMASK();
    __disable_irq();
    WDT_Restart();
    // Erase the page
    FLASHState = FLASH_ErasePage(page_start);
    if (FLASHState != FLASH_COMPLETE) { __set_PRIMASK(primask); return ERROR; }

    // Restore the page (all words except the last session slot)
    for (i = 0; i < (FLASH_PAGE_SIZE / 4); i++) {
        if (page_buf[i] != 0xFFFFFFFF) {
            FLASHState = FLASH_ProgramWordData(page_start + (i * 4), page_buf[i]);
            if (FLASHState != FLASH_COMPLETE) { __set_PRIMASK(primask); return ERROR; }
        }
    }

    // Write the new session at the last slot
    ret = cook_write_slot(last_index, pan, onT, offT, pwr, Ag, Vg);
    __set_PRIMASK(primask);
    cook_scan();
    if (ret != SUCCESS) {
        DLOGE(DC_COOK, "last slot write failed");
    }
    return ret;
}

ErrStatus Emulated_EEPROM_Erase_All_Cook_Sessions(void) {
    FLASH_State FLASHState;
    uint32_t page;
    uint32_t primask;
    uint32_t first_page = (COOK_SESSION_BASE_ADDR / FLASH_PAGE_SIZE) * FLASH_PAGE_SIZE;
    /* Last physical page (LIBCFG_FLASH_SIZE, 0x0001FC00 on HT32F54253) is the
       option-byte page, aliased at 0x1FF00000. Meta at 0x0001FF04 shares it.
       Page-erasing it with option-byte protection enabled hard-faults. */
    uint32_t opt_page = LIBCFG_FLASH_SIZE;
    uint32_t cook_end = COOK_SESSION_MAX_ADDR;
    uint32_t last_page;

#if (COOK_SESSION_MAX_ADDR >= LIBCFG_FLASH_SIZE)  /* only if the cook region is ever grown into the option-byte page */
    cook_end = opt_page - 1u;
#endif
    (void)opt_page;
    last_page = (cook_end / FLASH_PAGE_SIZE) * FLASH_PAGE_SIZE;

    primask = __get_PRIMASK();
    __disable_irq();

    for (page = first_page; page <= last_page; page += FLASH_PAGE_SIZE) {
        WDT_Restart();
        FLASHState = FLASH_ErasePage(page);
        if (FLASHState != FLASH_COMPLETE) {
            __set_PRIMASK(primask);
            cook_scan();
            DLOGE(DC_COOK, "erase-all failed at page %x", (unsigned int)page);
            return ERROR;
        }
    }

    __set_PRIMASK(primask);
    cook_scan();
    DLOG(DC_COOK, "erase-all done");
    return Emulated_EEPROM_Write_Cooking_Session_Num(0);
}

/* Delete "count" sessions starting at session index "start_index" (oldest = 0).
 * 1.1.4: each one is marked deleted by programming its first word to 0. No page with other sessions
 * is erased. Pages left without any live record are erased afterwards. */
ErrStatus Emulated_EEPROM_Delete_Cook_Sessions_Range(uint32_t start_index, uint32_t count) {
    uint32_t i, n = 0, done = 0;
    ErrStatus ret = SUCCESS;

    if (!g_cook_scanned) {
        cook_scan();
    }
    if (count == 0u || start_index >= g_cook_live) {
        DLOGE(DC_COOK, "delete #%u+%u refused, %u stored", (unsigned int)start_index, (unsigned int)count,
              (unsigned int)g_cook_live);
        return ERROR;
    }
    for (i = 0; i < g_cook_used && done < count; i++) {
        if (cook_slot_state(i) != COOK_SLOT_LIVE) {
            continue;
        }
        if (n >= start_index) {
            WDT_Restart();
            if (FLASH_ProgramWordData(COOK_SLOT_ADDR(i), 0u) != FLASH_COMPLETE) {
                ret = ERROR;
                break;
            }
            done++;
        }
        n++;
    }
    cook_reclaim();
    (void)Emulated_EEPROM_Write_Cooking_Session_Num((int32_t)g_cook_live);
    if (ret != SUCCESS) {
        DLOGE(DC_COOK, "delete #%u..: flash write failed after %u", (unsigned int)start_index, (unsigned int)done);
    } else {
        DLOG(DC_COOK, "deleted #%u..#%u (%u), left %u", (unsigned int)start_index,
             (unsigned int)(start_index + done - 1U), (unsigned int)done, (unsigned int)g_cook_live);
    }
    return ret;
}


void intializeCookNum(void){
	/* 1.1.4: count the sessions from the store itself. The counter word is rewritten by erasing its
	 * page, so a power cut could leave it erased (it then read as -1, became 0 and orphaned every
	 * stored session) or stale. Stores filled by 1.1.3.1 or older are read as they are; slots that
	 * lay inside the option-byte page (above the new limit) are ignored. */
	cook_scan();
	if (Emulated_EEPROM_Read_Cooking_Session_Num_Flash() != (int32_t)g_cook_live)
		Emulated_EEPROM_Write_Cooking_Session_Num((int32_t)g_cook_live);
}
//write cooking sessions num
ErrStatus Emulated_EEPROM_Write_Cooking_Session_Num(int32_t cook_sess_count) {
    int32_t current_value = rw(NUMBER_COOKING_SESSIONS_ADDRESS);   /* cache only since 1.1.4 */

    if (current_value == cook_sess_count) {
        return SUCCESS;
    }

    FLASH_State FLASHState;
    uint32_t page_address = (NUMBER_COOKING_SESSIONS_ADDRESS / FLASH_PAGE_SIZE) * FLASH_PAGE_SIZE;
    uint32_t offset_in_page = (NUMBER_COOKING_SESSIONS_ADDRESS - page_address) / 4;
    uint32_t i;

    // Check if we can skip the erase (flash can only clear bits 1->0).
    // If current is erased (0xFFFFFFFF) we just program directly.
    if ((uint32_t)current_value == 0xFFFFFFFF) {
        FLASHState = FLASH_ProgramWordData(NUMBER_COOKING_SESSIONS_ADDRESS, (uint32_t)cook_sess_count);
        return (FLASHState == FLASH_COMPLETE) ? SUCCESS : ERROR;
    }

    // Read-modify-write: preserve the entire page
    uint32_t page_buffer[FLASH_PAGE_SIZE / 4];
    for (i = 0; i < (FLASH_PAGE_SIZE / 4); i++) {
        page_buffer[i] = rw(page_address + (i * 4));
    }

    page_buffer[offset_in_page] = (uint32_t)cook_sess_count;

    FLASHState = FLASH_ErasePage(page_address);
    if (FLASHState != FLASH_COMPLETE) {
        return ERROR;
    }

    for (i = 0; i < (FLASH_PAGE_SIZE / 4); i++) {
        if (page_buffer[i] != 0xFFFFFFFF) {
            FLASHState = FLASH_ProgramWordData(page_address + (i * 4), page_buffer[i]);
            if (FLASHState != FLASH_COMPLETE) {
                return ERROR;
            }
        }
    }

    return SUCCESS;
}

//read cooking sessions num
/* 1.1.4: the number of LIVE records in the store (see the notes above cook_scan). */
int32_t Emulated_EEPROM_Read_Cooking_Session_Num(void) {
		//functionStatus = 34;
    if (!g_cook_scanned) {
        cook_scan();
    }
    return (int32_t)g_cook_live;
}

/* The counter word in flash. Kept up to date for tools and older firmware; not used for decisions. */
int32_t Emulated_EEPROM_Read_Cooking_Session_Num_Flash(void) {
    return rw(NUMBER_COOKING_SESSIONS_ADDRESS);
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
    u32 write_address = 0;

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
    uint32_t first_word = rw(RUNTIME_PARAMS_ADDRESS);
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
    
    return SUCCESS;
}
