/*
 * Fake6502 -- MOS6502 CPU Emulator
 *
 * Copyright © 2011-2013 Mike Chambers
 * Copyright © 2024 Ivo van poorten
 *
 * This file is licensed under the terms of the 2-clause BSD license. Please
 * see the LICENSE file in the root project directory for the full text.
 */

#include <stdint.h>
#include <stdbool.h>
#include "fake6502.h"

static void (*addrtable[256])(CPUState *cpu);
static void (*optable[256])(CPUState *cpu);


//CPUState cpu;

// ------------------ Flags ---------------------------------------------------

static inline void calcZ  (CPUState *cpu, uint8_t  x) { cpu->Z = !x; }
static inline void calcN  (CPUState *cpu, uint8_t  x) { cpu->N = x & 0x80; }
static inline void calcZN (CPUState *cpu, uint8_t x)  { calcZ(cpu, x), calcN(cpu, x); }
static inline void calcC  (CPUState *cpu, uint16_t x) { cpu->C = x & 0xff00; }
static inline void calcCZN(CPUState *cpu, uint16_t x) { calcC(cpu, x), calcZN(cpu, x); }

static inline void calcV(CPUState *cpu, uint16_t result, uint8_t accu, uint16_t value) {
    cpu->V = (result ^ accu) & (result ^ value) & 0x80;
}

void setP(CPUState *cpu, uint8_t x) {
    cpu->N = x & 0x80;
    cpu->V = x & 0x40;
    cpu->D = x & 8;
    cpu->I = x & 4;
    cpu->Z = x & 2;
    cpu->C = x & 1;
}

uint8_t getP(CPUState *cpu){ return (cpu->N<<7)|(cpu->V<<6)|(1<<5)|(0<<4)|(cpu->D<<3)|(cpu->I<<2)|(cpu->Z<<1)|cpu->C;}

// ----------------------------------------------------------------------------

static void push16(CPUState *cpu, uint16_t pushval) {
    write6502(0x0100 + cpu->SP, (pushval >> 8) & 0xFF);
    write6502(0x0100 + ((cpu->SP - 1) & 0xFF), pushval & 0xFF);
    cpu->SP -= 2;
}

static void push8(CPUState *cpu, uint8_t pushval) { write6502(0x0100 + cpu->SP--, pushval); }
static uint8_t pull8(CPUState *cpu) { return read6502(0x0100 + ++cpu->SP); }

static uint16_t pull16(CPUState *cpu) {
    cpu->SP += 2;
    return read6502(0x0100 + ((cpu->SP - 1) & 0xFF)) | \
          (read6502(0x0100 + ((cpu->SP    ) & 0xFF)) << 8);
}

static uint16_t read6502word(uint16_t addr) {
    return read6502(addr) | (read6502(addr+1) << 8);
}

// ------------------ Addressing modes ----------------------------------------

static void imp(CPUState *cpu)  { (void)cpu; }
static void acc(CPUState *cpu)  { (void)cpu; }
static void imm(CPUState *cpu)  { cpu->ea = cpu->PC++; }
static void zp(CPUState *cpu)   { cpu->ea = read6502(cpu->PC++); }
static void zpx(CPUState *cpu)  { cpu->ea = (read6502(cpu->PC++) + cpu->X) & 0xff; }
static void zpy(CPUState *cpu)  { cpu->ea = (read6502(cpu->PC++) + cpu->Y) & 0xff; }
static void abso(CPUState *cpu) { cpu->ea = read6502word(cpu->PC); cpu->PC += 2; }
static void rel(CPUState *cpu)  { cpu->ea = cpu->PC+1; cpu->ea += (int8_t )read6502(cpu->PC++); }

static void absx(CPUState *cpu) {
    cpu->ea = read6502word(cpu->PC);
    uint16_t startpage = cpu->ea & 0xff00;
    cpu->ea += cpu->X;
    cpu->penaltyaddr = startpage != (cpu->ea & 0xff00);     // page crossing
    cpu->PC += 2;
}

static void absy(CPUState *cpu) {
    cpu->ea = read6502word(cpu->PC);
    uint16_t startpage = cpu->ea & 0xff00;
    cpu->ea += cpu->Y;
    cpu->penaltyaddr = startpage != (cpu->ea & 0xff00);     // page crossing
    cpu->PC += 2;
}

