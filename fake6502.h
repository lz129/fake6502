#pragma once
#include <stdio.h>
#include <stdint.h>

typedef struct {
    uint32_t clockticks6502;
    uint16_t PC;
    uint8_t SP, A, X, Y;
    uint8_t status;
    bool C, Z, I, D, V, N;
    uint16_t ea;
    uint8_t penaltyop, penaltyaddr;
    uint8_t opcode;
} CPUState;

extern CPUState cpu;

void setP(CPUState *cpu, uint8_t x);
uint8_t getP(CPUState *cpu);

extern uint8_t read6502(uint16_t address);
extern void write6502(uint16_t address, uint8_t value);

int nmi6502(CPUState *cpu);
int reset6502(CPUState *cpu);
int irq6502(CPUState *cpu);
int step6502(CPUState *cpu);
