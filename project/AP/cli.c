#include "ht32.h"
#include "GPIO.h"
#include "BFTM0.h"
#include "UART0.h"
#include "USART1.h"
#include "LEDC.h"
#include "I2C0.h"
#include "I2C1.h"
#include <gsm.h>
//#include "PBCI.h"
#include <string.h>
#include "ht32_touchkey.h"
#include "eCooker.h"
#include "EEPROM.h"
#include "Payload.h"
#include "Utils.h"
#include "RTC.h"
#include "dbg_log.h"
#include "FSM.h"

// Define maximum number of arguments
#define MAX_ARGS 12
#define MAX_ARG_LENGTH 20

//void TK_Configure(void);
// Function prototypes
void my_fprintf(HT_USART_TypeDef *thisUsart, const char *format, ...);
void my_fputs(const char *str, HT_USART_TypeDef *usart);


//uint32_t getAllKeys (void);

int my_getchar (HT_USART_TypeDef *usart);
int (*cliAbortableFunctionPtr)(uint8_t step, uint32_t cafTicks) = NULL; // this is pointer to function that can be aborted with Ctrl-C
//static int cafArg0 = 0; // these are the args passed to the backgraound functions

//static bool rtcDisplayEnable = false;


static uint8_t cli_has_run = 0;
static char input[40];
static u8 index = 0;
static u8 cafStep;
static u8 cafTicks=0;
bool isGSMbridge = false;
bool g_debug_mode = false;

static void debugGsmTap(const char *text, u8 dir) {
	dlog_gsm(text, dir);
}

static const char *stateName(int s) {
	static const char *const n[] = {"ONOFF", "IDLE", "COOKING", "ERROR", "FACTORY", "LOCK", "SYNC",
	                                "TIMER", "COUNTDOWN"};
	return (s >= 0 && s < (int)(sizeof(n) / sizeof(n[0]))) ? n[s] : "?";
}

const char *connStateName(int c) {
	static const char *const n[] = {"DISCONNECTED", "NETWORK_INIT", "NETWORK_READY", "CONNECTING",
	                                "CONNECTED", "DISCONNECTING"};
	return (c >= 0 && c < (int)(sizeof(n) / sizeof(n[0]))) ? n[c] : "?";
}

const char *fsmStateName(int s) {
	return stateName(s);
}

/* 1.1.4 debug mode (REQ-17): RAM only, off after every MCU reset. CLI "dbg -1" / "dbg -0". */
void debugModeSet(bool enable) {
	if (enable && !g_debug_mode) {
		g_debug_mode = TRUE;
		gsm_dbg_hook = debugGsmTap;
		DLOG(DC_SYS, "debug on, fw %s, sn %u, state %s, conn %s, stored %d",
		     globalPayload.devID.FW ? globalPayload.devID.FW : "",
		     (unsigned int)Emulated_EEPROM_Read_Serial_ID(), stateName((int)currentState),
		     connStateName((int)currentConnState), (int)Emulated_EEPROM_Read_Cooking_Session_Num());
		DLOG(DC_SYS, "params ka=%d pm=%s cs=%s ncb=%d qos=%d mpi=%d",
		     g_params.keep_alive_s, (g_params.payload_mode == PAYLOAD_ESSENTIAL) ? "essential" : "all",
		     (g_params.conn_strategy == CONN_ALWAYS_ON) ? "always_on" :
		     (g_params.conn_strategy == CONN_ONCE) ? "once" : "on_demand",
		     g_params.num_cooking_blocks, g_params.mqtt_qos, g_params.meta_payload_interval_s);
	} else if (!enable && g_debug_mode) {
		DLOG(DC_SYS, "debug off");
		g_debug_mode = FALSE;
		gsm_dbg_hook = 0;
	}
}


int my_getchar (HT_USART_TypeDef *usart){
		//functionStatus = 90;
		int c; // really only need this for debug but optimiser means it probably wont make any difference

	if (usart == HT_USART1) {	
		c = USART1_getchar();
		if (c == EOF) {
			return -1;
		}
		c &=0xFF;
		return c;
	}
	else if (usart == HT_UART0) {	
		c = UART0_getchar();
		if (c == EOF) {
			return -1;
		}
		c &=0xFF;
		return c;
	}
	
	return -1;
}