static void ind(CPUState *cpu) {
    cpu->ea = read6502word(cpu->PC);
    uint16_t ea2 = (cpu->ea & 0xff00) | ((cpu->ea + 1) & 0xff); // page wrap bug!
    cpu->ea = read6502(cpu->ea) | (read6502(ea2) << 8);
    cpu->PC += 2;
}

static void indx(CPUState *cpu) {
    cpu->ea = ((read6502(cpu->PC++) + cpu->X) & 0xff);             // page wraparound
    cpu->ea = read6502(cpu->ea) | (read6502((cpu->ea+1) & 0xff) << 8);
}

static void indy(CPUState *cpu) { // (indirect),Y
    cpu->ea = read6502(cpu->PC++);
    cpu->ea = read6502(cpu->ea) | (read6502((cpu->ea+1) & 0xff) << 8);  // page wrap
    uint16_t startpage = cpu->ea & 0xff00;
    cpu->ea += cpu->Y;
    cpu->penaltyaddr = startpage != (cpu->ea & 0xff00);     // page cross penalty
}

// ----------------------------------------------------------------------------

static inline uint16_t getvalue(CPUState *cpu) {
    return addrtable[cpu->opcode] == acc ? cpu->A : read6502(cpu->ea);
}

static inline void putvalue(CPUState *cpu, uint16_t saveval) {
    if (addrtable[cpu->opcode] == acc) cpu->A = saveval; else write6502(cpu->ea, saveval);
}

// ------------------ Opcodes -------------------------------------------------

static void and(CPUState *cpu) { cpu->penaltyop = 1; calcZN(cpu, cpu->A = cpu->A & getvalue(cpu)); }
static void eor(CPUState *cpu) { cpu->penaltyop = 1; cpu->A = cpu->A ^ getvalue(cpu); calcZN(cpu,cpu->A); }
static void ora(CPUState *cpu) { cpu->penaltyop = 1; cpu->A |= getvalue(cpu); calcZN(cpu,cpu->A); }

static void branch(CPUState *cpu, bool condition) {
    if (condition) {
        uint16_t oldpc = cpu->PC;    // for page cross check
        cpu->PC = cpu->ea;
        if ((oldpc & 0xFF00) != (cpu->PC & 0xFF00)) cpu->clockticks6502 += 2;
        else cpu->clockticks6502++;
    }
}

static void bcc(CPUState *cpu) { branch(cpu, !cpu->C); }
static void bcs(CPUState *cpu) { branch(cpu, cpu->C); }
static void bne(CPUState *cpu) { branch(cpu, !cpu->Z); }
static void beq(CPUState *cpu) { branch(cpu, cpu->Z); }
static void bpl(CPUState *cpu) { branch(cpu, !cpu->N); }
static void bmi(CPUState *cpu) { branch(cpu, cpu->N); }
static void bvc(CPUState *cpu) { branch(cpu, !cpu->V); }
static void bvs(CPUState *cpu) { branch(cpu, cpu->V); }

static void clc(CPUState *cpu) { cpu->C = 0; }
static void sec(CPUState *cpu) { cpu->C = 1; }
static void cld(CPUState *cpu) { cpu->D = 0; }
static void sed(CPUState *cpu) { cpu->D = 1; }
static void cli(CPUState *cpu) { cpu->I = 0; }
static void sei(CPUState *cpu) { cpu->I = 1; }
static void clv(CPUState *cpu) { cpu->V = 0; }

static void inx(CPUState *cpu) { calcZN(cpu, ++cpu->X); }
static void iny(CPUState *cpu) { calcZN(cpu, ++cpu->Y); }
static void dex(CPUState *cpu) { calcZN(cpu, --cpu->X); }
static void dey(CPUState *cpu) { calcZN(cpu, --cpu->Y); }

static void jmp(CPUState *cpu) { cpu->PC = cpu->ea; }
static void jsr(CPUState *cpu) { push16(cpu, cpu->PC - 1); cpu->PC = cpu->ea; }

static void lda(CPUState *cpu) { cpu->penaltyop = 1; cpu->A = getvalue(cpu); calcZN(cpu, cpu->A); }
static void ldx(CPUState *cpu) { cpu->penaltyop = 1; cpu->X = getvalue(cpu); calcZN(cpu, cpu->X); }
static void ldy(CPUState *cpu) { cpu->penaltyop = 1; cpu->Y = getvalue(cpu); calcZN(cpu, cpu->Y); }
static void sta(CPUState *cpu) { putvalue(cpu, cpu->A); }
static void stx(CPUState *cpu) { putvalue(cpu, cpu->X); }
static void sty(CPUState *cpu) { putvalue(cpu, cpu->Y); }

