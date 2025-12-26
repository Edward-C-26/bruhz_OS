// plic.c - RISC-V PLIC
//
// Copyright (c) 2024-2025 University of Illinois
// SPDX-License-identifier: NCSA
//

#ifdef PLIC_TRACE
#define TRACE
#endif

#ifdef PLIC_DEBUG
#define DEBUG
#endif

#include "conf.h"
#include "plic.h"
#include "assert.h"

#include <stdint.h>

// INTERNAL MACRO DEFINITIONS
//

// CTX(i,0) is hartid /i/ M-mode context
// CTX(i,1) is hartid /i/ S-mode context

#define CTX(i,s) (2*(i)+(s))

//debugging a plic initialization error at source 0
#define PLIC_MMIO_BASE 0x0C000000L

// INTERNAL TYPE DEFINITIONS
// 

struct plic_regs {
	union {
		uint32_t priority[PLIC_SRC_CNT];
		char _reserved_priority[0x1000];
	};

	union {
		uint32_t pending[PLIC_SRC_CNT/32];
		char _reserved_pending[0x1000];
	};

	union {
		uint32_t enable[PLIC_CTX_CNT][32];
		char _reserved_enable[0x200000-0x2000];
	};

	struct {
		union {
			struct {
				uint32_t threshold;
				uint32_t claim;
			};
			
			char _reserved_ctxctl[0x1000];
		};
	} ctx[PLIC_CTX_CNT];
};

#define PLIC (*(volatile struct plic_regs*)PLIC_MMIO_BASE)

// INTERNAL FUNCTION DECLARATIONS
//

static void plic_set_source_priority (
	uint_fast32_t srcno, uint_fast32_t level);
static int plic_source_pending(uint_fast32_t srcno);
static void plic_enable_source_for_context (
	uint_fast32_t ctxno, uint_fast32_t srcno);
static void plic_disable_source_for_context (
	uint_fast32_t ctxno, uint_fast32_t srcno);
static void plic_set_context_threshold (
	uint_fast32_t ctxno, uint_fast32_t level);
static uint_fast32_t plic_claim_context_interrupt (
	uint_fast32_t ctxno);
static void plic_complete_context_interrupt (
	uint_fast32_t ctxno, uint_fast32_t srcno);

static void plic_enable_all_sources_for_context(uint_fast32_t ctxno);
static void plic_disable_all_sources_for_context(uint_fast32_t ctxno);

// We currently only support single-hart operation, sending interrupts to S mode
// on hart 0 (context 0). The low-level PLIC functions already understand
// contexts, so we only need to modify the high-level functions (plit_init,
// plic_claim_request, plic_finish_request)to add support for multiple harts.

// EXPORTED FUNCTION DEFINITIONS
// 

void plic_init(void) {
	int i;

	// Disable all sources by setting priority to 0
	for (i = 0; i < PLIC_SRC_CNT; i++)
		plic_set_source_priority(i, 0);
	
	// Route all sources to S mode on hart 0 only

	for (int i = 0; i < PLIC_CTX_CNT; i++)
		plic_disable_all_sources_for_context(i);
	
	plic_enable_all_sources_for_context(CTX(0,1));
}

extern void plic_enable_source(int srcno, int prio) {
	trace("%s(srcno=%d,prio=%d)", __func__, srcno, prio);
	assert (0 < srcno && srcno <= PLIC_SRC_CNT);
	assert (prio > 0);

	plic_set_source_priority(srcno, prio);
}

extern void plic_disable_source(int irqno) {
	if (0 < irqno)
		plic_set_source_priority(irqno, 0);
	else
		debug("plic_disable_irq called with irqno = %d", irqno);
}

extern int plic_claim_interrupt(void) {
	// FIXME: Hardwired S-mode hart 0
	trace("%s()", __func__);
	return plic_claim_context_interrupt(CTX(0,1));
}

extern void plic_finish_interrupt(int irqno) {
	// FIXME: Hardwired S-mode hart 0
	trace("%s(irqno=%d)", __func__, irqno);
	plic_complete_context_interrupt(CTX(0,1), irqno);
}

// INTERNAL FUNCTION DEFINITIONS
//

//Inputs: uint_fast32_t srcno - source number to have its priority set
//	uint_fast32_t level - level to set the source's priority to
//Ouptuts: None
//Description: Writes the input level to the priority array at the index of the source number
//Side Effects: Writes to the priority array for the PLIC
static inline void plic_set_source_priority(uint_fast32_t srcno, uint_fast32_t level) {
  //Set priority array in plic_regs struct equal to level at srcno index
  PLIC.priority[srcno] = level;
  return;
}