void my_putchar (HT_USART_TypeDef *usart, unsigned char c){
	int bufAvailable;
	if (usart == HT_USART1) {
		//check there is room is the tx fifo
		int guard = 10000; // bounded wait to prevent blocking forever
		while (1) {
			bufAvailable=USART1_getBufferSpace();
			if (bufAvailable > 0) break;
			if (--guard <= 0) {
				break;
			}
		}
		USART1_tx_data(&c, 1);
	}
	else 	if (usart == HT_UART0) {
		//check there is room is the tx fifo
		int guard = 10000; // bounded wait to prevent blocking forever
		while (1) {
			bufAvailable=UART0_getBufferSpace();
			if (bufAvailable > 0) break;
			if (--guard <= 0) {
				break;
			}
		}
		UART0_tx_data(&c, 1);
	}
}	

// Function to execute the command

void my_fputs(const char *str, HT_USART_TypeDef *usart) {
		//functionStatus = 98;
    while (*str != '\0') {
        my_putchar(usart, *str);
        str++;
    }
}

// Basic implementation of printf
void my_fprintf(HT_USART_TypeDef *thisUsart, const char *format, ...) {
		//functionStatus = 99;
    va_list args;
    va_start(args, format);

    while (*format != '\0') {
        if (*format == '%') {
            format++;
            if (*format == 's') {
                char *s = va_arg(args, char *);
                while (*s != '\0') {
                    my_putchar(thisUsart, *s);
                    s++;
                }
								
            }
            else if (*format == 'c') {
                int c = va_arg(args, int);
                    my_putchar(thisUsart, c);
								
            }	else if (*format == 'd' || *format == 'u') {
                /* 1.1.4: %u added (meta -s printed nothing: the serial is printed with %u) and
                 * negative %d printed correctly. */
                unsigned int v = va_arg(args, unsigned int);
                char num_buffer[12];
                int i = 11;
                bool neg = (bool)(*format == 'd' && (int)v < 0);
                num_buffer[11] = '\0';
                if (neg) {
                    v = 0U - v;
                }
                do {
                    num_buffer[--i] = (char)('0' + (v % 10U));
                    v /= 10U;
                } while (v != 0U);
                if (neg) {
                    num_buffer[--i] = '-';
                }
                my_fputs(&num_buffer[i], thisUsart);
            } else if (*format == 'x') {
                int num_digits = 8;
                int d = va_arg(args, int);
                char num_buffer[MAX_ARG_LENGTH];
                for (int i = num_digits - 1; i >= 0; i--) {
                    num_buffer[i] = '0' + (d & 0x0F);
										if (num_buffer[i] > '9') num_buffer[i]+=7;
                    d >>=4;
                }
                num_buffer[num_digits] = '\0';
                my_fputs(num_buffer, thisUsart);
						 } else if (*format == 'h') {
                int num_digits = 2;
                int d = va_arg(args, int);
                char num_buffer[MAX_ARG_LENGTH];
                for (int i = num_digits - 1; i >= 0; i--) {
                    num_buffer[i] = '0' + (d & 0x0F);
										if (num_buffer[i] > '9') num_buffer[i]+=7;
                    d >>=4;
                }
                num_buffer[num_digits] = '\0';
                my_fputs(num_buffer, thisUsart);
							}


        } else {
            my_putchar(thisUsart, *format);
        }
        format++;
    }

    va_end(args);
}

// Called perodically
struct lastCommand_struc {
    void (*function)(HT_USART_TypeDef *thisUsart, int commandIndex, int num_args, char *args[]);
		int commandIndex;
		int num_args;
		char** args;
} lastCommand = {0};


//int cli(HT_USART_TypeDef *thisUsart) {// called from ain every 10mS
//  int c;
//	int l;
//	int commandIndex = -1;
//	command_t *command = NULL;
//	char* p;
//	char* q;

