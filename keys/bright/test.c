#include <stdio.h>
#include <assert.h>
#include "../../drivers/backlight/lamp.h"
#include "switch.h"
static int count,fail;
static uint8_t reg[256];
static int readb(void *ctx,uint8_t addr,uint8_t *v){(void)ctx;*v=reg[addr];return 1;}
static int writeb(void *ctx,uint8_t addr,uint8_t v){
    (void)ctx;assert(addr==4||addr==5);if(++count==fail)return 0;
    reg[addr]=v;return 1;
}
static int level(void){return (reg[4]&15)*256+reg[5];}
int main(void){
    Lamp lamp={NULL,readb,writeb};Diagnostics d={0};SwitchState s={0};
    reg[Y700_BL_REG_CHIP_ID]=7;reg[4]=0xa0;
    for(unsigned i=10;i<=4095;i++){
        reg[4]=0xa0|(i>>8);reg[5]=(uint8_t)i;
        assert(!switchLamp(&lamp,&d,&s,1)&&s.blank&&s.saved==i&&!level()&&reg[4]==0xa0);
        assert(!switchLamp(&lamp,&d,&s,0)&&!s.blank&&level()==(int)i&&(reg[4]&0xf0)==0xa0);
    }
    fail=count+2;assert(switchLamp(&lamp,&d,&s,1)==Y_ROLLBACK&&level()==4095&&!s.blank);
    assert(!switchLamp(&lamp,&d,&s,1));fail=count+1;
    assert(switchLamp(&lamp,&d,&s,0)==Y_ROLLBACK&&level()==4095&&!s.blank);
    reg[4]=0xa0;reg[5]=0;assert(switchLamp(&lamp,&d,&s,1)==Y_DARK);
    assert(switchLamp(&lamp,&d,&s,0)==Y_RANGE);
    assert(apply_level(&lamp,&d,1,0)==Y_RANGE);
    puts("PASS lamp: 4086 levels off/restore, preserve upper bits, failed writes, refuse unknown darkness");
}
