#ifndef _FCEU_CHEAT_H
#define _FCEU_CHEAT_H

#include "fceu-types.h"

extern uint8_t *MMapPtrs[64];

void FCEU_CheatResetRAM(void);
void FCEU_CheatAddRAM(int s, uint32_t A, uint8_t *p);

void FCEU_CheatResetMap(void);

void FCEU_SuspendCheats(void);
/* What a read handler table entry, now 'installed', holds beneath a cheat. */
readfunc FCEU_CheatGetHandler(int32_t a, readfunc installed);
/* A range of the table was set to 'func': puts the cheats in it back on top. */
void FCEU_CheatSetHandlers(int32_t start, int32_t end, readfunc func);
void FCEU_ApplyPeriodicCheats(void);
void FCEU_PowerCheats(void);

void FCEU_ResetCheats(void);

#endif