//		if (isGSMbridge) { // check for any data from the GSM UART and display it
//			int gsmChar = UART0_getchar();
//			if (gsmChar != -1) {
//					my_putchar(thisUsart, (uint8_t) (gsmChar & 0xFF));
//			}
//		}
//    if (!cli_has_run) {
////DEBUG TEMP			my_fprintf(thisUsart, "> %c", 'C');
//			cli_has_run = 1;
//			my_fprintf(thisUsart, "CLI v6\n>");
//		}
//		if (cliAbortableFunctionPtr) {
//			 l = (*cliAbortableFunctionPtr) (cafStep, cafTicks++);
//			if (l<0) {
//				if (l == -1) {
//						my_fprintf(thisUsart, "\nBackground command completed successfuly\n");
//				}
//				else {
//					my_fprintf(thisUsart, "\nBackground failed: error code %d\n", l);
//				}
//				cliAbortableFunctionPtr = NULL;
//			}
//			 writeSevenSegInt((uint16_t) cafTicks);
//		}

//// just for the RTC test ------------------------------------------------------------		
//		if (rtcDisplayEnable) { 
//			uint32_t tempRTCcount;
//			uint16_t hhmm;
//			tempRTCcount = RTC_GetCounter();
//			hhmm = tempRTCcount/(1024); // convert temp count 32.25ms into minutes;		
//			writeSevenSegInt ((((hhmm/60)%24)*100) + (hhmm%60));
//				if (((tempRTCcount % 1024) >512)) {
//					writeSevenSegDP (1, true);
//				}
//				else {
//					writeSevenSegDP (1, false);
//				}
//		}
//// end RTC test ----------------------------------------------------------------------------
//     if ((c = my_getchar(thisUsart)) != EOF) {
////DEBUG TEMP			 my_fprintf(thisUsart,"=%c %d", c,c);
//			 if (c == 0x03) { //CTRL-C entered
//				 if (isGSMbridge) isGSMbridge = false;
//				 if (cliAbortableFunctionPtr) { //if we are executing an abortable function
//					 cliAbortableFunctionPtr = NULL;
//					 my_fprintf(thisUsart, "!!ABORTED!!\n");
//				 }
//			 }
//			 
//			 // THIS CODE EFFECTIVELY HIJACKS the CLI Usart and forms a back-to-back bridge to the GSM UART
//			 // Only CTL-C (ABOVE) breaks out of this
//				if (isGSMbridge) {
//					 uint8_t ch = (uint8_t) (c&0xFF);
//					 //UART0_tx_data(&ch, 1);
//						UART0_SEND_DATA(&ch,sizeof(ch));
//					return 0;
//				}
//			 // ===========================================================================================
//			 if (c == 0x12) {//ctrl r
//				 if (lastCommand.function) {
//					 lastCommand.function(thisUsart, lastCommand.commandIndex, lastCommand.num_args,lastCommand.args);
//					 my_fprintf(thisUsart, "\n>");
//					 return 0;
//				 }
//			 }
//			 if (index == 0) {
//				 	memset (input, 0, sizeof(input));
//			 }