static inline void compare(CPUState *cpu, uint8_t reg, uint8_t value) {
    calcN(cpu, reg - value);
    cpu->C = reg >= value;
    cpu->Z = reg == value;
}
static void cmp(CPUState *cpu) { compare(cpu, cpu->A, getvalue(cpu)); cpu->penaltyop = 1; }
static void cpx(CPUState *cpu) { compare(cpu, cpu->X, getvalue(cpu)); }
static void cpy(CPUState *cpu) { compare(cpu, cpu->Y, getvalue(cpu)); }

static void pha(CPUState *cpu) { push8(cpu, cpu->A); }
static void php(CPUState *cpu) { push8(cpu, getP(cpu) | 0x10); }
static void pla(CPUState *cpu) { cpu->A = pull8(cpu); calcZN(cpu, cpu->A); }
static void plp(CPUState *cpu) { uint8_t P = pull8(cpu); setP(cpu, P); }

static void rti(CPUState *cpu) { uint8_t P = pull8(cpu); setP(cpu, P); cpu->PC = pull16(cpu); }
static void rts(CPUState *cpu) { cpu->PC = pull16(cpu) + 1; }

static void tax(CPUState *cpu) { cpu->X = cpu->A; calcZN(cpu, cpu->X); }
static void tay(CPUState *cpu) { cpu->Y = cpu->A; calcZN(cpu, cpu->Y); }
static void tsx(CPUState *cpu) { cpu->X = cpu->SP; calcZN(cpu, cpu->X); }
static void txa(CPUState *cpu) { cpu->A = cpu->X; calcZN(cpu, cpu->A); }
static void txs(CPUState *cpu) { cpu->SP = cpu->X; }
static void tya(CPUState *cpu) { cpu->A = cpu->Y; calcZN(cpu, cpu->A); }

static void bit(CPUState *cpu) {
    uint16_t value = getvalue(cpu);
    calcZ(cpu, cpu->A & value);
    cpu->N = value & 0x80;
    cpu->V = value & 0x40;
}

static void brk(CPUState *cpu) {
    push16(cpu, ++cpu->PC);                 // address before next instruction
    php(cpu);
    cpu->I = 1;
    cpu->PC = read6502word(0xfffe);
}

static void dec(CPUState *cpu) {
    uint16_t result = getvalue(cpu) - 1;
    calcZN(cpu, result);
    putvalue(cpu, result);
}

static void inc(CPUState *cpu) {
    uint16_t result = getvalue(cpu) + 1;
    calcZN(cpu, result);
    putvalue(cpu, result);
}

static void asl(CPUState *cpu) {
    uint16_t result = getvalue(cpu) << 1;
    calcCZN(cpu, result);
    putvalue(cpu, result);
}

static void lsr(CPUState *cpu) {
    uint16_t value = getvalue(cpu);
    uint16_t result = value >> 1;
    cpu->C = value & 1;
    calcZN(cpu, result);
    putvalue(cpu, result);
}

static void rol(CPUState *cpu) {
    uint16_t result = (getvalue(cpu) << 1) | cpu->C;
    calcCZN(cpu, result);
    putvalue(cpu, result);
}

static void ror(CPUState *cpu) {
    uint16_t value = getvalue(cpu);
    uint16_t result = (value >> 1) | (cpu->C << 7);
    cpu->C = value & 1;
    calcZN(cpu, result);
    putvalue(cpu, result);
}

static void nop(CPUState *cpu) {
    switch (cpu->opcode) {
        case 0x1C:
        case 0x3C:
        case 0x5C:
        case 0x7C:
        case 0xDC:
        case 0xFC:
            cpu->penaltyop = 1;
            break;
    }
}

static void adc(CPUState *cpu) {
    cpu->penaltyop = 1;
    uint16_t value = getvalue(cpu);
    uint16_t result = cpu->A + value + cpu->C;
    calcZ(cpu, result);

    if (!cpu->D) {
        calcC(cpu, result);
        calcV(cpu, result, cpu->A, value);
        calcN(cpu, result);
    } else {
        result = (cpu->A & 0x0f) + (value & 0x0f) + cpu->C;
        if (result >= 0x0a) result = ((result + 0x06) & 0x0f) + 0x10;
        result += (cpu->A & 0xf0) + (value & 0xf0);
        calcN(cpu, result);
        calcV(cpu, result, cpu->A, value);
        if (result >= 0xa0) result += 0x60;
        calcC(cpu, result);
        cpu->clockticks6502++;
    }

    cpu->A = result;
}

