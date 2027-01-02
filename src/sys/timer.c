/**
 * @file timer.c
 * @brief Timer interrupt handling and alarms (sleep for a number of ticks)
 */

#ifdef TIMER_TRACE
#define TRACE
#endif

#ifdef TIMER_DEBUG
#define DEBUG
#endif

#include "timer.h"
#include "thread.h"
#include "riscv.h"
#include "assert.h"
#include "intr.h"
#include "conf.h"
#include "see.h" // for set_stcmp

// EXPORTED GLOBAL VARIABLE DEFINITIONS
// 

/// Set to 1 by timer_init()
char timer_initialized = 0;

// INTERNAL GLOBAL VARIABLE DEFINITIONS
//

/// Sleeping alarms, in order of wake-up time
static struct alarm * sleep_list;

// INTERNAL FUNCTION DECLARATIONS
//

// EXPORTED FUNCTION DEFINITIONS
//

/**
 * Initializes the timer with no alarm pending (stimecmp at its maximum).
 */
void timer_init(void) {
    set_stcmp(UINT64_MAX);
    timer_initialized = 1;
}

/**
 * Set up the alarm struct provided by setting its twake and next values
 * also initializes the next list in the condition of the alarm struct
 *
 * @param al pointer to alarm to initialize
 * @param name optional name for alarm
 *
 * @note Side effects: Sets members of an alarm struct
 */
void alarm_init(struct alarm * al, const char * name) {
    //Ensure that al is not a NULL pointer
    assert(al != NULL);

    unsigned long long now = rdtime();

    //If a name was given set the name, else set name to NULL
    if(name == NULL){
        (al->cond.name) = NULL;
    }
    else{
        al->cond.name = name;
    }

    //This alarm is not in sleep list next, so no next alarm
    al->next = NULL;
    
    //Initialize the next list in the struct
    condition_init(&al->cond, name);

    //Store initialization time in twake field of alarm
    al->twake = now;

    return;


}

/**
 * If the alarm has not already expired, add it to the sleep_list
 * with an updated twake incremented by tcnt. Call condition wait on the new alarm
 * to put it to sleep
 *
 * @param al pointer to alarm wake up
 * @param tcnt
 *
 * @note Side effects: Sets twake of alarms, adds elements to sleep_list, disables interrupts
 *       calls a condition_wait on added alarms
 */
void alarm_sleep(struct alarm * al, unsigned long long tcnt) {
    unsigned long long now;
    struct alarm * prev;
    int pie;

    now = rdtime();

    // If the tcnt is so large it wraps around, set it to UINT64_MAX

    if (UINT64_MAX - al->twake < tcnt){
        al->twake = UINT64_MAX;
    }
    else
        al->twake += tcnt;
    
    // If the wake-up time has already passed, return
    if (al->twake < now)
        return;

    //al->twake already holds the time for the next wakeup
    //Add the alarm for the current thread to its correct position in sleep_list

    //Ensure that al is not a NULL pointer
    assert(al != NULL);

    //disable interrupts and store interrupt state while modifying sleep_list
    pie = disable_interrupts();

    struct alarm * curr = sleep_list;
    //Case where sleep list is empty
    if(curr == NULL){
        al->next = NULL;
        sleep_list = al;
        set_stcmp(sleep_list->twake);
    }
    //Case where al will be at the head of the sleep list
    else if(curr->twake > al->twake){
        al->next = sleep_list;
        sleep_list = al; 
        set_stcmp(sleep_list->twake);
    }
    //All other cases for adding al to the sleep list
    else{
        prev = curr;
        curr = curr->next;
        while(1){
            //Case where al is at the end of the list
            if(curr == NULL){
                al->next = NULL;
                prev->next = al;
                break;
            }
            //If al has a smaller twake than the current alarm, insert al ahead of curr
            if(curr->twake > al->twake){
                al->next = curr;
                prev->next = al;
                break;
            }
            //Go to the next alarm in the list
            prev = curr;
            curr = curr->next;
        }

    }

    //Restore interrupt state and enable timer interrupts
    restore_interrupts(pie);
    csrs_sie(RISCV_SIE_STIE);

    //Put the current thread to sleep
    condition_wait(&al->cond);

    return;
}

/**
 * Resets the alarm so that the next sleep increment is relative to the time
 * alarm_reset is called.
 *
 * @param al alarm to reset
 */
void alarm_reset(struct alarm * al) {
    al->twake = rdtime();
}

/**
 * Sleeps until @p sec seconds after the alarm's last wake-up time (see
 * alarm_sleep()).
 *
 * @param al alarm
 * @param sec seconds
 */
void alarm_sleep_sec(struct alarm * al, unsigned int sec) {
    alarm_sleep(al, sec * TIMER_FREQ);
}

/**
 * Sleeps until @p ms milliseconds after the alarm's last wake-up time.
 *
 * @param al alarm
 * @param ms milliseconds
 */
void alarm_sleep_ms(struct alarm * al, unsigned long ms) {
    alarm_sleep(al, ms * (TIMER_FREQ / 1000));
}

/**
 * Sleeps until @p us microseconds after the alarm's last wake-up time.
 *
 * @param al alarm
 * @param us microseconds
 */
void alarm_sleep_us(struct alarm * al, unsigned long us) {
    alarm_sleep(al, us * (TIMER_FREQ / 1000 / 1000));
}

/**
 * Puts the running thread to sleep for a number of seconds.
 *
 * @param sec seconds
 */
void sleep_sec(unsigned int sec) {
    sleep_ms(1000UL * sec);
}

/**
 * Puts the running thread to sleep for a number of milliseconds.
 *
 * @param ms milliseconds
 */
void sleep_ms(unsigned long ms) {
    sleep_us(1000UL * ms);
}

/**
 * Puts the running thread to sleep for a number of microseconds.
 *
 * @param us microseconds
 */
void sleep_us(unsigned long us) {
    struct alarm al;

    alarm_init(&al, "sleep");
    alarm_sleep_us(&al, us);
}

/**
 * handle_timer_interrupt() is dispatched from intr_handler in intr.c
 *
 * Walks through the sleep_list and wakes up alarms past the threshold
 * Sets a new threshold and calls the condition variables of all awoken threads
 *
 * @note Side effects: Condition broadcast is called, sleep_list is modified
 */
void handle_timer_interrupt(void) {
    struct alarm * head = sleep_list;
    struct alarm * next;
    uint64_t now;

    now = rdtime();

    trace("[%lu] %s()", now, __func__);
    debug("[%lu] mtcmp = %lu", now, rdtime());

    //If sleep list is empty turn off timer interrupts and return
    if(head == NULL){
        csrc_sie(RISCV_SIE_STIE);
        return;
    }

    //Modifying shared sata structure, so diable interrupts to later restore them
    int pie = disable_interrupts();

    //Walk through the sleep list and wake up all threads past threshold
    next = head->next; 
    while(1){
        //If current thread is past threshold, wake it up and remove it from sleep list
        if(head->twake < now){
            condition_broadcast(&head->cond);
            head->next = NULL;
        }
        //No more threads to wake up, set sleep list to current thread and stcmp to its twake
        else{
            sleep_list = head;
            set_stcmp(head->twake);
            break;
        }
        //If the sleep list has been emptied, set its pointer to NULL and turn off timer interupts
        if(next == NULL){
            sleep_list = NULL;
            restore_interrupts(pie);
            csrc_sie(RISCV_SIE_STIE);
            return;
        }
        //Go to the next thread in the sleep list
        head = next;
        next = head->next;
    }
    restore_interrupts(pie);

    return;
    
}