//       if ((c == '\n') ||  (c=='\r')) { //input string conatins the whole command line
//					  my_putchar(thisUsart,'\n');
//            input[index] = '\0'; // Null-terminate the input string
//						if (index) {
//							// Tokenise input, options start with - (short name) or -- (long name). The name may be followed by white space and a =
//							num_args = 0;
//							p = skipWhitespace(input); // skip ay leading whitspace before command name
//							q = p; //save start of command name
//							if (*p) {// check this not an empty line
//								while ((*p) && (*p != ' ')) p++;
//								*p = '\0';
//								// Find the command in the command table
//								for (int i = 0; i < sizeof(command_table) / sizeof(command_table[0]); i++) {
//										if (strcmp(q, command_table[i].name) == 0) {
//												command = &command_table[i];
//												commandIndex = i;
//												break;
//										}
//								}
//								if (commandIndex < 0) {
//									index = 0;
//									my_fprintf(thisUsart, "\nERROR: Unrecognised command\n");
//									return -1; //ERROR comamand not found
//								}
//								args[0] = q; //first arg is always command name
//								num_args=1;
//							}
//							else {
//								return 0;
//							}
//							p += 1; //point past the the null terminator of the command name
//							// now deal with options and their arguments
//							while (*p && num_args < MAX_ARGS) {
//									p = skipWhitespace(p); // skip past any space before the first option 
//									if (!*p) break;
//									l = strlen(p);
//									if (p[0] == '-') {
//										//its an option
//										if ((l>3) && (p[1] == '-')) { // -- means long option
//											//its a long option
//										}
//										else {
//											//its short option
//											if (!isValidShortOption(commandIndex, p[1])) {
//												index = 0;
//												num_args = 0;
//												my_fprintf(thisUsart, "ERROR: invalid option %c\n>", p[1]);
//												return -4; //not a valid oftion for this command
//											}
//											// the option may have arguments, capture the whole option string
//											q=p+1; //point to next
//											while ((*q) && (*q != '-')) q++; // look for end of input or next '-' which is start of next option (if any)
//											if((*q) && (*q == '-')) { //check if this is the start of the next option
//												//its the beinning of the next option
//												*(q-1) = '\0';
//												args[num_args++] = p;
//												p=q;
//											}
//											else { //last argument in input
//												args[num_args++] = p;
//												p=q;
//											}
//										}							
//									}
//									else {// its a manadtory argument
//												args[num_args++] = p;
//												while ((*p) && (*p != ' ')) p++;	
//												*p = 0;
//											  p++;
//									}
//							}
//							//execute command
//							lastCommand.function = command->function;
//							lastCommand.commandIndex = commandIndex;
//							lastCommand.num_args = num_args;
//							lastCommand.args = args;
//							command->function(thisUsart, commandIndex, num_args, args);
//							num_args = 0;
//					  }
//            // Reset indices for the next command
//            index = 0;
//            num_args = 0;
//            my_fprintf(thisUsart, "\n>");
//					
//        }
//				else if ((c == '\b') || (c == 0x7F)) { // do the backspace stuff
//					if (index) {
//						--index;
//						my_fprintf (thisUsart, "\b \b");
//					}
//					return 0;
//				}
//				else if (index < sizeof(input) - 1) {
//            input[index++] = c; // add the character to the current command line
//						my_putchar (thisUsart, c); //and echo it
//        }
//    }
//		return 0;
//}

//*********************************************************************************

//int cli(HT_USART_TypeDef *thisUsart) {
//    int c;
//    int l;
////    int commandIndex = -1;
////   command_t *command = NULL;
////    char* p;
////    char* q;
//    
//    // Certificate streaming state
//    static enum {
//        CLI_NORMAL,
//        CLI_CERT_HEADER,
//        CLI_KEY_HEADER,
//        CLI_STREAMING
//    } cli_state = CLI_NORMAL;
//    
//    static int header_pos = 0;
//    const char cert_header[] = "-----BEGIN CERTIFICATE-----";
//    const char key_header[] = "-----BEGIN RSA PRIVATE KEY-----";
//    const char end_marker[] = "-----END";

//    // Process incoming characters
//    while ((c = my_getchar(thisUsart)) != EOF) {
//        // Handle GSM bridge mode first
//        if (isGSMbridge) {
//            uint8_t ch = (uint8_t)(c & 0xFF);
//            UART0_SEND_DATA(&ch, sizeof(ch));
//            
//            if (c == 0x03) { // CTRL-C to exit bridge mode
//                isGSMbridge = false;
//                my_fprintf(thisUsart, "\nGSM bridge deactivated\n>");
//            }
//            continue;
//        }