static void sbc(CPUState *cpu) {
    bool cC = cpu->C;
    cpu->penaltyop = 1;
    uint16_t value = getvalue(cpu) ^ 0xff;
    uint16_t result = cpu->A + value + cpu->C;
    calcCZN(cpu, result);
    calcV(cpu, result, cpu->A, value);

    if (cpu->D) {
        uint16_t AL, B;
        B = value ^ 0xff;
        AL = (cpu->A & 0x0f) - (B & 0x0f) + cC - 1;
        if(AL & 0x8000)  AL =  ((AL - 0x06) & 0x0f) - 0x10;
        result = (cpu->A & 0xf0) - (B & 0xf0) + AL;
        if(result & 0x8000) result -= 0x60;
        cpu->clockticks6502++;
    }

    cpu->A = result;
}

// ------------------ Stable undocumented opcodes -----------------------------

static void SLO(CPUState *cpu) { asl(cpu); ora(cpu); }
static void RLA(CPUState *cpu) { rol(cpu); and(cpu); cpu->penaltyop = 0; }
static void SRE(CPUState *cpu) { lsr(cpu); eor(cpu); cpu->penaltyop = 0; }
static void RRA(CPUState *cpu) { ror(cpu); adc(cpu); cpu->penaltyop = 0; if (cpu->D) cpu->clockticks6502--; }
static void SAX(CPUState *cpu) { putvalue(cpu, cpu->A & cpu->X); }
static void LAX(CPUState *cpu) { cpu->penaltyop = 1; lda(cpu); ldx(cpu); }
static void DCP(CPUState *cpu) { dec(cpu); cmp(cpu); cpu->penaltyop = 0; }
static void ISC(CPUState *cpu) { inc(cpu); sbc(cpu); cpu->penaltyop = 0; if (cpu->D) cpu->clockticks6502--; }
static void ANC(CPUState *cpu) { and(cpu); cpu->C = cpu->A & 0x80; }
static void ALR(CPUState *cpu) { and(cpu); cpu->C = cpu->A & 1; cpu->A >>= 1; calcZN(cpu, cpu->A); }
static void LAS(CPUState *cpu) { cpu->penaltyop = 1; calcZN(cpu, cpu->SP = cpu->A = cpu->X = getvalue(cpu) & cpu->SP); }
static void JAM(CPUState *cpu) { nop(cpu); }


static void ARR(CPUState *cpu) {
    and(cpu);

    uint8_t inA = cpu->A;

    cpu->A >>= 1;
    cpu->A |= cpu->C << 7;
    calcZN(cpu, cpu->A);

    if (!cpu->D) {
        cpu->C = cpu->A & 0x40;
        cpu->V = cpu->C ^ ((cpu->A >> 5) & 1);
    } else {
        cpu->V = (cpu->A ^ inA) & 0x40;
        if (((inA & 0x0f) + (inA & 0x01)) > 0x05)
            cpu->A = (cpu->A & 0xf0) | ((cpu->A + 0x06) & 0x0f);
        if ((uint16_t)inA + (inA & 0x10) >= 0x60) {
            cpu->A += 0x60;
            cpu->C = 1;
        } else {
            cpu->C = 0;
        }
    }
}

static void SBX(CPUState *cpu) {
    uint8_t value = getvalue(cpu);
    cpu->X &= cpu->A;
    compare(cpu, cpu->X, value);
    cpu->X -= value;
}

// ------------------ Unstable undocumented opcodes ---------------------------

static void SHA(CPUState *cpu) { putvalue(cpu, cpu->A & cpu->X & ((cpu->ea >> 8) + 1)); }
static void SHX(CPUState *cpu) {
    uint8_t value = cpu->X & (((cpu->ea - cpu->Y) >> 8) + 1);
    if (((cpu->ea - cpu->Y) & 0xff) + cpu->Y > 0xff)
        cpu->ea = (cpu->ea & 0xff) | value << 8;
    putvalue(cpu, value);
}
static void SHY(CPUState *cpu) {
    uint8_t value = cpu->Y & (((cpu->ea - cpu->X) >> 8) + 1);
    if (((cpu->ea - cpu->X) & 0xff) + cpu->X > 0xff)
        cpu->ea = (cpu->ea & 0xff) | value << 8;
    putvalue(cpu, value);
}
static void TAS(CPUState *cpu) { cpu->SP = cpu->A & cpu->X; putvalue(cpu, cpu->SP & ((cpu->ea >> 8) + 1));
}

