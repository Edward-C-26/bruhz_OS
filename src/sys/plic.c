/**
 * @file plic.c
 * @brief RISC-V PLIC
 */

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

/// PLIC context number for hart @p i in mode @p s (0 = M-mode, 1 = S-mode)
#define CTX(i,s) (2*(i)+(s))

/// Address of the PLIC registers
#define PLIC_MMIO_BASE 0x0C000000L

// INTERNAL TYPE DEFINITIONS
// 

/** @brief PLIC register layout; the filler arrays pad each block to its offset */
struct plic_regs {
	union {
		uint32_t priority[PLIC_SRC_CNT];    ///< priority of each source (0 = disabled)
		char _reserved_priority[0x1000];    ///< pads the block to 4 KB
	};

	union {
		uint32_t pending[PLIC_SRC_CNT/32];  ///< pending bit of each source
		char _reserved_pending[0x1000];     ///< pads the block to 4 KB
	};

	union {
		uint32_t enable[PLIC_CTX_CNT][32];  ///< enable bits, per context and source
		char _reserved_enable[0x200000-0x2000]; ///< pads up to the context blocks
	};

	/** @brief Per-context control block */
	struct {
		union {
			struct {
				uint32_t threshold; ///< priority threshold of the context
				uint32_t claim;     ///< read to claim, write to complete
			};
			
			char _reserved_ctxctl[0x1000];  ///< pads the block to 4 KB
		};
	} ctx[PLIC_CTX_CNT];    ///< one control block per context
};

/// The PLIC registers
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

/**
 * Initializes the PLIC: disables every source and routes all sources to
 * S-mode on hart 0 only.
 */
void plic_init(void) {
	int i;

	// Disable all sources by setting priority to 0 (source 0 does not exist)
	for (i = 1; i < PLIC_SRC_CNT; i++)
		plic_set_source_priority(i, 0);
	
	// Route all sources to S mode on hart 0 only

	for (int i = 0; i < PLIC_CTX_CNT; i++)
		plic_disable_all_sources_for_context(i);
	
	plic_enable_all_sources_for_context(CTX(0,1));
}

/**
 * Enables an interrupt source by giving it a priority.
 *
 * @param srcno source number (1 to PLIC_SRC_CNT)
 * @param prio priority, greater than 0
 */
extern void plic_enable_source(int srcno, int prio) {
	trace("%s(srcno=%d,prio=%d)", __func__, srcno, prio);
	assert (0 < srcno && srcno <= PLIC_SRC_CNT);
	assert (prio > 0);

	plic_set_source_priority(srcno, prio);
}

/**
 * Disables an interrupt source by setting its priority to 0.
 *
 * @param irqno source number; 0 or less is ignored
 */
extern void plic_disable_source(int irqno) {
	if (0 < irqno)
		plic_set_source_priority(irqno, 0);
	else
		debug("plic_disable_irq called with irqno = %d", irqno);
}

/**
 * Claims the highest-priority pending interrupt for S-mode on hart 0.
 *
 * @return source number of the interrupt, or 0 if none is pending
 */
extern int plic_claim_interrupt(void) {
	// Note: hardwired to S-mode hart 0 (single-hart kernel)
	trace("%s()", __func__);
	return plic_claim_context_interrupt(CTX(0,1));
}

/**
 * Tells the PLIC that an interrupt claimed with plic_claim_interrupt() has
 * been handled.
 *
 * @param irqno source number returned by plic_claim_interrupt()
 */
extern void plic_finish_interrupt(int irqno) {
	// Note: hardwired to S-mode hart 0 (single-hart kernel)
	trace("%s(irqno=%d)", __func__, irqno);
	plic_complete_context_interrupt(CTX(0,1), irqno);
}

// INTERNAL FUNCTION DEFINITIONS
//

/**
 * Writes the input level to the priority array at the index of the source number
 *
 * @param srcno source number to have its priority set
 * @param level level to set the source's priority to
 *
 * @note Side effects: Writes to the priority array for the PLIC
 */
static inline void plic_set_source_priority(uint_fast32_t srcno, uint_fast32_t level) {
  //Set priority array in plic_regs struct equal to level at srcno index
  PLIC.priority[srcno] = level;
  return;
}