////        // Certificate/key streaming detection
////        if (cli_state == CLI_NORMAL) {
////            // Check for certificate or key header start
////            if (c == '-') {
////                if (cert_header[header_pos] == c) {
////                    if (++header_pos == strlen(cert_header)) {
////                        cli_state = CLI_CERT_HEADER;
////                        my_fprintf(thisUsart, "\nCertificate detected\n");
////                        // Immediately send the header
////                        UART0_SEND_DATA((uint8_t*)cert_header, strlen(cert_header));
////                        UART0_SEND_DATA((uint8_t*)"\n", 1);
////                        header_pos = 0;
////                        continue;
////                    }
////                } 
////                else if (key_header[header_pos] == c) {
////                    if (++header_pos == strlen(key_header)) {
////                        cli_state = CLI_KEY_HEADER;
////                        my_fprintf(thisUsart, "\nPrivate key detected\n");
////                        // Immediately send the header
////                        UART0_SEND_DATA((uint8_t*)key_header, strlen(key_header));
////                        UART0_SEND_DATA((uint8_t*)"\n", 1);
////                        header_pos = 0;
////                        continue;
////                    }
////                } else {
////                    header_pos = 0;
////                }
////            } else {
////                header_pos = 0;
////            }
////        }

////        // Handle streaming mode
////        if (cli_state == CLI_CERT_HEADER || cli_state == CLI_KEY_HEADER) {
////            cli_state = CLI_STREAMING;
////        }

////        if (cli_state == CLI_STREAMING) {
////            // Stream data to UART0
////            uint8_t ch = (uint8_t)c;
////            UART0_SEND_DATA(&ch, 1);
////            
////            // Check for end marker
////            if (c == '-') {
////                if (++header_pos >= strlen(end_marker)) {
////                    cli_state = CLI_NORMAL;
////                    header_pos = 0;
////                    my_fprintf(thisUsart, "\nStreaming complete\n>");
////                    continue;
////                }
////            } else {
////                header_pos = 0;
////            }
////            
////            if (c == 0x03) { // CTRL-C to abort
////                cli_state = CLI_NORMAL;
////                my_fprintf(thisUsart, "\nStreaming aborted\n>");
////            }
////            continue;
////        }

//        // Normal CLI processing
//        if (c == 0x03) { // CTRL-C
//            if (cliAbortableFunctionPtr) {
//                cliAbortableFunctionPtr = NULL;
//                my_fprintf(thisUsart, "!!ABORTED!!\n");
//            }
//        }
//        
//        if (c == 0x12) { // CTRL-R
//            if (lastCommand.function) {
//                lastCommand.function(thisUsart, lastCommand.commandIndex, 
//                                   lastCommand.num_args, lastCommand.args);
//                my_fprintf(thisUsart, "\n>");
//                continue;
//            }
//        }
//        
//        if ((c == '\n') || (c == '\r')) {
//            input[index] = '\0';
//            
//            // Process commands
//            if (index > 0) {
//                if (strcmp(input, "gsm -b 1") == 0) {
//                    isGSMbridge = true;
//                    my_fprintf(thisUsart, "\nGSM bridge activated\n>");
//                }
//                else if (strcmp(input, "gsm -b 0") == 0) {
//                    isGSMbridge = false;
//                    my_fprintf(thisUsart, "\nGSM bridge deactivated\n>");
//                }
//                // ... other command processing ...
//            }
//            
//            index = 0;
//            my_fprintf(thisUsart, "\n>");
//        } 
//        else if ((c == '\b') || (c == 0x7F)) {
//            if (index > 0) {
//                --index;
//                my_fprintf(thisUsart, "\b \b");
//            }
//        }
//        else if (index < sizeof(input) - 1) {
//            input[index++] = c;
//            my_putchar(thisUsart, c);
//        }
//    }

//    // Background processing
//    if (cliAbortableFunctionPtr) {
//        l = (*cliAbortableFunctionPtr)(cafStep, cafTicks++);
//        if (l < 0) {
//            cliAbortableFunctionPtr = NULL;
//            my_fprintf(thisUsart, "\nBackground operation completed\n>");
//        }
//    }

//    return 0;
//}
int on;
int idx;
char col;
static bool cookEraseConfirmationPending = false;
#define MAX_SESSION_DURATION_SEC 7200U

