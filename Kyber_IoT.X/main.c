/* 
 * File:   main.c
 * Author: mwes
 *
 * Created on November 4, 2026, 4:25 PM
 */

#include "mcc_generated_files/system.h"
#include "my_files/sh1106.h"
#include "my_files/Kyber/ml_kem.h"

MLKEM_512_ctx ML_KEM_ctx;
uint8_t rand_1[32];
uint8_t rand_2[32];
uint8_t ss_key[32];

int main(void) {
    
    // Inicjalizacja
//    SYSTEM_Initialize();
//    SH1106_Init();
//        
//    SH1106_DrawString(0, 0, "Hello World!", SH1106_WHITE, 1);
//    SH1106_Update();  

    for(uint8_t i = 0; i<32; i++){
        rand_1[i] = 255 - i;
        rand_2[i] = 128 - i;
    }
    
    MLKEM_KeyGen(&ML_KEM_ctx, rand_1, rand_2);
    
    ML_KEM_ctx.enc_key = ML_KEM_ctx.dec_key.pola.encrypt;
    
    MLKEM_Encaps(&ML_KEM_ctx, rand_2);
    
    GetSharedKey(&ML_KEM_ctx, ss_key, 32, 0);
    
    MLKEM_Decaps(&ML_KEM_ctx);

    asm("nop");
    
    while (1) {
        
    }
}