// ------------------ Magic constants undocumented opcodes --------------------

static void ANE(CPUState *cpu) { cpu->A = (cpu->A | 0xef) & cpu->X & getvalue(cpu); calcZN(cpu, cpu->A); }
static void LXA(CPUState *cpu) { cpu->A = cpu->X = ( cpu->A | 0xee) & getvalue(cpu); calcZN(cpu, cpu->A); }

// ----------------------------------------------------------------------------

static void (*addrtable[256])(CPUState *cpu) = {
// 0    1   2    3   4   5   6   7   8    9   A    B    C    D    E    F
  imp,indx,imp,indx, zp, zp, zp, zp,imp, imm,acc, imm,abso,abso,abso,abso, // 0
  rel,indy,imp,indy,zpx,zpx,zpx,zpx,imp,absy,imp,absy,absx,absx,absx,absx, // 1
 abso,indx,imp,indx, zp, zp, zp, zp,imp, imm,acc, imm,abso,abso,abso,abso, // 2
  rel,indy,imp,indy,zpx,zpx,zpx,zpx,imp,absy,imp,absy,absx,absx,absx,absx, // 3
  imp,indx,imp,indx, zp, zp, zp, zp,imp, imm,acc, imm,abso,abso,abso,abso, // 4
  rel,indy,imp,indy,zpx,zpx,zpx,zpx,imp,absy,imp,absy,absx,absx,absx,absx, // 5
  imp,indx,imp,indx, zp, zp, zp, zp,imp, imm,acc, imm, ind,abso,abso,abso, // 6
  rel,indy,imp,indy,zpx,zpx,zpx,zpx,imp,absy,imp,absy,absx,absx,absx,absx, // 7
  imm,indx,imm,indx, zp, zp, zp, zp,imp, imm,imp, imm,abso,abso,abso,abso, // 8
  rel,indy,imp,indy,zpx,zpx,zpy,zpy,imp,absy,imp,absy,absx,absx,absy,absy, // 9
  imm,indx,imm,indx, zp, zp, zp, zp,imp, imm,imp, imm,abso,abso,abso,abso, // A
  rel,indy,imp,indy,zpx,zpx,zpy,zpy,imp,absy,imp,absy,absx,absx,absy,absy, // B
  imm,indx,imm,indx, zp, zp, zp, zp,imp, imm,imp, imm,abso,abso,abso,abso, // C
  rel,indy,imp,indy,zpx,zpx,zpx,zpx,imp,absy,imp,absy,absx,absx,absx,absx, // D
  imm,indx,imm,indx, zp, zp, zp, zp,imp, imm,imp, imm,abso,abso,abso,abso, // E
  rel,indy,imp,indy,zpx,zpx,zpx,zpx,imp,absy,imp,absy,absx,absx,absx,absx  // F
};

