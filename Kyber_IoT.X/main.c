/* 
 * File:   main.c
 * Author: mwes
 *
 * Created on November 4, 2026, 4:25 PM
 */

#include "mcc_generated_files/system.h"
#include "my_files/sh1106.h"
#include "my_files/Kyber/tests.h"

MLKEM_512_ctx ML_KEM_ctx;

char result[32];

int main(void) {
    
    // Inicjalizacja
//    SYSTEM_Initialize();
//    SH1106_Init();
//        
//    SH1106_DrawString(0, 0, "Hello World!", SH1106_WHITE, 1);
//    SH1106_Update();  

    
    
    Test_EncapsDecaps(&ML_KEM_ctx, 1, result);
    
    asm("nop");
    
    while (1) {
        
    }
}