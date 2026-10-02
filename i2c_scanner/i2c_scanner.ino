#include <lpc214x.h>

// Basic software delay
void delay(unsigned int count) {
    unsigned int i, j;
    for(i = 0; i < count; i++) {
        for(j = 0; j < 3000; j++); 
    }
}

int main(void) {
    // 1. Configure Port 1 pins as standard GPIO (Default state)
    // PINSEL2 is used for Port 1. 0x00000000 sets them to GPIO.
    
    // 2. Set pins P1.16 through P1.23 as Outputs
    IO1DIR = 0x00FF0000; 

    while(1) {
        // 3. Set the pins HIGH (Turn LEDs on)
        IO1SET = 0x00FF0000;
        delay(200);
        
        // 4. Set the pins LOW (Turn LEDs off)
        IO1CLR = 0x00FF0000;
        delay(200);
    }
}