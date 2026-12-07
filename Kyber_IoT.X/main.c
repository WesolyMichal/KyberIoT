/* 
 * File:   main.c
 * Author: mwes
 *
 * Created on November 4, 2026, 4:25 PM
 */

#include "mcc_generated_files/system.h"
#include "my_files/sh1106.h"
#include "my_files/Kyber/k_pke.h"

PolyBlock WorkingPolynomials[6];
SpongeState SHA_context;
uint8_t randomness[32];
uint8_t enc_key[384*2+32];
uint8_t dec_key[384*2];
uint8_t message[32];
uint8_t ciphertext[32*(10*2+4)];

int main(void) {
    
    // Inicjalizacja
    SYSTEM_Initialize();
    SH1106_Init();
        
    SH1106_DrawString(0, 0, "Hello World!", SH1106_WHITE, 1);
    SH1106_Update();  

    for(uint8_t i = 0; i<32; i++){
        randomness[i] = 255 - i;
        message[i] = i;
    }
    
    KPKE_KeyGen(&SHA_context,
                WorkingPolynomials,
                randomness,
                enc_key,
                dec_key);
    
    SH1106_DrawString(0, 8, "KeyGen Done", SH1106_WHITE, 1);
    SH1106_Update();  
    
    asm("nop");
    
    KPKE_Encrypt(&SHA_context,
                 WorkingPolynomials,
                 enc_key,
                 message,
                 randomness,
                 ciphertext);
    
    SH1106_DrawString(0, 16, "Enc Done", SH1106_WHITE, 1);
    SH1106_Update();
    
    KPKE_Decrypt(dec_key,
                 ciphertext,
                 message,
                 WorkingPolynomials);
    
    SH1106_DrawString(0, 24, "Dec Done", SH1106_WHITE, 1);
    SH1106_Update(); 

    while (1) {
        
    }
}