/* Virtual DirectInput game controllers backed by XInput (see xpad.c). */
#pragma once

#include <dinput.h>

int xpad_count(void);
void xpad_instance(int n, DIDEVICEINSTANCEA *d);   /* the enumeration entry of controller n */
int xpad_index(const GUID *g);                     /* controller index of an instance GUID, or -1 */
IDirectInputDevice8A *xpad_create(int n);
float xpad_look_y(int player);                     /* right stick up/down of player 0/1, -1..1 */