static void printCookingBlocks(HT_USART_TypeDef *thisUsart) {
	int32_t sessionCount = Emulated_EEPROM_Read_Cooking_Session_Num();
	int blockSize = g_params.num_cooking_blocks;
	int blockCount;
	int plateIndex = (eCooker.numberOfPlates == SINGLE_STOVE) ? 0 : 1;
	int block;

	if (sessionCount < 0) {
		sessionCount = 0;
	}
	if (blockSize <= 0) {
		my_fprintf(thisUsart, "\nERROR: block size\n");
		return;
	}

	blockCount = (sessionCount == 0) ? 0 : (sessionCount + blockSize - 1) / blockSize;
	my_fprintf(thisUsart, "\nblocks %d\n", blockCount);

	for (block = 0; block < blockCount; block++) {
		int offset = block * blockSize;
		int chunkSize = sessionCount - offset;
		int written;
		int i;
		char *buf = g_cook_json_buf;

		if (chunkSize > blockSize) {
			chunkSize = blockSize;
		}

		written = snprintf(buf, 1024,
			"{\"devID\":{\"sn\":\"%u\",\"FW\":\"%s\"},\"ts\":%lu,\"Cook\":[",
			Emulated_EEPROM_Read_Serial_ID(),
			globalPayload.devID.FW ? globalPayload.devID.FW : "",
			(unsigned long)getEpochTimeRTC());
		if (written <= 0 || written >= 1024) {
			my_fprintf(thisUsart, "\nERROR: block too large\n");
			return;
		}

		for (i = 0; i < chunkSize; i++) {
			CookSession session = Emulated_EEPROM_Read_Cook_Session((uint32_t)(offset + i));
			uint32_t duration = (session.offT > session.onT) ?
				(uint32_t)(((uint64_t)session.offT - (uint64_t)session.onT > MAX_SESSION_DURATION_SEC) ?
					MAX_SESSION_DURATION_SEC : (session.offT - session.onT)) : 0U;
			uint16_t lvl = (session.pwr <= 10U) ? session.pwr : 0U;
			float pwrC = ((float)duration * POWER_LEVEL[plateIndex][lvl]) / 3600.0f;
			double pg = ((double)session.Ag * (double)session.Vg * (double)duration) / 3600.0;
			int remaining = 1024 - written;
			int n;

			if (pwrC > ((eCooker.numberOfPlates == SINGLE_STOVE) ? 3200.0f : 3300.0f)) {
				pwrC = (eCooker.numberOfPlates == SINGLE_STOVE) ? 3200.0f : 3300.0f;
			}
			n = snprintf(buf + written, remaining,
				"{\"pan\":\"%c\",\"onT\":%ld,\"offT\":%ld,\"pwr\":%u,\"pwrC\":%.2f,\"Pg\":%.2f}%s",
				session.pan,
				session.onT,
				session.offT,
				POWER_LEVEL[plateIndex][lvl],
				pwrC,
				pg,
				(i < chunkSize - 1) ? "," : "");
			if (n <= 0 || n >= remaining) {
				my_fprintf(thisUsart, "\nERROR: block too large\n");
				return;
			}
			written += n;
		}

		if (written + 2 >= 1024) {
			my_fprintf(thisUsart, "\nERROR: block too large\n");
			return;
		}
		buf[written++] = ']';
		buf[written++] = '}';
		buf[written] = '\0';
		my_fputs(buf, thisUsart);
		my_putchar(thisUsart, '\n');
		BFTM0_Delay_ms(100);
	}
}