/**
 * Reads the pending bit for the source drom the pending array and returns it
 *
 * @param srcno source number to have its pending bit returned
 *
 * @return Integer representing the value of the source's priority bit
 *
 * @note Side effects: Reads from the pending array for the PLIC
 */
static inline int plic_source_pending(uint_fast32_t srcno) {
  //Select the line and bit of the source pending bit and return their bitwise and
  uint32_t line = PLIC.pending[srcno/32];
  uint32_t select = 1;
  line = line >> (srcno%32);
  return (line & select);
}

/**
 * Sets the bit in the enable array corresponding to srno for ctxno
 *
 * @param ctxno context that source must be enabled for
 * @param srcno source number to have its priority set
 *
 * @note Side effects: Writes to the enable array for the PLIC
 */
static inline void plic_enable_source_for_context(uint_fast32_t ctxno, uint_fast32_t srcno) {
  //Set the enable bit for the source number and context number using a mask and bitwise OR
  uint32_t set = 1;
  set = set << (srcno%32);
  PLIC.enable[(ctxno)][((srcno)/32)] |= set;
  return;
}

/**
 * Clears the bit in the enable array corresponding to srno for ctxno
 *
 * @param ctxno context that source must be disabled for
 * @param srcid source number to have its priority cleared
 *
 * @note Side effects: Writes to the enable array for the PLIC
 */
static inline void plic_disable_source_for_context(uint_fast32_t ctxno, uint_fast32_t srcid) {
  //Clear the enable bit for the source number and context number using an inverted mask and bitwise AND
  uint32_t set = 1;
  set = set << (srcid%32);
  PLIC.enable[(ctxno)][((srcid)/32)] &= ~set;
  return;
}

/**
 * Sets the threshold value in the PLIC threshold table for the context
 *
 * @param ctxno context to have priority level set
 * @param level level that context's threshold will be set to
 *
 * @note Side effects: Writes to the context threshold array for the PLIC
 */
static inline void plic_set_context_threshold(uint_fast32_t ctxno, uint_fast32_t level) {
  //Set the threshold for the context number provided to the level provided
  PLIC.ctx[ctxno].threshold = level;
  return;
}

/**
 * Reads from the claim register for a context to claim the interrupt source
 *
 * @param ctxno context to claim the highest prior3ity interrupt pending
 *
 * @return uint_fast32_t - interrupt source ID of source laimed by the context
 *
 * @note Side effects: The interrupt source can't be claimed by other contexts when it has already been claimed
 */
static inline uint_fast32_t plic_claim_context_interrupt(uint_fast32_t ctxno) {
  //Read from the PLIC context claim register and return the ID of the highest-priority pending interrupt
  uint32_t interupt = PLIC.ctx[ctxno].claim;
  return interupt;
}

/**
 * Writes the interrupt source to the claim register to signal interrupt claim completion
 *
 * @param ctxno context is signaling completion of interupt claim
 * @param srcno source number that was claimed by context
 *
 * @note Side effects: PLIC will treat interrupts from the device as new interrupt requests after
 */
static inline void plic_complete_context_interrupt(uint_fast32_t ctxno, uint_fast32_t srcno) {
  //Write source number to claim register to indicate completion
  PLIC.ctx[ctxno].claim = srcno;
  return;
}

/**
 * Sets all source bits for the context in the PLIC enable table to 1
 *
 * @param ctxno context number that will have all sources enabled
 *
 * @note Side effects: Writes to the enable array for the PLIC
 */
static void plic_enable_all_sources_for_context(uint_fast32_t ctxno) {
  //Loops through the enable words covering all sources for the context and sets them to 1
  for (int j = 0; j < (PLIC_SRC_CNT+31)/32; j++){
    PLIC.enable[ctxno][j] = ~(uint32_t)0;
  }
  return;
    
}

/**
 * Sets all source bits for the context in the PLIC enable table to 0
 *
 * @param ctxno context number that will have all sources disabled
 *
 * @note Side effects: Writes to the enable array for the PLIC
 */
static void plic_disable_all_sources_for_context(uint_fast32_t ctxno) {
  //Loops through the enable words covering all sources for the context and sets them to 0
  for (int j = 0; j < (PLIC_SRC_CNT+31)/32; j++){
    PLIC.enable[ctxno][j] = 0;
  }
  return;
}
