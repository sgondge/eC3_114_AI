#include "ht32f5xxxx_flash.h"
#include "Payload.h"
#include "Utils.h"

#define EEPROM_Address 0x0000FF90 
#define EEPROM_Length 4

//#define SERIAL_ID_ADDRESS 0x000017F0
//#define SECRET_KEY_ADDRESS 0x000017F4
#define SERIAL_ID_ADDRESS 0x00002C00
#define SECRET_KEY_ADDRESS 0x00002C04

#define NUMBER_COOKING_SESSIONS_ADDRESS 	0x00018C00
/* 1.1.4 (D-16): the session counter word is retired. Its page holds the aggregate journal: a magic word,
 * then 51 append-only 20-byte entries ('A' aggregate snapshot, 'T' no aggregate, 'E' erase-ahead in progress). */
#define AGJ_ADDR    NUMBER_COOKING_SESSIONS_ADDRESS
#define AGJ_MAGIC   0x314A4741u   /* "AGJ1" */
#define AGJ_ENTRIES 51u
#define COOK_SESSION_BASE_ADDR 0x00019000
/* 1.1.4: the store ends at the last byte before the option-byte page (0x0001FC00). It was 0x0001FF00,
 * which put the last 38 slots inside that page, where they could be written but never erased.
 * COOK_SESSION_BASE_ADDR is unchanged. COOK_SESSION_MAX_COUNT becomes 1382 (was 1420). */
#define COOK_SESSION_MAX_ADDR 0x0001FBFF
/* 1.1.4: when the store is full every further session is folded into one aggregate record instead of
 * overwriting anything. Since D-16 it is kept in the aggregate journal (AGJ_ADDR), not in a store slot, and
 * the index API presents it as the newest record. Marked by this pan value; fields: onT = total seconds,
 * offT = session count, pwr = average power in watts, Ag = sum of configured energy (Wh),
 * Vg = sum of measured energy (Wh). */
#define COOK_AGG_PAN 'A'
#define COOK_SESSION_SIZE      20
#define COOK_SESSION_MAX_COUNT ((COOK_SESSION_MAX_ADDR - COOK_SESSION_BASE_ADDR + 1 - COOK_SESSION_SIZE) / COOK_SESSION_SIZE + 1)

#define META_INFO_START_ADDRESS   0x0001FF04
#define PLATE_NUMBER_ADDRESS      (META_INFO_START_ADDRESS)

#define RUNTIME_PARAMS_ADDRESS    0x00002C20
/* 1.1.4: "fw" reboot marker. Last word of the application area: linker.lin keeps the image 4 bytes short of
 * it, and the bootloader erases it with the application. Written just before the reboot into the bootloader;
 * still set at the next boot = the bootloader never erased the application, the update was not applied. */
#define FW_PENDING_ADDRESS        0x00018BFC
#define FW_PENDING_MAGIC          0x50465745u    /* "EWFP" */
#define RUNTIME_PARAMS_SIZE       ((uint32_t)sizeof(RuntimeParams))

#if (RUNTIME_PARAMS_ADDRESS < (SECRET_KEY_ADDRESS + 16))
#error "RUNTIME_PARAMS_ADDRESS overlaps with Secret Key!"
#endif
#if (RUNTIME_PARAMS_ADDRESS < (SERIAL_ID_ADDRESS + 4))
#error "RUNTIME_PARAMS_ADDRESS overlaps with Serial ID!"
#endif


// Function to write cooking session to EEPROM at a fixed location
typedef struct {
    char pan;
    long onT;      
    long offT;    
    uint16_t pwr;   
    float PwrC;
		float Ag;
		float Vg;
} CookSession;

ErrStatus Emulated_EEPROM_Write(u32 write_address, u32 word_data);
u32 Emulated_EEPROM_Read(u32 word_address);
void EEPROM_Write_Cook(char pan, long onT, long offT, uint16_t pwr);

//Serial ID and Secret Key
ErrStatus Emulated_EEPROM_Write_Serial_ID(u32 serial_id);
u32 Emulated_EEPROM_Read_Serial_ID(void);
char* Emulated_EEPROM_Read_Secret_Key(void);

//Plate Version
uint8_t Emulated_EEPROM_Read_Plate_Number(void);
ErrStatus Emulated_EEPROM_Write_Plate_Number(uint8_t num_plates);

ErrStatus Emulated_EEPROM_Write_Cook_Session(uint32_t session_index, char pan, long onT, long offT, uint16_t pwr, float Ag, float Vg);
ErrStatus Emulated_EEPROM_Overwrite_Last_Cook_Session(char pan, long onT, long offT, uint16_t pwr, float Ag, float Vg);
CookSession Emulated_EEPROM_Read_Cook_Session(uint32_t session_index);

ErrStatus Emulated_EEPROM_Write_Cooking_Session_Num(int32_t cook_sess_count);
int32_t Emulated_EEPROM_Read_Cooking_Session_Num(void);
/* 1.1.4: the same count as a variable for the debugger watch window (Keil: add g_cook_blocks_stored to a Watch
 * window, View > Periodic Window Update on). Read-only outside EEPROM.c. */
extern volatile uint16_t g_cook_blocks_stored;

void intializeCookNum(void);
bool Emulated_EEPROM_Cook_Store_Full(void);
bool Emulated_EEPROM_Read_Last_Slot(CookSession *out);
bool Emulated_EEPROM_Read_Aggregate(CookSession *out);
ErrStatus Emulated_EEPROM_Write_Aggregate(long onT, long offT, uint16_t pwr, float Ag, float Vg);
ErrStatus Emulated_EEPROM_Delete_Aggregate(void);
uint32_t Emulated_EEPROM_Cook_Ring_Head(void);
int32_t Emulated_EEPROM_Read_Cooking_Session_Num_Flash(void);
ErrStatus Emulated_EEPROM_Erase_All_Cook_Sessions(void);
ErrStatus Emulated_EEPROM_Delete_Cook_Sessions_Range(uint32_t start_index, uint32_t count);

ErrStatus Emulated_EEPROM_Write_RuntimeParams(void);
ErrStatus Emulated_EEPROM_Read_RuntimeParams(void);


int32_t Emulated_EEPROM_Get_Effective_Session_Count(void);