int cli(HT_USART_TypeDef *thisUsart) {
		//functionStatus = 99;
    int c;
    int l;
    
    // 1. First check for any incoming data from UART0 (GSM) and display on USART1 (CLI)
	
	if(cli_has_run==0){
	my_fprintf(thisUsart, "ATEC CLI v1.0 > \n");
	cli_has_run=1;
	}
    while ((c = UART0_getchar()) != -1) {
        my_putchar(thisUsart, (uint8_t)(c & 0xFF)); // Display on CLI
    }

    // 2. Process CLI input
    while ((c = my_getchar(thisUsart)) != EOF) {
        // Normal CLI processing
        if (c == 0x03) { // CTRL-C
            if (cliAbortableFunctionPtr) {
                cliAbortableFunctionPtr = NULL;
                my_fprintf(thisUsart, "!!ABORTED!!\n");
            }
        }
        
        if (c == 0x12) { // CTRL-R
            if (lastCommand.function) {
                /* Validate function pointer before calling to prevent hardfault */
                uint32_t funcAddr = (uint32_t)lastCommand.function;
                if (funcAddr >= 0x1000 && (funcAddr & 0x1) != 0) {
                    // Additional check: ensure args pointer is valid if num_args > 0
                    if (lastCommand.num_args > 0 && lastCommand.args == NULL) {
                        lastCommand.function = NULL;
                        my_fprintf(thisUsart, "\nERROR: args ptr\n>");
                    } else {
                        lastCommand.function(thisUsart, lastCommand.commandIndex, 
                                           lastCommand.num_args, lastCommand.args);
                        my_fprintf(thisUsart, "\n>");
                    }
                } else {
                    /* Invalid function pointer - clear it */
                    lastCommand.function = NULL;
                    my_fprintf(thisUsart, "\nERROR: fn ptr\n>");
                }
            }
        }
        
        if ((c == '\n') || (c == '\r')) {
            input[index] = '\0';
            
            // Process commands
            if (index > 0) {
                if (cookEraseConfirmationPending &&
                    strcmp(input, "y") != 0 && strcmp(input, "n") != 0) {
                    cookEraseConfirmationPending = false;
                }
                if (cookEraseConfirmationPending &&
                    (strcmp(input, "y") == 0 || strcmp(input, "n") == 0)) {
                    if (strcmp(input, "y") == 0) {
                        if (Emulated_EEPROM_Erase_All_Cook_Sessions() == SUCCESS) {
                            freeCookSessions();
                            my_fprintf(thisUsart, "\nAll cooking sessions erased");
                        } else {
                            my_fprintf(thisUsart, "\nERROR: erase failed");
                        }
                        cookEraseConfirmationPending = false;
                    } else if (strcmp(input, "n") == 0) {
                        cookEraseConfirmationPending = false;
                        my_fprintf(thisUsart, "\nnot erased");
                    }
                }
								else if (strncmp(input, "dbg", 3) == 0 && (input[3] == '\0' || input[3] == ' ')) {
									/* 1.1.4 debug mode: "dbg -1" on, "dbg -0" off, "dbg" shows the state. */
									if (strcmp(input, "dbg -1") == 0) {
										my_fprintf(thisUsart, "\nDBG ON\n");
										debugModeSet(TRUE);
									} else if (strcmp(input, "dbg -0") == 0) {
										debugModeSet(FALSE);
										my_fprintf(thisUsart, "\nDBG OFF\n");
									} else if (input[3] == '\0') {
										my_fprintf(thisUsart, g_debug_mode ? "\nDBG ON\n" : "\nDBG OFF\n");
									} else {
										my_fprintf(thisUsart, "\nERROR: dbg -1/-0\n");
									}
								}
								else if (strcmp(input, "meta -s") == 0){
									my_fprintf(thisUsart, "\n%u\n",(unsigned int)Emulated_EEPROM_Read_Serial_ID());
								}
								else if (strcmp(input, "meta -i") == 0){
									my_fprintf(thisUsart, "\n%s\n",globalPayload.devID.sid);
								}
								else if (strcmp(input, "meta -g") == 0){
									my_fprintf(thisUsart, "\n%s\n",globalPayload.devID.loc);
								}
								else if (strcmp(input, "cook -m") == 0) {
									my_fprintf(thisUsart, "\nMax cooking sessions flash can store: %d\n", COOK_SESSION_MAX_COUNT);
								}
								else if (strcmp(input, "cook -n") == 0) {
									int32_t sessionCount = Emulated_EEPROM_Read_Cooking_Session_Num();
									my_fprintf(thisUsart, "\nCooking sessions stored in EEPROM: %d\n", sessionCount);
								}
								else if (strcmp(input, "cook -p") == 0) {
									printCookingBlocks(thisUsart);
									my_fprintf(thisUsart, "Erase ALL cooking data? Type y to confirm, n to cancel\n");
									cookEraseConfirmationPending = true;
								}
								else if (strScan(input, "cook -d %d", &on) == 1) {
									int32_t num_d = on;
									int32_t idx_d = Emulated_EEPROM_Read_Cooking_Session_Num();
									int32_t written = 0;
									int32_t folded = 0;
									int32_t i_d;
									if (num_d <= 0) {
										my_fprintf(thisUsart, "\nERROR: count\n");
									} else {
										uint32_t seed = getEpochTimeRTC();
										/* 1.1.4 fix: the record holds the power LEVEL (index into POWER_LEVEL), not watts */
										const uint16_t pwr_table[9] = {1, 2, 3, 4, 5, 6, 7, 8, 9};
										for (i_d = 0; i_d < num_d; i_d++) {
											seed = seed * 1664525UL + 1013904223UL;
											char pan_d = ((seed & 0x1) == 0) ? 'L' : 'R';
											uint16_t pwr_d = pwr_table[(seed >> 4) % 9];
											long onT_d = (long)getEpochTimeRTC() - (long)((num_d - i_d) * 21600UL);
											uint32_t dur_d = 300UL + ((seed >> 8) % 6901UL);
											long offT_d = onT_d + (long)dur_d;
											float ag_d = 3.0f + (float)((seed >> 12) % 50) * 0.1f;
											float vg_d = 210.0f + (float)((seed >> 16) % 21);
											ErrStatus res_d;
											WDT_Restart();
											if (Emulated_EEPROM_Cook_Store_Full()) {
												/* D-16: same path as a real session when the store is full: fold into the aggregate */
												if (folded == 0) {
													my_fprintf(thisUsart, "\nStore full at %d records, folding the rest into the aggregate\n",
													           (int)idx_d);
												}
												cookStoreFullFold(pan_d, onT_d, offT_d, pwr_d, ag_d, vg_d);
												folded++;
												continue;
											}
											res_d = Emulated_EEPROM_Write_Cook_Session(
												(uint32_t)idx_d, pan_d, onT_d, offT_d, pwr_d, ag_d, vg_d);
											if (res_d == SUCCESS) {
												idx_d++;
												written++;
											} else {
												my_fprintf(thisUsart, "\nERROR: write %d\n", idx_d);
												break;
											}
										}
										if (written > 0 || folded > 0) {
											CookSession agg_d;
											long agg_n = Emulated_EEPROM_Read_Aggregate(&agg_d) ? agg_d.offT : 0L;
											my_fprintf(thisUsart, "\n%d dummy session(s) written, %d folded into the aggregate (aggregate holds %ld)."
											           " Records stored: %d\n", (int)written, (int)folded, agg_n,
											           (int)Emulated_EEPROM_Read_Cooking_Session_Num());
										}
									}
								}
            }
            
            index = 0;
            my_fprintf(thisUsart, "\n>");
        } 
        else if ((c == '\b') || (c == 0x7F)) {
            if (index > 0) {
                --index;
                my_fprintf(thisUsart, "\b \b");
            }
        }
        else if (index < sizeof(input) - 1) {
            input[index++] = c;
            my_putchar(thisUsart, c);
        }
    }

    // Background processing
    if (cliAbortableFunctionPtr) {
        /* Validate function pointer before calling to prevent hardfault */
        /* For ARM Cortex-M, valid function pointers should have LSB set (Thumb mode) */
        /* and be in valid memory range */
        uint32_t funcAddr = (uint32_t)cliAbortableFunctionPtr;
        if (funcAddr >= 0x1000 && (funcAddr & 0x1) != 0) {
            l = (*cliAbortableFunctionPtr)(cafStep, cafTicks++);
            if (l < 0) {
                cliAbortableFunctionPtr = NULL;
                my_fprintf(thisUsart, "\ndone\n>");
            }
        } else {
            /* Invalid function pointer detected - clear it to prevent future hardfaults */
            cliAbortableFunctionPtr = NULL;
            my_fprintf(thisUsart, "\nERROR: fn ptr cleared\n>");
        }
    }

    return 0;
}