//Inputs: uint_fast32_t srcno - source number to have its pending bit returned
//Ouptuts: Integer representing the value of the source's priority bit
//Description: Reads the pending bit for the source drom the pending array and returns it
//Side Effects: Reads from the pending array for the PLIC
static inline int plic_source_pending(uint_fast32_t srcno) {
  //Select the line and bit of the source pending bit and return their bitwise and
  uint32_t line = PLIC.pending[srcno/32];
  uint32_t select = 1;
  line = line >> (srcno%32);
  return (line & select);
}

//Inputs: uint_fast32_t ctxno - context that source must be enabled for
//	uint_fast32_t srcno - source number to have its priority set
//Ouptuts: None
//Description: Sets the bit in the enable array corresponding to srno for ctxno
//Side Effects: Writes to the enable array for the PLIC
static inline void plic_enable_source_for_context(uint_fast32_t ctxno, uint_fast32_t srcno) {
  //Set the enable bit for the source number and context number using a mask and bitwise OR
  uint32_t set = 1;
  set = set << (srcno%32);
  PLIC.enable[(ctxno)][((srcno)/32)] |= set;
  return;
}

//Inputs: uint_fast32_t ctxno - context that source must be disabled for
//	uint_fast32_t srcno - source number to have its priority cleared
//Ouptuts: None
//Description: Clears the bit in the enable array corresponding to srno for ctxno
//Side Effects: Writes to the enable array for the PLIC
static inline void plic_disable_source_for_context(uint_fast32_t ctxno, uint_fast32_t srcid) {
  //Clear the enable bit for the source number and context number using an inverted mask and bitwise AND
  uint32_t set = 1;
  set = set << (srcid%32);
  PLIC.enable[(ctxno)][((srcid)/32)] &= ~set;
  return;
}

//Inputs: uint_fast32_t ctxno - context to have priority level set
//	uint_fast32_t level - level that context's threshold will be set to
//Ouptuts: None
//Description: Sets the threshold value in the PLIC threshold table for the context
//Side Effects: Writes to the context threshold array for the PLIC
static inline void plic_set_context_threshold(uint_fast32_t ctxno, uint_fast32_t level) {
  //Set the threshold for the context number provided to the level provided
  PLIC.ctx[ctxno].threshold = level;
  return;
}

//Inputs: uint_fast32_t ctxno - context to claim the highest prior3ity interrupt pending
//Ouptuts: uint_fast32_t - interrupt source ID of source laimed by the context
//Description: Reads from the claim register for a context to claim the interrupt source
//Side Effects: The interrupt source can't be claimed by other contexts when it has already been claimed
static inline uint_fast32_t plic_claim_context_interrupt(uint_fast32_t ctxno) {
  //Read from the PLIC context claim register and return the ID of the highest-priority pending interrupt
  uint32_t interupt = PLIC.ctx[ctxno].claim;
  return interupt;
}

//Inputs: uint_fast32_t ctxno - context is signaling completion of interupt claim
//	uint_fast32_t srcno - source number that was claimed by context
//Ouptuts: None
//Description: Writes the interrupt source to the claim register to signal interrupt claim completion
//Side Effects: PLIC will treat interrupts from the device as new interrupt requests after
static inline void plic_complete_context_interrupt(uint_fast32_t ctxno, uint_fast32_t srcno) {
  //Write source number to claim register to indicate completion
  PLIC.ctx[ctxno].claim = srcno;
  return;
}

//Inputs: uint_fast32_t ctxno - context number that will have all sources enabled
//Ouptuts: None
//Description: Sets all source bits for the context in the PLIC enable table to 1
//Side Effects: Writes to the enable array for the PLIC
static void plic_enable_all_sources_for_context(uint_fast32_t ctxno) {
  //Loops through the bits of the sources for the context in the enable array and sets them to 1
  for (int i = 0; i < PLIC_SRC_CNT; i++){
    for(int j = 0; j < 32; j++){
      PLIC.enable[(i)][j] |= ~(uint32_t)0;
    }
  }
  return;
    
}

//Inputs: uint_fast32_t ctxno - context number that will have all sources disabled
//Ouptuts: None
//Description: Sets all source bits for the context in the PLIC enable table to 0
//Side Effects: Writes to the enable array for the PLIC
static void plic_disable_all_sources_for_context(uint_fast32_t ctxno) {
  //Loops through the bits of the sources for the context in the enable array and sets them to 0
  for (int i = 0; i < PLIC_SRC_CNT; i++){
    for(int j = 0; j < 32; j++){
      PLIC.enable[(i)][j] &= (uint32_t)0;
    }
  }
  return;
}
