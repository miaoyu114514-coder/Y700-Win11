// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// Operate on brightness only (AW99706A registers 04/05). Preserve upper
// nibble and permit a transition out of zero only for a zero that we own.
typedef struct {unsigned saved,blank;} SwitchState;
static unsigned switchLamp(Lamp *l,Diagnostics *d,SwitchState *s,int off){
    unsigned rc=apply_level(l,d,0,0);
    if(rc!=Y_OK)return rc;
    unsigned prev=d->level;
    if(off){
        if(s->blank||prev<10||prev>Y700_BL_MAX_LEVEL)return Y_DARK;
        s->saved=prev;
    }else if(!s->blank||s->saved<10||s->saved>Y700_BL_MAX_LEVEL)return Y_RANGE;
    uint8_t hi,lo;
    if(!read_level(l,&hi,&lo))return Y_I2C;
    if((((hi&15u)<<8)|lo)!=prev)return Y_BUSY;
    const unsigned target=off?0:s->saved;
    if(commit_level(l,(uint8_t)((hi&0xf0)|(target>>8)),(uint8_t)target)){
        s->blank=off?1:0;
        d->level=target;
        return Y_OK;
    }
    // Never roll a recovery back into darkness. Keep retry ownership until
    // a readback confirms restoration, including partial I2C writes.
    s->blank=1;
    if(commit_level(l,(uint8_t)((hi&0xf0)|(s->saved>>8)),(uint8_t)s->saved)){
        s->blank=0;d->level=s->saved;return Y_ROLLBACK;
    }
    d->level=UINT32_MAX;
    return Y_UNCERTAIN;
}
