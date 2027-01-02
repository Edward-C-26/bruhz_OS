/**
 * @file trekfib.c
 * @brief CP3 grading program: runs trek_cp2 on uart1 alongside fib
 */

#include "syscall.h" 

/**
 * Entry point. Forks; the parent execs trek_cp2 with fd 2 on uart1, the
 * child execs fib.
 */
void main(void) { 
    int parent; 
    int trekFd; 
    
	parent = _fork();
    if (parent) {
        trekFd = _fsopen(-1, "trek_cp2");
        _devopen(2, "uart", 1); 
        _exec(trekFd, 0, NULL); 
    } else {
        trekFd = _fsopen(-1, "fib");
        _exec(trekFd, 0, NULL); 
    }
	return;
}
