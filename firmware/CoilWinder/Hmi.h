// Hmi.h — LCD1602 screen + KY-040 rotary encoder (knob) menu.
#pragma once
class Machine;
namespace Hmi {
void begin(Machine* machine);
void update();  // call every loop()
}
