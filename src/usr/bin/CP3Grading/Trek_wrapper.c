/**
 * @file Trek_wrapper.c
 * @brief CP3 grading program: runs two copies of trek_cp2, one on uart1 and one on uart2
 */

#include "syscall.h" 

/**
 * Entry point. Opens trek_cp2 and forks; the parent execs it with fd 2 on
 * uart1, the child with fd 2 on uart2.
 */
void main(void) { 
    int parent; 
    int trekFd; 
    trekFd = _fsopen(-1, "trek_cp2");
	parent = _fork();
    if (parent) {
        _devopen(2, "uart", 1); 
        _exec(trekFd, 0, NULL); 
    } else {
        _devopen(2, "uart", 2); 
        _exec(trekFd, 0, NULL); 
    }
	return;
}