static void (*optable[256])(CPUState *cpu) = {
//   0   1   2   3   4   5   6   7   8   9   A   B   C   D   E   F
    brk,ora,JAM,SLO,nop,ora,asl,SLO,php,ora,asl,ANC,nop,ora,asl,SLO, // 0
    bpl,ora,JAM,SLO,nop,ora,asl,SLO,clc,ora,nop,SLO,nop,ora,asl,SLO, // 1
    jsr,and,JAM,RLA,bit,and,rol,RLA,plp,and,rol,ANC,bit,and,rol,RLA, // 2
    bmi,and,JAM,RLA,nop,and,rol,RLA,sec,and,nop,RLA,nop,and,rol,RLA, // 3
    rti,eor,JAM,SRE,nop,eor,lsr,SRE,pha,eor,lsr,ALR,jmp,eor,lsr,SRE, // 4
    bvc,eor,JAM,SRE,nop,eor,lsr,SRE,cli,eor,nop,SRE,nop,eor,lsr,SRE, // 5
    rts,adc,JAM,RRA,nop,adc,ror,RRA,pla,adc,ror,ARR,jmp,adc,ror,RRA, // 6
    bvs,adc,JAM,RRA,nop,adc,ror,RRA,sei,adc,nop,RRA,nop,adc,ror,RRA, // 7
    nop,sta,nop,SAX,sty,sta,stx,SAX,dey,nop,txa,ANE,sty,sta,stx,SAX, // 8
    bcc,sta,JAM,SHA,sty,sta,stx,SAX,tya,sta,txs,TAS,SHY,sta,SHX,SHA, // 9
    ldy,lda,ldx,LAX,ldy,lda,ldx,LAX,tay,lda,tax,LXA,ldy,lda,ldx,LAX, // A
    bcs,lda,JAM,LAX,ldy,lda,ldx,LAX,clv,lda,tsx,LAS,ldy,lda,ldx,LAX, // B
    cpy,cmp,nop,DCP,cpy,cmp,dec,DCP,iny,cmp,dex,SBX,cpy,cmp,dec,DCP, // C
    bne,cmp,JAM,DCP,nop,cmp,dec,DCP,cld,cmp,nop,DCP,nop,cmp,dec,DCP, // D
    cpx,sbc,nop,ISC,cpx,sbc,inc,ISC,inx,sbc,nop,sbc,cpx,sbc,inc,ISC, // E
    beq,sbc,JAM,ISC,nop,sbc,inc,ISC,sed,sbc,nop,ISC,nop,sbc,inc,ISC  // F
};

static const uint32_t ticktable[256] = {
//  0  1  2  3  4  5  6  7  8  9  A  B  C  D  E  F
    7, 6, 2, 8, 3, 3, 5, 5, 3, 2, 2, 2, 4, 4, 6, 6, // 0
    2, 5, 2, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7, // 1
    6, 6, 2, 8, 3, 3, 5, 5, 4, 2, 2, 2, 4, 4, 6, 6, // 2
    2, 5, 2, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7, // 3
    6, 6, 2, 8, 3, 3, 5, 5, 3, 2, 2, 2, 3, 4, 6, 6, // 4
    2, 5, 2, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7, // 5
    6, 6, 2, 8, 3, 3, 5, 5, 4, 2, 2, 2, 5, 4, 6, 6, // 6
    2, 5, 2, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7, // 7
    2, 6, 2, 6, 3, 3, 3, 3, 2, 2, 2, 2, 4, 4, 4, 4, // 8
    2, 6, 2, 6, 4, 4, 4, 4, 2, 5, 2, 5, 5, 5, 5, 5, // 9
    2, 6, 2, 6, 3, 3, 3, 3, 2, 2, 2, 2, 4, 4, 4, 4, // A
    2, 5, 2, 5, 4, 4, 4, 4, 2, 4, 2, 4, 4, 4, 4, 4, // B
    2, 6, 2, 8, 3, 3, 5, 5, 2, 2, 2, 2, 4, 4, 6, 6, // C
    2, 5, 2, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7, // D
    2, 6, 2, 8, 3, 3, 5, 5, 2, 2, 2, 2, 4, 4, 6, 6, // E
    2, 5, 2, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7  // F
};

int nmi6502(CPUState *cpu) {
    push16(cpu, cpu->PC);
    push8(cpu, getP(cpu));
    cpu->I = 1;
    cpu->PC = read6502word(0xfffa);
    return 7;
}

int reset6502(CPUState *cpu) {
    cpu->PC = read6502word(0xfffc);
    cpu->A = cpu->X = cpu->Y = cpu->C = cpu->Z = cpu->I = cpu->D = cpu->V = cpu->N = 0;
    cpu->SP = 0xFD;
    return 7;
}

int irq6502(CPUState *cpu) {
    push16(cpu, cpu->PC);
    push8(cpu, getP(cpu));
    cpu->I = 1;
    cpu->PC = read6502word(0xfffe);
    return 7;
}

int step6502(CPUState *cpu) {
    cpu->opcode = read6502(cpu->PC++);

    cpu->penaltyop = 0;
    cpu->penaltyaddr = 0;
    cpu->clockticks6502 = ticktable[cpu->opcode];

    (*addrtable[cpu->opcode])(cpu);
    (*optable[cpu->opcode])(cpu);

    if (cpu->penaltyop && cpu->penaltyaddr) cpu->clockticks6502++;
    return cpu->clockticks6502;
}
